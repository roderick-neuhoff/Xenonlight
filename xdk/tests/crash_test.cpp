/*
 * Runs the dashboard build's crash logger (xdk/src/crash_xdk.cpp) on a PC with
 * made-up crashes and damaged stacks, and checks the reports. From the
 * repository's root, in Linux or WSL (its addresses have to fit in 32 bits,
 * hence -no-pie and -fpermissive):
 *
 *   g++ -no-pie -fpermissive -w -I xdk/tests/fake xdk/tests/crash_test.cpp -o /tmp/crash_test && /tmp/crash_test
 */
#include <signal.h>
#include <stdlib.h>
#include <string>
#include <sys/mman.h>

#include <xtl.h>

/* stack_pointer() is PowerPC assembly: "__asm { mr r3, r1  blr }" becomes
 * "{ return fake_stack_pointer; int r3, r1 ; }". System headers use __asm too,
 * so they have to come before this. */
extern DWORD fake_stack_pointer;
#define __cdecl
#define __declspec(x)
#define __asm
#define mr return fake_stack_pointer; int
#define blr ;
#include "../src/crash_xdk.cpp"

static int failed;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("line %d: %s\n%s\n", __LINE__, #cond, report.c_str()); \
        failed++; \
    } \
} while (0)

/* ------------------------------------------------------------ the fake console */

/* A PE header with the link time 0x6b341cd8 at offset 0x80, little-endian. */
extern "C" const unsigned char __ImageBase[256] = { 'M', 'Z' };
static void link_time(void)
{
    unsigned char *h = (unsigned char *)__ImageBase;

    mprotect((void *)((uintptr_t)h & ~4095ul), 8192, PROT_READ | PROT_WRITE);
    h[0x3c] = 0x80;
    memcpy(h + 0x80, "PE\0\0\0\0\0\0\xd8\x1c\x34\x6b", 12);
}

static std::string report;
static int reports_written;
static void (*while_writing)(void);     /* something that goes wrong during a report */

void log_crash(const char *s, int len)
{
    report.append(s, len);
    reports_written++;
    if (while_writing) {
        void (*fn)(void) = while_writing;
        while_writing = NULL;
        fn();
    }
}

static DWORD thread = 0xf9000010, slept;
DWORD GetCurrentThreadId(void) { return thread; }
void Sleep(DWORD ms) { slept += ms; }
void SetUnhandledExceptionFilter(LONG (*filter)(struct _EXCEPTION_POINTERS *)) { CHECK(filter == on_exception); }
void _set_invalid_parameter_handler(void (*handler)(const wchar_t *, const wchar_t *, const wchar_t *, unsigned int,
                                                    uintptr_t)) { CHECK(handler == on_invalid_parameter); }

/* The stack of the crashed thread: 64 KB, with the page after it missing. */
#define STACK_SIZE 0x10000u
static DWORD stack;
DWORD fake_stack_pointer;

DWORD XQueryMemoryProtect(LPVOID address)
{
    uintptr_t a = (uintptr_t)address;

    if (a >= stack && a < stack + STACK_SIZE)
        return a < stack + 0x1000 ? PAGE_READWRITE | PAGE_GUARD : PAGE_READWRITE;
    return a >= (uintptr_t)__ImageBase && a < (uintptr_t)__ImageBase + 256 ? PAGE_READWRITE : 0;
}

static DWORD &word(DWORD address) { return *(DWORD *)(uintptr_t)address; }

/* Frames of 0x60 bytes from sp on; function i returns to 0x82000000 + i * 0x100. The last
 * frame's back chain is 0, as at the start of a thread. */
static void frames(DWORD sp, int n)
{
    int i;

    memset((void *)(uintptr_t)stack, 0, STACK_SIZE);
    for (i = 1; i <= n; i++, sp += 0x60) {
        word(sp) = sp + 0x60;
        word(sp + 0x60 - 8) = 0x82000000 + i * 0x100;
    }
}

static LONG crash(DWORD code, DWORD sp)
{
    EXCEPTION_RECORD e;
    CONTEXT c;
    struct _EXCEPTION_POINTERS p = { &e, &c };
    int i;

    memset(&e, 0, sizeof(e));
    memset(&c, 0, sizeof(c));
    e.ExceptionCode = code;
    if (code == STATUS_ACCESS_VIOLATION) {
        e.NumberParameters = 2;
        e.ExceptionInformation[0] = 1;
        e.ExceptionInformation[1] = 0xdeadbeef;
    }
    c.Iar = 0x82123456;
    c.Lr = 0x82abcdef;
    c.Ctr = 0x8200beef;
    for (i = 0; i < 32; i++)
        (&c.Gpr0)[i] = 0xffffffff00000000ull + i;   /* only the lower half is printed */
    c.Gpr1 = sp;
    return on_exception(&p);
}

static void next(void)
{
    CHECK(text_len == 0);
    report.clear();
    reports_written = 0;
    reporting = 0;
    slept = 0;
}

static bool has(const char *s) { return report.find(s) != std::string::npos; }
static int count(const char *s)
{
    int n = 0;

    for (size_t at = report.find(s); at != std::string::npos; at = report.find(s, at + 1))
        n++;
    return n;
}

/* ------------------------------------------------------------ the tests */

static void crash_again(void) { crash(STATUS_BREAKPOINT, 0); }
static void other_thread_crashes(void)
{
    DWORD me = thread;

    thread = 0xf9000020;
    crash(STATUS_BREAKPOINT, 0);
    thread = me;
}

int main(void)
{
    DWORD sp;
    int i;

    link_time();
    stack = (DWORD)(uintptr_t)mmap(NULL, STACK_SIZE + 0x1000, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    mprotect((void *)(uintptr_t)(stack + STACK_SIZE), 0x1000, PROT_NONE);
    crash_init();
    sp = stack + 0x2000;

    /* A bad pointer: every line, exactly. */
    next();
    frames(sp, 3);
    CHECK(crash(STATUS_ACCESS_VIOLATION, sp) == EXCEPTION_CONTINUE_SEARCH);
    CHECK(report.find("CRASH: Xenonlight " XENONLIGHT_VERSION ", build 6b341cd8, exception c0000005 "
                      "(bad memory access), writing deadbeef\n"
                      "CRASH: at 82123456 lr 82abcdef ctr 8200beef thread f9000010\n"
                      "CRASH: r0  00000000 ") == 0);
    CHECK(has("\nCRASH: r8  00000008 00000009 0000000a 0000000b 0000000c 0000000d 0000000e 0000000f\n"
              "CRASH: r16 00000010 00000011 00000012 00000013 00000014 00000015 00000016 00000017\n"
              "CRASH: r24 00000018 00000019 0000001a 0000001b 0000001c 0000001d 0000001e 0000001f\n"
              "CRASH: calls 82000100 82000200 82000300\n"));
    CHECK(reports_written == 2);    /* the registers were safe before it followed the stack */

    /* A long stack: no more than 24 calls, and nothing cut off. */
    next();
    frames(sp, 200);
    crash(STATUS_ILLEGAL_INSTRUCTION, sp);
    CHECK(has("exception c000001d (illegal instruction)\n"));
    CHECK(count(" 82000") + count(" 82001") == 24 && has(" 82000c00\nCRASH: calls 82000d00 ") && has(" 82001800\n"));

    /* Damaged stacks end the list; none may crash the logger or hang it. */
    next();
    frames(sp, 5);
    word(sp + 0x60) = sp;                           /* points back */
    crash(STATUS_BREAKPOINT, sp);
    CHECK(has("CRASH: calls 82000100\n") && count(" 82000") == 1);
    next();
    frames(sp, 5);
    word(sp + 0x60) = sp + 0x60;                    /* points to itself */
    crash(STATUS_BREAKPOINT, sp);
    CHECK(count(" 82000") == 1);
    next();
    frames(sp, 5);
    word(sp + 0x60) = stack + STACK_SIZE + 0x1000;  /* leaves the stack */
    crash(STATUS_BREAKPOINT, sp);
    CHECK(count(" 82000") == 1);
    next();
    frames(sp, 5);
    word(sp + 0x60) = 0x41414141;                   /* garbage */
    crash(STATUS_BREAKPOINT, sp);
    CHECK(count(" 82000") == 1);
    next();
    word(stack + STACK_SIZE - 0x20) = stack + STACK_SIZE;   /* the very end: the return address is readable */
    word(stack + STACK_SIZE - 8) = 0x82000100;
    crash(STATUS_BREAKPOINT, stack + STACK_SIZE - 0x20);
    CHECK(has("CRASH: calls 82000100\n"));
    for (i = 0; i < 4; i++) {
        static const DWORD bad[] = { 0, 4, 0xfffffff8, 0x82000003 };
        next();
        crash(STATUS_STACK_OVERFLOW, bad[i]);
        CHECK(has("(stack overflow)\n") && has("CRASH: r24") && !has("calls"));
    }
    next();
    crash(STATUS_STACK_OVERFLOW, stack + 0x800);    /* in the guard page */
    CHECK(has("CRASH: r24") && !has("calls"));

    /* A crash while reporting one, in the same thread: gives up at once. */
    next();
    frames(sp, 3);
    while_writing = crash_again;
    crash(STATUS_ACCESS_VIOLATION, sp);
    CHECK(count("exception") == 1 && slept == 0);

    /* In another thread: lets the first report finish, then carries on. */
    next();
    while_writing = other_thread_crashes;
    crash(STATUS_ACCESS_VIOLATION, sp);
    CHECK(count("exception") == 1 && has("CRASH: calls 82000100 82000200 82000300\n") && slept == 3000);

    /* abort() */
    next();
    fake_stack_pointer = sp;
    on_abort(SIGABRT);
    CHECK(report == "CRASH: Xenonlight " XENONLIGHT_VERSION ", build 6b341cd8, abort() was called, thread f9000010\n"
                    "CRASH: calls 82000100 82000200 82000300\n");

    /* Invalid parameters: the first few are reported, and a crash after them still is. */
    next();
    for (i = 0; i < 20; i++)
        on_invalid_parameter(NULL, NULL, NULL, 0, 0);
    CHECK(count("BUG: Xenonlight") == MAX_PARAMETER_REPORTS && count("BUG: calls 82000100 82000200 82000300\n") ==
          MAX_PARAMETER_REPORTS && !has("CRASH"));
    report.clear();
    crash(STATUS_ACCESS_VIOLATION, sp);
    CHECK(has("CRASH: calls 82000100"));

    puts(failed ? "FAILED" : "all checks passed");
    return failed != 0;
}
