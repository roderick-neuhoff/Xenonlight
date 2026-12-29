/*
 * Runs the dashboard build's controller code (xdk/src/input_xdk.cpp) on a PC
 * against a fake clock, controller and host, and checks what the host gets.
 * From the repository's root, in Linux or WSL:
 *
 *   g++ -Wall -I xdk/tests/fake -I xdk/deps/moonlight-common-c/src \
 *       xdk/tests/input_test.cpp -o /tmp/input_test && /tmp/input_test
 */
#include "../src/input_xdk.cpp"

#include <functional>
#include <string>
#include <vector>

#define START XINPUT_GAMEPAD_START
#define BACK  XINPUT_GAMEPAD_BACK
#define LB    XINPUT_GAMEPAD_LEFT_SHOULDER
#define RB    XINPUT_GAMEPAD_RIGHT_SHOULDER
#define A     XINPUT_GAMEPAD_A
#define X     XINPUT_GAMEPAD_X

/* ------------------------------------------------------------ the fake console and host */

struct event {
    int t;              /* ms since the stream started */
    char kind;          /* 'a' arrival, 'c' controller, 'm' mouse move, 'b' mouse button */
    int pad, mask, buttons, lx;
};

static std::vector<event> host;
static std::string logged;
static DWORD clock_ms, clock_start;
static struct { bool present; XINPUT_GAMEPAD g; } console[4];
static std::function<void(int)> script;
static int script_end;

static int elapsed(void) { return (int)(clock_ms - clock_start); }

DWORD GetTickCount(void) { return clock_ms; }

void Sleep(DWORD ms)
{
    clock_ms += ms;
    script(elapsed());
    if (elapsed() >= script_end)
        stream_active = false;
}

DWORD XInputGetState(DWORD i, XINPUT_STATE *s)
{
    if (!console[i].present)
        return ERROR_DEVICE_NOT_CONNECTED;
    s->Gamepad = console[i].g;
    return ERROR_SUCCESS;
}

DWORD XInputSetState(DWORD, XINPUT_VIBRATION *) { return ERROR_SUCCESS; }
DWORD XInputGetKeystroke(DWORD, DWORD, XINPUT_KEYSTROKE *) { return ERROR_EMPTY; }
HANDLE CreateThread(void *, size_t, DWORD (*)(LPVOID), LPVOID, DWORD, DWORD *) { return NULL; }
DWORD WaitForSingleObject(HANDLE, DWORD) { return 0; }
int CloseHandle(HANDLE) { return 1; }
void plat_log(const char *line) { logged += line; }

static void record(char kind, int pad, int mask, int buttons, int lx)
{
    event e = { elapsed(), kind, pad, mask, buttons, lx };
    host.push_back(e);
}

extern "C" {
int LiSendMultiControllerEvent(short n, short mask, int buttons, unsigned char, unsigned char, short lx, short, short,
                               short) { record('c', n, mask, buttons, lx); return 0; }
int LiSendControllerArrivalEvent(uint8_t n, uint16_t mask, uint8_t, uint32_t buttons, uint16_t)
{ record('a', n, mask, (int)buttons, 0); return 0; }
int LiSendMouseMoveEvent(short dx, short) { record('m', 0, 0, 0, dx); return 0; }
int LiSendMouseButtonEvent(char action, int button) { record('b', 0, 0, action == BUTTON_ACTION_PRESS ? button : -button, 0); return 0; }
int LiSendHighResScrollEvent(short) { return 0; }
int LiSendHighResHScrollEvent(short) { return 0; }
int LiSendKeyboardEvent(short, char, char) { return 0; }
}

/* ------------------------------------------------------------ helpers */

static int failures;
static const char *test_name;

static void check(bool ok, const char *what)
{
    if (!ok) {
        printf("FAILED %s: %s\n", test_name, what);
        failures++;
    }
}

/* Runs the stream loop for ms; f(t) sets console[] as time passes. */
static void run(const char *name, int ms, std::function<void(int)> f, DWORD start = 1000)
{
    test_name = name;
    host.clear();
    logged.clear();
    memset(console, 0, sizeof(console));
    clock_ms = clock_start = start;
    script = f;
    script_end = ms;
    quit_requested = false;
    overlay_toggles = 0;
    stream_active = true;
    f(0);
    input_stream_main(NULL);
}

static void hold(int pad, int buttons, int lx = 0)
{
    console[pad].present = true;
    memset(&console[pad].g, 0, sizeof(console[pad].g));
    console[pad].g.wButtons = (WORD)buttons;
    console[pad].g.sThumbLX = (SHORT)lx;
}

static int count(char kind, std::function<bool(const event &)> f)
{
    int n = 0;
    for (size_t i = 0; i < host.size(); i++)
        n += host[i].kind == kind && f(host[i]);
    return n;
}

static int sent_with(int buttons) { return count('c', [=](const event &e) { return (e.buttons & buttons) != 0; }); }

/* The state the host has for a pad at time t. */
static event at(int pad, int t)
{
    event last = { -1, 0, pad, 0, 0, 0 };
    for (size_t i = 0; i < host.size(); i++)
        if (host[i].kind == 'c' && host[i].pad == pad && host[i].t <= t)
            last = host[i];
    return last;
}

/* When Guide went down and up on the host; -1 if it never did. */
static void guide_times(int *down, int *up)
{
    *down = *up = -1;
    for (size_t i = 0; i < host.size(); i++) {
        if (host[i].kind != 'c')
            continue;
        if ((host[i].buttons & SPECIAL_FLAG) && *down < 0)
            *down = host[i].t;
        if (!(host[i].buttons & SPECIAL_FLAG) && *down >= 0 && *up < 0)
            *up = host[i].t;
    }
}

/* ------------------------------------------------------------ tests */

static void guide_tests(DWORD start)
{
    int down, up;

    run("Guide, held", 1500, [](int t) { hold(0, t >= 100 && t < 800 ? BACK | START : 0); }, start);
    guide_times(&down, &up);
    check(down >= 350 && down <= 360, "Guide goes down after 250 ms");
    check(up >= 800 && up <= 810, "Guide goes up with the buttons");
    check(sent_with(BACK_FLAG | PLAY_FLAG) == 0, "the game never sees Back or Start");

    run("Guide, tapped", 1500, [](int t) { hold(0, t >= 100 && t < 160 ? BACK | START : 0); }, start);
    guide_times(&down, &up);
    check(down >= 160 && down <= 170, "a quick press sends Guide on release");
    check(up - down >= 96 && up - down <= 112, "for about 100 ms");
    check(sent_with(BACK_FLAG | PLAY_FLAG) == 0, "the game never sees Back or Start");

    run("quit combo", 1500, [](int t) {
        hold(0, t < 100 ? 0 : t < 200 ? BACK | START : t < 260 ? BACK | START | LB : BACK | START | LB | RB); }, start);
    check(sent_with(SPECIAL_FLAG) == 0, "going on to the quit combo never sends Guide");
    check(quit_requested, "the stream ends");

    run("shoulder first", 1500, [](int t) {
        hold(0, t < 100 ? 0 : t < 200 ? LB : t < 900 ? LB | BACK | START : 0); }, start);
    check(sent_with(SPECIAL_FLAG) == 0, "LB + Back + Start isn't Guide");
    check(at(0, 500).buttons == (LB_FLAG | BACK_FLAG | PLAY_FLAG), "the game sees all three");

    run("one released first", 4000, [](int t) {
        hold(0, t < 100 ? 0 : t < 600 ? BACK | START : t < 3000 ? START : 0); }, start);
    guide_times(&down, &up);
    check(up >= 600 && up <= 610, "Guide goes up when the first is released");
    check(sent_with(BACK_FLAG | PLAY_FLAG) == 0, "the one still held stays hidden");
    check(logged.find("mouse mode") == std::string::npos, "and doesn't switch to mouse mode");
}

static void mouse_tests(void)
{
    /* Start held 200-1400 ms switches to the mouse, 3000-4300 ms switches back; the stick never sits still. */
    run("mouse mode", 6000, [](int t) {
        int jitter = (t / 4) % 2 * 40;
        bool start = (t >= 200 && t < 1400) || (t >= 3000 && t < 4300);
        bool guide = t >= 2000 && t < 2600;
        hold(0, guide ? BACK | START : start ? START : 0, t >= 1500 && t < 1900 ? 30000 : jitter); });
    check(at(0, 1300).buttons == 0 && at(0, 1300).lx == 0, "the game's controller is let go");
    check(count('m', [](const event &e) { return e.t > 1500 && e.t < 1900 && e.lx > 0; }) > 20, "the stick moves the pointer");
    check(count('c', [](const event &e) { return e.t > 1210 && e.t < 2240; }) == 0, "the game gets nothing in mouse mode");
    check((at(0, 2400).buttons & SPECIAL_FLAG) != 0, "Back + Start is Guide in mouse mode too");
    check(at(0, 2700).buttons == 0, "and is let go");
    check(count('c', [](const event &e) { return e.t > 2700 && (e.buttons & PLAY_FLAG); }) == 0,
          "the Start press that switches back doesn't reach the game");
    check(count('c', [](const event &e) { return e.t > 4300; }) > 0, "the controller works again");
}

static void disconnect_tests(void)
{
    run("battery dies", 6000, [](int t) {
        if (t < 500 || t >= 3000) hold(0, t < 500 ? A : 0, 20000);
        else console[0].present = false; });
    check(at(0, 400).buttons == A_FLAG && at(0, 400).lx == 20000, "the game sees A and the stick");
    check(at(0, 510).buttons == 0 && at(0, 510).lx == 0, "both are let go at once");
    check((at(0, 1400).mask & 1) != 0, "the PC's controller stays plugged in for a second");
    check(at(0, 1600).mask == 0, "then it's unplugged");
    check(count('a', [](const event &e) { return e.t >= 3000; }) == 1, "a returning controller is announced again");
    check(at(0, 3100).lx == 20000 && at(0, 3100).mask == 1, "and works");

    run("short dropout", 3000, [](int t) {
        if (t < 500 || t >= 800) hold(0, A);
        else console[0].present = false; });
    check(at(0, 600).buttons == 0, "A is let go");
    check(at(0, 900).buttons == A_FLAG, "and pressed again when the controller is back");
    check(count('c', [](const event &e) { return e.mask == 0; }) == 0, "the PC's controller stays plugged in");
    check(count('a', [](const event &) { return true; }) == 1, "it's announced once");

    run("two controllers", 4000, [](int t) {
        if (t < 500) hold(0, 0); else console[0].present = false;
        hold(1, t >= 2500 ? A : 0); });
    check(count('a', [](const event &) { return true; }) == 2, "both are announced");
    check(at(0, 3000).mask == 2, "the first is unplugged");
    check(at(1, 3000).mask == 2 && at(1, 3000).buttons == A_FLAG, "the second keeps working");

    run("lost in mouse mode", 5000, [](int t) {
        if (t >= 2000 && t < 4000) console[0].present = false;
        else hold(0, t < 100 ? 0 : t < 1300 ? START : t < 1500 ? 0 : t < 2000 ? A : 0, t >= 4000 ? 20000 : 0); });
    check(count('b', [](const event &e) { return e.buttons == BUTTON_LEFT; }) == 1 &&
          count('b', [](const event &e) { return e.buttons == -BUTTON_LEFT && e.t < 2010; }) == 1,
          "a held mouse button is let go");
    check(at(0, 4100).lx == 20000, "it comes back as a controller");
}

static void other_tests(void)
{
    run("plain use", 1000, [](int t) { hold(0, t >= 100 && t < 200 ? START : t >= 300 && t < 400 ? BACK : 0); });
    check(at(0, 150).buttons == PLAY_FLAG && at(0, 250).buttons == 0, "Start alone reaches the game");
    check(at(0, 350).buttons == BACK_FLAG && at(0, 450).buttons == 0, "Back alone reaches the game");
    check(count('a', [](const event &e) { return (e.buttons & SPECIAL_FLAG) != 0; }) == 1, "the host knows there's a Guide button");

    run("overlay combo", 1500, [](int t) { hold(0, t >= 100 && t < 700 ? BACK | LB | RB | X : 0); });
    check(overlay_toggles == 1, "holding it toggles once");
    check(sent_with(SPECIAL_FLAG) == 0 && !quit_requested, "and does nothing else");
}

int main(void)
{
    guide_tests(1000);
    guide_tests(0xFFFFFF00u);   /* the tick counter wraps during the test */
    mouse_tests();
    disconnect_tests();
    other_tests();
    printf(failures ? "%d checks failed\n" : "all checks passed\n", failures);
    return failures != 0;
}
