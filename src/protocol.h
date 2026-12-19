// Shared constants between KeySwitch.exe (injector) and KeySwitch.dll (overlay hosted in explorer.exe).
#pragma once
#include <windows.h>

#define KS_VERSION 0x00010001u

// Hidden message-only window created by the DLL inside explorer.exe.
#define KS_HOST_CLASS   L"KeySwitchHost"
#define KS_OVERLAY_CLASS L"KeySwitchOverlay"

// Messages sent by the injector to the host window.
#define KS_MSG_STATUS   (WM_APP + 0x51)  // returns KS_VERSION when loaded
#define KS_MSG_UNLOAD   (WM_APP + 0x52)  // returns 1 after starting unload
#define KS_MSG_PREVIEW  (WM_APP + 0x53)  // shows the overlay for ~1.6 s

// Default input switcher flyout window (owned by explorer.exe, implemented in InputSwitch.dll).
#define KS_DEFAULT_FLYOUT_CLASS L"Shell_InputSwitchTopLevelWindow"

// Internal window messages.
#define KS_WM_HOTKEY    (WM_APP + 0x61)
#define KS_WM_DISMISS   (WM_APP + 0x62)
#define KS_WM_PROFILE   (WM_APP + 0x63)
#define KS_WM_TILE      (WM_APP + 0x64)

// {B9BC2A50-43C3-41AA-A086-5DB14E184BAE}  CLSID_InputSwitchControl (InputSwitch.dll)
static const GUID KS_CLSID_InputSwitchControl =
    {0xb9bc2a50, 0x43c3, 0x41aa, {0xa0, 0x86, 0x5d, 0xb1, 0x4e, 0x18, 0x4b, 0xae}};
// {B9BC2A50-43C3-41AA-A082-5DB14E184BAE}  IID_IInputSwitchControl
static const GUID KS_IID_IInputSwitchControl =
    {0xb9bc2a50, 0x43c3, 0x41aa, {0xa0, 0x82, 0x5d, 0xb1, 0x4e, 0x18, 0x4b, 0xae}};