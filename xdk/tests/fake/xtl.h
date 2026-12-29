/*
 * Just enough of the Xbox 360 SDK to run xdk/src/input_xdk.cpp on a PC, for the
 * tests in xdk/tests. Time only moves when the code sleeps.
 */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef int16_t SHORT;
typedef void *LPVOID;
typedef void *HANDLE;
#define WINAPI
#define INFINITE 0xFFFFFFFFu
#define _snprintf snprintf

#define ERROR_SUCCESS              0u
#define ERROR_EMPTY                4306u
#define ERROR_DEVICE_NOT_CONNECTED 1167u

#define XINPUT_GAMEPAD_DPAD_UP        0x0001
#define XINPUT_GAMEPAD_DPAD_DOWN      0x0002
#define XINPUT_GAMEPAD_DPAD_LEFT      0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT     0x0008
#define XINPUT_GAMEPAD_START          0x0010
#define XINPUT_GAMEPAD_BACK           0x0020
#define XINPUT_GAMEPAD_LEFT_THUMB     0x0040
#define XINPUT_GAMEPAD_RIGHT_THUMB    0x0080
#define XINPUT_GAMEPAD_LEFT_SHOULDER  0x0100
#define XINPUT_GAMEPAD_RIGHT_SHOULDER 0x0200
#define XINPUT_GAMEPAD_A              0x1000
#define XINPUT_GAMEPAD_B              0x2000
#define XINPUT_GAMEPAD_X              0x4000
#define XINPUT_GAMEPAD_Y              0x8000

#define XUSER_INDEX_ANY            0xFF
#define XINPUT_FLAG_KEYBOARD       2
#define XINPUT_KEYSTROKE_KEYDOWN   0x0001
#define XINPUT_KEYSTROKE_KEYUP     0x0002
#define XINPUT_KEYSTROKE_REPEAT    0x0004
#define XINPUT_KEYSTROKE_SHIFT     0x0008
#define XINPUT_KEYSTROKE_CTRL      0x0010
#define XINPUT_KEYSTROKE_ALT       0x0020
#define XINPUT_KEYSTROKE_ALTGR     0x0040

typedef struct {
    WORD wButtons;
    BYTE bLeftTrigger, bRightTrigger;
    SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} XINPUT_GAMEPAD;
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XINPUT_VIBRATION;
typedef struct { WORD VirtualKey, Unicode, Flags; BYTE UserIndex, HidCode; } XINPUT_KEYSTROKE;

DWORD GetTickCount(void);
void Sleep(DWORD ms);
DWORD XInputGetState(DWORD i, XINPUT_STATE *s);
DWORD XInputSetState(DWORD i, XINPUT_VIBRATION *v);
DWORD XInputGetKeystroke(DWORD user, DWORD flags, XINPUT_KEYSTROKE *k);
HANDLE CreateThread(void *sa, size_t stack, DWORD (*fn)(LPVOID), LPVOID arg, DWORD flags, DWORD *id);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
int CloseHandle(HANDLE h);

struct D3DDevice;    /* named by xdk.h, unused here */
struct D3DTexture;
