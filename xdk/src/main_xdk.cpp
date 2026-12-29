/*
 * Moonlight for Xbox 360, Xbox 360 SDK build: a regular title (.xex) that
 * starts from the dashboard or Aurora. Brings up graphics and the network,
 * provides the platform layer for the shared app (src/app.c) and keeps the
 * settings and client certificate next to the .xex (game:\moonlight).
 */
#include "xdk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/config.h"
#include "../../src/input.h"
#include "../../src/platform.h"
#include "../../src/ui/canvas.h"
#include "../../src/ui/image.h"
#include "../../src/ui/ui.h"

#include <Limelight.h>

static char console_ip[20];

/* ------------------------------------------------------------ platform layer */

uint32_t plat_now_ms(void)
{
    return (uint32_t)GetTickCount();
}

void plat_sleep_ms(unsigned int ms)
{
    Sleep(ms);
}

struct plat_thread {
    HANDLE handle;
    void *(*fn)(void *);
    void *arg;
};

static DWORD WINAPI thread_entry(LPVOID p)
{
    plat_thread *t = (plat_thread *)p;
    t->fn(t->arg);
    return 0;
}

plat_thread *plat_thread_start(void *(*fn)(void *), void *arg)
{
    plat_thread *t = (plat_thread *)calloc(1, sizeof(*t));

    if (t == NULL)
        return NULL;
    t->fn = fn;
    t->arg = arg;
    t->handle = CreateThread(NULL, 512 * 1024, thread_entry, t, 0, NULL);
    if (t->handle == NULL) {
        free(t);
        return NULL;
    }
    return t;
}

void plat_thread_join(plat_thread *t)
{
    WaitForSingleObject(t->handle, INFINITE);
    CloseHandle(t->handle);
    free(t);
}

/* Decodes on another core so the menu stays smooth while covers load. */
uint32_t *plat_decode_art(const unsigned char *data, size_t len, int tw, int th)
{
    DWORD prev = XSetThreadProcessor(GetCurrentThread(), HW_THREAD_ART);
    uint32_t *full, *scaled = NULL;
    int w, h;

    full = image_decode_argb(data, len, &w, &h);
    if (full)
        scaled = image_scale_cover(full, w, h, tw, th);
    free(full);
    if (prev != (DWORD)-1)
        XSetThreadProcessor(GetCurrentThread(), prev);
    return scaled;
}

const char *plat_console_ip(void)
{
    return console_ip;
}

void plat_fixup_config(struct config *cfg)
{
    cfg->renderer = 0;   /* always the GPU here */
}

bool plat_has_renderer_choice(void)
{
    return false;
}

bool plat_has_gpu_filter(void)
{
    return true;
}

/* Debug log: each line is broadcast as one UDP datagram to port 47555 on the
 * LAN, so xdk/scripts/log_listener.py on the PC can show it live. It also
 * goes to game:\moonlight\log.txt, so testers without the listener can attach
 * it. Every line is flushed to the drive, so the file survives a crash; that
 * takes 10-25 ms on a USB stick, so while a stream runs the lines wait in
 * log_queue for the UI thread (plat_log_defer). Each start keeps the previous
 * log as log_prev.txt, or as crash.txt if it ends in a crash report. */
#define LOG_PORT 47555
#define LOG_FILE_MAX (2 * 1024 * 1024)
#define LOG_QUEUE_MAX (16 * 1024)
static SOCKET log_sock = INVALID_SOCKET;
static HANDLE log_file = INVALID_HANDLE_VALUE;
static DWORD log_file_size;
static char log_queue[LOG_QUEUE_MAX];
static int log_queued;
static bool log_deferred;
static CRITICAL_SECTION log_file_lock, log_queue_lock;   /* always taken in this order */

static void log_network_init(void)
{
    BOOL on = TRUE;

    log_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (log_sock != INVALID_SOCKET)
        setsockopt(log_sock, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on));
}

static void log_broadcast(const char *text, int len)
{
    struct sockaddr_in to;

    if (log_sock == INVALID_SOCKET)
        return;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(LOG_PORT);
    to.sin_addr.s_addr = INADDR_BROADCAST;
    sendto(log_sock, text, len, 0, (const struct sockaddr *)&to, sizeof(to));
}

/* With log_file_lock held. */
static void log_write(const char *text, int len)
{
    DWORD written = 0;

    if (log_file == INVALID_HANDLE_VALUE || len <= 0)
        return;
    if (WriteFile(log_file, text, (DWORD)len, &written, NULL))
        log_file_size += written;
    FlushFileBuffers(log_file);   /* on the drive before a crash can lose it */
}

void plat_log_flush(void)
{
    static char writing[LOG_QUEUE_MAX];   /* so nobody waits for the drive to add a line */
    int n;

    EnterCriticalSection(&log_file_lock);
    EnterCriticalSection(&log_queue_lock);
    n = log_queued;
    memcpy(writing, log_queue, n);
    log_queued = 0;
    LeaveCriticalSection(&log_queue_lock);
    if (log_file_size < LOG_FILE_MAX)
        log_write(writing, n);
    LeaveCriticalSection(&log_file_lock);
}

void plat_log(const char *line)
{
    char buf[600];
    bool queued = false;
    int n;

    n = snprintf(buf, sizeof(buf), "%8lu %s", GetTickCount(), line);
    if (n < 0 || n > (int)sizeof(buf) - 1)
        n = (int)sizeof(buf) - 1;
    log_broadcast(buf, n);

    EnterCriticalSection(&log_queue_lock);
    if (log_deferred && n <= LOG_QUEUE_MAX - log_queued) {
        memcpy(log_queue + log_queued, buf, n);
        log_queued += n;
        queued = true;
    }
    LeaveCriticalSection(&log_queue_lock);
    if (queued)
        return;
    plat_log_flush();   /* what's waiting is older */
    EnterCriticalSection(&log_file_lock);
    if (log_file_size < LOG_FILE_MAX)
        log_write(buf, n);
    LeaveCriticalSection(&log_file_lock);
}

void plat_log_defer(bool on)
{
    EnterCriticalSection(&log_queue_lock);
    log_deferred = on;
    LeaveCriticalSection(&log_queue_lock);
    plat_log_flush();
}

/* Another thread may be halfway through a line; half a second is plenty for that. */
static bool lock_or_give_up(CRITICAL_SECTION *lock)
{
    int i;

    for (i = 0; i < 50; i++) {
        if (TryEnterCriticalSection(lock))
            return true;
        Sleep(10);
    }
    return false;
}

void log_crash(const char *text, int len)
{
    bool file_locked = lock_or_give_up(&log_file_lock), queue_locked = lock_or_give_up(&log_queue_lock);
    int queued = log_queued;

    log_queued = 0;
    log_write(log_queue, queued);
    log_write(text, len);
    if (queue_locked)
        LeaveCriticalSection(&log_queue_lock);
    if (file_locked)
        LeaveCriticalSection(&log_file_lock);
    log_broadcast(text, len);   /* last: the network may be what crashed */
}

/* ------------------------------------------------------------ storage */

/* game: is the folder the .xex was started from. */
static const char storage_root[] = "game:\\moonlight";
static bool storage_ok;

bool storage_init(void)
{
    DWORD attr;

    CreateDirectoryA(storage_root, NULL);
    attr = GetFileAttributesA(storage_root);
    storage_ok = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    return storage_ok;
}

const char *storage_dir(void)
{
    return storage_ok ? storage_root : NULL;
}

char *storage_read(const char *name, size_t *len)
{
    char path[128];
    FILE *f;
    char *buf;
    long size;

    if (!storage_ok)
        return NULL;
    snprintf(path, sizeof(path), "%s\\%s", storage_root, name);
    f = fopen(path, "rb");
    if (f == NULL)
        return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc(size + 1);
    if (buf && fread(buf, 1, size, f) != (size_t)size) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    if (buf) {
        buf[size] = '\0';
        if (len)
            *len = (size_t)size;
    }
    return buf;
}

bool storage_write(const char *name, const void *data, size_t len)
{
    char path[128];
    FILE *f;
    bool ok;

    if (!storage_ok)
        return false;
    snprintf(path, sizeof(path), "%s\\%s", storage_root, name);
    f = fopen(path, "wb");
    if (f == NULL)
        return false;
    ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    return ok;
}

/* ------------------------------------------------------------ startup */

static void splash(const char *status)
{
    ui_draw_splash(status, plat_now_ms());
    ui_present();
}

static void fatal(const char *title, const char *text)
{
    for (;;) {
        ui_draw_message(ICON_ERROR, title, text);
        ui_present();
        Sleep(500);
    }
}

/* Starts the network stack and waits (up to 20 s) for an IP address. */
static bool network_init(void)
{
    XNetStartupParams xnsp;
    WSADATA wsa;
    XNADDR addr;
    DWORD start = GetTickCount(), status = 0;

    ZeroMemory(&xnsp, sizeof(xnsp));
    xnsp.cfgSizeOfStruct = sizeof(xnsp);
    /* Plain TCP/UDP to the PC instead of Xbox Live's secure protocol. */
    xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
    /* The video stream arrives in bursts of up to a frame (~100 KB). */
    xnsp.cfgSockDefaultRecvBufsizeInK = 255;
    xnsp.cfgSockDefaultSendBufsizeInK = 64;
    /* The default of 32 TCP sockets is tight for the host search's parallel
     * connects (src/discover.c) plus box art and HTTPS requests. */
    xnsp.cfgSockMaxStreamSockets = 64;
    if (XNetStartup(&xnsp) != 0 || WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return false;

    while (GetTickCount() - start < 20000) {
        status = XNetGetTitleXnAddr(&addr);
        if (status != XNET_GET_XNADDR_PENDING && (status & (XNET_GET_XNADDR_DHCP | XNET_GET_XNADDR_STATIC)))
            break;
        Sleep(100);
    }
    if (!(status & (XNET_GET_XNADDR_DHCP | XNET_GET_XNADDR_STATIC)))
        return false;
    snprintf(console_ip, sizeof(console_ip), "%u.%u.%u.%u", addr.ina.S_un.S_un_b.s_b1, addr.ina.S_un.S_un_b.s_b2,
             addr.ina.S_un.S_un_b.s_b3, addr.ina.S_un.S_un_b.s_b4);
    return true;
}

/* Whether a log ends in a crash report. */
static bool log_has_crash(const char *path)
{
    char tail[4096 + 1];
    DWORD size, got = 0;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    if (f == INVALID_HANDLE_VALUE)
        return false;
    size = GetFileSize(f, NULL);
    if (size != INVALID_FILE_SIZE && size > sizeof(tail) - 1)
        SetFilePointer(f, (LONG)(size - (sizeof(tail) - 1)), NULL, FILE_BEGIN);
    ReadFile(f, tail, sizeof(tail) - 1, &got, NULL);
    CloseHandle(f);
    tail[got] = '\0';
    return strstr(tail, CRASH_TAG) != NULL;
}

/* After storage_init(): from here on log lines also go to the file. Returns
 * whether the previous run crashed. */
static bool log_file_open(void)
{
    char path[64], old[64];
    bool crashed;

    snprintf(path, sizeof(path), "%s\\log.txt", storage_root);
    crashed = log_has_crash(path);
    snprintf(old, sizeof(old), "%s\\%s", storage_root, crashed ? "crash.txt" : "log_prev.txt");
    MoveFileExA(path, old, MOVEFILE_REPLACE_EXISTING);
    log_file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    log_file_size = 0;
    return crashed;
}

/* A message the user closes. */
static void notice(const char *title, const char *text)
{
    ui_draw_message(ICON_INFO, title, text);
    ui_present();
    while (!(input_menu_pressed() & (A_FLAG | B_FLAG)))
        Sleep(16);
}

void __cdecl main()
{
    bool crashed = false;

    /* The log first, so a problem with anything after it is in there. */
    InitializeCriticalSection(&log_file_lock);
    InitializeCriticalSection(&log_queue_lock);
    if (storage_init())
        crashed = log_file_open();
    crash_init();
    plat_log("Xenonlight " XENONLIGHT_VERSION " (Xbox 360 SDK build) started\n");
    if (crashed)
        plat_log("The previous run crashed; its log is in crash.txt\n");

    if (!gfx_init())
        return;   /* nothing to show an error on */
    if (!ui_init(GFX_WIDTH, GFX_HEIGHT))
        return;

    if (crashed)
        notice("Xenonlight crashed last time",
               "The details are in crash.txt, in the moonlight folder next to the app. Please attach that "
               "file to a report on github.com/roderick-neuhoff/Xenonlight, so the crash can be fixed.");

    splash("Connecting to the network...");
    if (!network_init()) {
        plat_log("Network: no IP address\n");
        fatal("No network",
              "The console has no IP address. Connect a network cable or set up Wi-Fi in the dashboard's "
              "network settings, then start Moonlight again.");
    }
    log_network_init();
    plat_log("Network: ready (Xenonlight " XENONLIGHT_VERSION ")\n");   /* the first line the PC can receive */
    plat_log(log_file != INVALID_HANDLE_VALUE ? "Log file: game:\\moonlight\\log.txt\n" : "Log file: couldn't create it\n");
    if (!storage_ok)
        plat_log("Storage: game:\\moonlight isn't writable; settings won't be saved\n");
    video_xdk_init();
    app_main();
}
