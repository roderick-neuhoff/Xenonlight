/*
 * Crash reports. A crash leaves nothing behind but the console's crash screen,
 * so this first writes what happened, the registers and the call stack to the
 * log, then lets the crash take its normal course.
 * xdk/scripts/crash_lookup.py turns the addresses into function names.
 *
 * Three things end a title on the 360:
 *   - A CPU exception (bad pointer, illegal instruction...). The top-level
 *     exception filter sees those, on any thread.
 *   - abort(), which FFmpeg's failed assertions call. It ends in KeBugCheck,
 *     which skips that filter, but it raises SIGABRT first.
 *   - A C runtime function called with an invalid parameter: KeBugCheck again,
 *     unless the app installs a handler. With ours it's logged, and the
 *     function returns an error instead.
 *
 * Memory may be damaged by the time this runs, so it doesn't use the heap or
 * the C runtime, only static buffers.
 */
#include "xdk.h"

#include <signal.h>
#include <stdlib.h>

#include "../../src/platform.h"

#define MAX_CALLS      24
#define MAX_FRAME      (512 * 1024)   /* no stack is larger (/STACK in build.py) */
#define MAX_PARAMETER_REPORTS 5

extern "C" const unsigned char __ImageBase[];   /* the app's PE header in memory */

static DWORD build;                 /* when the app was linked: says which map belongs to a report */
static volatile LONG reporting;     /* the thread that is writing a report, 0 if none */
static char text[1200];
static int text_len;

static void put(const char *s)
{
    while (*s && text_len < (int)sizeof(text))
        text[text_len++] = *s++;
}

static void put_hex(DWORD v)
{
    char digits[10];
    int i;

    digits[0] = ' ';
    for (i = 0; i < 8; i++)
        digits[1 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    digits[9] = '\0';
    put(digits);
}

static void flush(void)
{
    log_crash(text, text_len);
    text_len = 0;
}

/* False if a report is being written already, by another thread or by this one
 * (it crashed again while reporting). */
static bool begin_report(void)
{
    return InterlockedCompareExchange(&reporting, (LONG)GetCurrentThreadId(), 0) == 0;
}

/* This thread's crash is about to stop the console: give another thread that
 * is still writing its report the time to finish. */
static void let_report_finish(void)
{
    if (reporting != (LONG)GetCurrentThreadId())
        Sleep(3000);
}

static bool readable(DWORD address)
{
    DWORD protect = XQueryMemoryProtect((LPVOID)address);

    return protect != 0 && !(protect & (PAGE_NOACCESS | PAGE_GUARD));
}

/*
 * The return addresses on the stack, innermost first. The word at a function's
 * stack pointer is its caller's stack pointer, and the function's return
 * address is kept 8 bytes below that (the SDK's "Stack Frame Layout").
 */
static void put_calls(const char *tag, DWORD sp)
{
    int n;

    for (n = 0; n < MAX_CALLS; n++) {
        DWORD caller;

        if ((sp & 7) || !readable(sp))
            break;
        caller = *(const DWORD *)sp;
        if (caller <= sp || caller - sp > MAX_FRAME || (caller & 7) || !readable(caller - 8))
            break;
        if (n % 12 == 0) {
            put(n ? "\n" : "");
            put(tag);
            put("calls");
        }
        put_hex(*(const DWORD *)(caller - 8));
        sp = caller;
    }
    put("\n");
}

static __declspec(naked) DWORD stack_pointer(void)
{
    __asm {
        mr r3, r1
        blr
    }
}

/* The first line of a report, up to what happened. */
static void put_title(const char *tag)
{
    put(tag);
    put("Xenonlight " XENONLIGHT_VERSION ", build");
    put_hex(build);
    put(", ");
}

static const char *exception_name(DWORD code)
{
    switch (code) {
    case STATUS_ACCESS_VIOLATION:       return " (bad memory access)";
    case STATUS_DATATYPE_MISALIGNMENT:  return " (misaligned memory access)";
    case STATUS_BREAKPOINT:             return " (breakpoint)";
    case STATUS_ILLEGAL_INSTRUCTION:    return " (illegal instruction)";
    case STATUS_PRIVILEGED_INSTRUCTION: return " (privileged instruction)";
    case STATUS_INTEGER_DIVIDE_BY_ZERO: return " (division by zero)";
    case STATUS_STACK_OVERFLOW:         return " (stack overflow)";
    default:                            return "";
    }
}

static LONG WINAPI on_exception(struct _EXCEPTION_POINTERS *info)
{
    const EXCEPTION_RECORD *e = info->ExceptionRecord;
    const CONTEXT *c = info->ContextRecord;
    const ULONGLONG *gpr = &c->Gpr0;
    int i;

    if (!begin_report()) {
        let_report_finish();
        return EXCEPTION_CONTINUE_SEARCH;
    }

    put_title(CRASH_TAG);
    put("exception");
    put_hex(e->ExceptionCode);
    put(exception_name(e->ExceptionCode));
    if (e->ExceptionCode == STATUS_ACCESS_VIOLATION && e->NumberParameters >= 2) {
        put(e->ExceptionInformation[0] ? ", writing" : ", reading");
        put_hex((DWORD)e->ExceptionInformation[1]);
    }
    put("\n" CRASH_TAG "at");
    put_hex(c->Iar);
    put(" lr");
    put_hex(c->Lr);
    put(" ctr");
    put_hex((DWORD)c->Ctr);
    put(" thread");
    put_hex(GetCurrentThreadId());
    for (i = 0; i < 32; i++) {
        if (i % 8 == 0)
            put(i == 0 ? "\n" CRASH_TAG "r0 " : i == 8 ? "\n" CRASH_TAG "r8 " :
                i == 16 ? "\n" CRASH_TAG "r16" : "\n" CRASH_TAG "r24");
        put_hex((DWORD)gpr[i]);
    }
    put("\n");
    flush();    /* safe on the drive before following the stack, which may be damaged */

    put_calls(CRASH_TAG, (DWORD)c->Gpr1);
    flush();
    return EXCEPTION_CONTINUE_SEARCH;   /* the console's normal crash handling */
}

/* abort() stops the console as soon as this returns. */
static void __cdecl on_abort(int sig)
{
    (void)sig;
    if (!begin_report()) {
        let_report_finish();
        return;
    }
    put_title(CRASH_TAG);
    put("abort() was called, thread");
    put_hex(GetCurrentThreadId());
    put("\n");
    put_calls(CRASH_TAG, stack_pointer());
    flush();
}

static void __cdecl on_invalid_parameter(const wchar_t *expression, const wchar_t *function, const wchar_t *file,
                                         unsigned int line, uintptr_t reserved)
{
    static int reports;
    (void)expression;   /* these are all empty in the release C runtime */
    (void)function;
    (void)file;
    (void)line;
    (void)reserved;

    if (reports >= MAX_PARAMETER_REPORTS || !begin_report())
        return;
    reports++;
    put_title(BUG_TAG);
    put("invalid parameter for a C runtime function, thread");
    put_hex(GetCurrentThreadId());
    put("\n");
    put_calls(BUG_TAG, stack_pointer());
    flush();
    reporting = 0;      /* the app carries on */
}

static DWORD little_endian(const unsigned char *p)
{
    return p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24;
}

void crash_init(void)
{
    const unsigned char *pe;

    if (readable((DWORD)__ImageBase)) {
        pe = __ImageBase + little_endian(__ImageBase + 0x3c);
        if (readable((DWORD)pe) && pe[0] == 'P' && pe[1] == 'E')
            build = little_endian(pe + 8);
    }
    SetUnhandledExceptionFilter(on_exception);
    signal(SIGABRT, on_abort);
    _set_invalid_parameter_handler(on_invalid_parameter);
}
