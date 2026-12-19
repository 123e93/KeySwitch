// KeySwitch.dll - injected into explorer.exe.
// Hides the stock Shell_InputSwitchTopLevelWindow ("Input Flyout") and replaces it
// with a lightweight Direct2D overlay capsule that expands immediately.
#include "protocol.h"
#include "render.h"

#include <windows.h>
#include <objbase.h>
#include <msctf.h>
#include <dwmapi.h>
#include <shlwapi.h>
#include <shellscalingapi.h>
#include <shcore.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------- types

struct SwitchProfileData {
  DWORD id;
  DWORD pad0;
  const wchar_t* langShort;  // 0x08
  const wchar_t* lang;       // 0x10
  const wchar_t* kbShort;    // 0x18
  const wchar_t* kb;         // 0x20
  DWORD f28;                 // 0x28
  DWORD f2c;
  DWORD f30;
  DWORD f34;
  DWORD f38;
  DWORD f3c;
  const wchar_t* locale;     // 0x40
  const wchar_t* font;       // 0x48
  const wchar_t* p50;        // 0x50
  const wchar_t* p58;        // 0x58
  const wchar_t* iconPath;   // 0x60
};

class SwitchCallback {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** ppv) {
    if (ppv) *ppv = this;
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() { return 1; }
  ULONG STDMETHODCALLTYPE Release() { return 1; }
  void STDMETHODCALLTYPE OnUpdateProfile(void* data);
  void STDMETHODCALLTYPE OnUpdateTsfFloatingFlags(ULONG) {}
  void STDMETHODCALLTYPE OnProfileCountChange(UINT, int) {}
  void STDMETHODCALLTYPE OnShowHide(int, int, int) {}
  void STDMETHODCALLTYPE OnImeModeItemUpdate(void*) {}
  void STDMETHODCALLTYPE OnContextFlagsChange(ULONG) {}
  void STDMETHODCALLTYPE OnModalitySelected(int) {}
  void STDMETHODCALLTYPE OnTouchKeyboardManualInvoke() {}
};

struct IInputSwitchControl {
  virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) = 0;
  virtual ULONG STDMETHODCALLTYPE AddRef() = 0;
  virtual ULONG STDMETHODCALLTYPE Release() = 0;
  virtual HRESULT STDMETHODCALLTYPE Init(int type) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetCallback(SwitchCallback* cb) = 0;
  virtual HRESULT STDMETHODCALLTYPE ShowInputSwitch(const RECT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProfileCount(UINT*, BOOL*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetCurrentProfile(void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE RegisterHotkeys() = 0;
  virtual HRESULT STDMETHODCALLTYPE ClickImeModeItem(int, int) = 0;
  virtual HRESULT STDMETHODCALLTYPE ForceHide() = 0;
  virtual HRESULT STDMETHODCALLTYPE ShowTouchKeyboardInputSwitch(int, int, const RECT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetContextFlags(DWORD*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetContextOverrideMode(int) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetCurrentImeModeItem(void*) = 0;
  virtual HRESULT STDMETHODCALLTYPE ActivateInputProfile(const wchar_t*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetUserSid(const wchar_t*) = 0;
};

struct LocalProfile {
  DWORD id = 0;
  std::wstring langShort, lang, kbShort, kb, locale;
};

struct ItemMeta {
  bool isLayout = false;
  DWORD hkl = 0;
  DWORD langid = 0;
  std::vector<std::wstring> names;
};

enum Phase { kIdle = 0, kOpening = 1, kOpen = 2, kClosing = 3 };

// ---------------------------------------------------------------- constants

const ULONGLONG kOpenMs = 90;
const ULONGLONG kCloseMs = 80;
const ULONGLONG kSlideMs = 95;
const ULONGLONG kAutoHideMs = 2600;
const ULONGLONG kClickSuppressMs = 180;
const ULONGLONG kTrayShowDebounceMs = 90;
const wchar_t kDismissOverlayClass[] = L"Shell_InputSwitchDismissOverlay";

// ---------------------------------------------------------------- globals

HINSTANCE g_inst = nullptr;
HHOOK g_kbHook = nullptr;
HWINEVENTHOOK g_fgHook = nullptr;
ULONGLONG g_lastHookRefresh = 0;
bool g_hookRefreshPending = false;
bool g_hookRefreshWarned = false;
bool g_argusForeground = false;
bool g_fgCheckPending = true;
ULONGLONG g_lastArgusCheck = 0;
HWND g_lastAppFg = nullptr;
HWINEVENTHOOK g_flyoutHook = nullptr;
HWND g_overlay = nullptr;
HWND g_host = nullptr;
HWND g_flyout = nullptr;
HWND g_dismissOverlay = nullptr;
ULONGLONG g_nextDismissSearch = 0;
bool g_nativeHiding = false;
ULONGLONG g_lastTrayShowAt = 0;
bool g_trayOpenPending = false;

OverlayRenderer g_render;
std::vector<TileView> g_items;
std::vector<ItemMeta> g_meta;
LayoutResult g_lay;
bool g_layValid = false;

Phase g_phase = kIdle;
ULONGLONG g_phaseStart = 0;
ULONGLONG g_autoHideAt = 0;
ULONGLONG g_winUpAt = 0;
ULONGLONG g_slideStart = 0;
ULONGLONG g_lastRender = 0;
ULONGLONG g_lastTopmost = 0;
ULONGLONG g_suppressUntil = 0;
ULONGLONG g_lastMouseActivity = 0;

int g_target = -1;
int g_slideFrom = -1;
bool g_sliding = false;
int g_hover = -1;
int g_closeTarget = -1;

bool g_winDown = false;
bool g_spaceSwallow = false;
int g_previewIndex = -1;
int g_cyclePending = 0;
bool g_synthBusy = false;
int g_synthPhase = 0;
int g_synthWant = -1;
int g_synthRetry = 0;
ULONGLONG g_synthAt = 0;
bool g_finishPending = false;
bool g_fromHotkey = false;
bool g_switching = false;
bool g_running = false;
bool g_previewMode = false;

bool g_lightTheme = false;
D2D1_COLOR_F g_accent = {0.0f, 0.60f, 0.83f, 1.0f};

int g_winX = 0, g_winY = 0, g_winW = 0, g_winH = 0;
float g_dpiScale = 1.0f;

IInputSwitchControl* g_ctrl = nullptr;
SwitchCallback g_cb;
int g_currentIndex = -1;

// ---------------------------------------------------------------- log

void Log(const char* fmt, ...) {
  wchar_t base[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
  std::wstring dir = std::wstring(n > 0 && n < MAX_PATH ? base : L".") + L"\\KeySwitch";
  CreateDirectoryW(dir.c_str(), nullptr);
  std::wstring path = dir + L"\\KeySwitch.log";
  FILE* f = _wfopen(path.c_str(), L"a");
  if (!f) return;
  fprintf(f, "[%llu] ", (unsigned long long)GetTickCount64());
  va_list ap;
  va_start(ap, fmt);
  vfprintf(f, fmt, ap);
  va_end(ap);
  fputc('\n', f);
  fclose(f);
}

void LogReset() {
  wchar_t base[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
  std::wstring dir = std::wstring(n > 0 && n < MAX_PATH ? base : L".") + L"\\KeySwitch";
  CreateDirectoryW(dir.c_str(), nullptr);
  std::wstring path = dir + L"\\KeySwitch.log";
  FILE* f = _wfopen(path.c_str(), L"w");
  if (f) fclose(f);
}

// ---------------------------------------------------------------- helpers

inline float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float EaseOutCubic(float t) {
  float u = 1.0f - t;
  return 1.0f - u * u * u;
}

bool HasCJKStr(const std::wstring& s) {
  for (wchar_t ch : s) {
    if ((unsigned)ch >= 0x2E80) return true;
  }
  return false;
}

std::wstring SafeStr(const wchar_t* p) {
  if (!p) return L"";
  if (IsBadStringPtrW(p, 512)) return L"";
  std::wstring s;
  for (int i = 0; i < 256 && p[i]; ++i) s.push_back(p[i]);
  return s;
}

std::wstring LocaleLangName(DWORD langid) {
  wchar_t buf[128] = {0};
  // LOCALE_SLOCALIZEDLANGUAGENAME (0x6F): e.g. "中文(简体)", "英语(美国)"
  if (GetLocaleInfoW((LCID)langid, 0x0000006F, buf, 128) > 0) return buf;
  if (GetLocaleInfoW((LCID)langid, LOCALE_SLANGUAGE, buf, 128) > 0) return buf;
  return L"";
}

std::wstring BadgeForLang(DWORD langid) {
  LANGID lid = LANGIDFROMLCID((LCID)langid);
  WORD lang = lid & 0x3FF;
  WORD sub = lid >> 10;
  if (lang == 0x04) return (sub == 2 || sub == 4) ? L"简" : L"繁";
  wchar_t buf[16] = {0};
  if (GetLocaleInfoW((LCID)langid, LOCALE_SISO639LANGNAME, buf, 16) > 0) {
    for (wchar_t* p = buf; *p; ++p) {
      if (*p >= L'a' && *p <= L'z') *p = (wchar_t)(*p - 32);
    }
    std::wstring s = buf;
    if (!s.empty()) return s;
  }
  return L"?" ;
}

// ---------------------------------------------------------------- geometry / window

void UpdateWindowPlacement() {
  POINT pt;
  GetCursorPos(&pt);
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi;
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) return;

  UINT dx = 96, dy = 96;
  if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) || dx == 0) dx = 96;
  float s = dx / 96.0f;

  int wpx = (int)ceilf(g_lay.dipW * s);
  int hpx = (int)ceilf(g_lay.dipH * s);
  float capWpx = g_lay.capW * s;
  float capHpx = g_lay.capH * s;
  int marginPx = (int)floorf(g_lay.margin * s);
  int capLeft = mi.rcWork.left + (int)(((mi.rcWork.right - mi.rcWork.left) - capWpx) * 0.5f);
  int capBottom = mi.rcWork.bottom - (int)(10.0f * s);

  g_dpiScale = s;
  g_winX = capLeft - marginPx;
  g_winY = capBottom - (int)capHpx - marginPx;
  g_winW = wpx;
  g_winH = hpx;
  Log("place: dpi=%.2f dip=%.1fx%.1f px=%dx%d at (%d,%d) mon=%ld,%ld,%ld,%ld", s, g_lay.dipW, g_lay.dipH,
      wpx, hpx, g_winX, g_winY, mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom);
}

void RefreshTheme() {
  DWORD val = 1, sz = sizeof(val);
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                    0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
    if (RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, nullptr, (BYTE*)&val, &sz) != ERROR_SUCCESS) val = 1;
    RegCloseKey(k);
  }
  g_lightTheme = (val != 0);

  DWORD col = 0;
  BOOL opaque = FALSE;
  if (SUCCEEDED(DwmGetColorizationColor(&col, &opaque))) {
    g_accent.r = (float)((col >> 16) & 0xFF) / 255.0f;
    g_accent.g = (float)((col >> 8) & 0xFF) / 255.0f;
    g_accent.b = (float)(col & 0xFF) / 255.0f;
    g_accent.a = 1.0f;
  }
}

void ForceHideFlyout(bool closeSession = true) {
  if (!g_dismissOverlay || !IsWindow(g_dismissOverlay)) {
    ULONGLONG now = GetTickCount64();
    if (now >= g_nextDismissSearch) {
      g_nextDismissSearch = now + 40;
      g_dismissOverlay = FindWindowW(kDismissOverlayClass, nullptr);
    }
  }
  bool flyVis = g_flyout && IsWindow(g_flyout) && IsWindowVisible(g_flyout);
  bool disVis = g_dismissOverlay && IsWindow(g_dismissOverlay) && IsWindowVisible(g_dismissOverlay);
  if (closeSession && (flyVis || disVis) && g_ctrl && !g_nativeHiding) {
    // Close the stock input-switch session properly (not just its visual window),
    // so the dismiss overlay goes away and the next tray click toggles a fresh show.
    g_nativeHiding = true;
    g_ctrl->ForceHide();
    g_nativeHiding = false;
  }
  if (g_flyout && IsWindow(g_flyout) && IsWindowVisible(g_flyout)) {
    ShowWindow(g_flyout, SW_HIDE);
  }
  if (g_dismissOverlay && IsWindow(g_dismissOverlay) && IsWindowVisible(g_dismissOverlay)) {
    ShowWindow(g_dismissOverlay, SW_HIDE);
  }
}

ULONGLONG g_nextFlyoutSearch = 0;
ULONGLONG g_nextProfilePoll = 0;

bool FlyoutVisible() {
  if (!g_flyout || !IsWindow(g_flyout)) {
    g_flyout = nullptr;
    ULONGLONG now = GetTickCount64();
    if (now < g_nextFlyoutSearch) return false;
    g_nextFlyoutSearch = now + 40;
    g_flyout = FindWindowW(KS_DEFAULT_FLYOUT_CLASS, nullptr);
    if (!g_flyout) return false;
  }
  return IsWindowVisible(g_flyout) != FALSE;
}

// ---------------------------------------------------------------- forward decls

void StartShow(bool fromHotkey);
void BeginHide();
void Tick();
void RenderCurrentFrame(ULONGLONG now);
void SyncCurrent(bool live);
void SwitchTo(int idx);
void UpdateSynthChord(ULONGLONG now);
void HotkeyPreviewTap();
void SetSlideTarget(int idx);
void CALLBACK FlyoutWinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
bool IsOwnSwitchActive();
void HandleNativeFlyoutShown(ULONGLONG now);

// ---------------------------------------------------------------- flyout hook (WinEvent)

bool IsOwnSwitchActive() {
  return g_switching || g_synthBusy || g_synthPhase != 0;
}

void HandleNativeFlyoutShown(ULONGLONG now) {
  if (g_argusForeground) return;
  bool own = IsOwnSwitchActive();
  ForceHideFlyout(!own);
  if (own) {
    g_trayOpenPending = true;
    g_lastTrayShowAt = now;
    Log("tray: queued while switching");
    return;
  }
  if (now < g_suppressUntil) return;
  if (g_phase == kClosing && g_closeTarget >= 0) return;
  if (now - g_lastTrayShowAt < kTrayShowDebounceMs) {
    if (g_phase == kOpening || g_phase == kOpen) g_autoHideAt = now + kAutoHideMs;
    return;
  }
  g_lastTrayShowAt = now;
  Log("tray: show phase=%d", (int)g_phase);
  if (g_phase == kIdle || g_phase == kClosing) {
    StartShow(false);
  } else {
    // Clicking the taskbar indicator again toggles the flyout off.
    g_cyclePending = 0;
    BeginHide();
  }
}

void CALLBACK FlyoutWinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
  if (!g_running || g_nativeHiding) return;
  if (idObject != OBJID_WINDOW || idChild != 0) return;
  if (!g_flyout || hwnd != g_flyout) {
    if (event != EVENT_OBJECT_SHOW) return;
    if (!hwnd || !IsWindow(hwnd)) return;
    wchar_t cls[64] = {0};
    if (!GetClassNameW(hwnd, cls, 64) || lstrcmpW(cls, KS_DEFAULT_FLYOUT_CLASS) != 0) return;
    g_flyout = hwnd;
  }
  if (IsWindowVisible(g_flyout)) {
    if (g_argusForeground) return;
    HandleNativeFlyoutShown(GetTickCount64());
  }
}

void AttachFlyoutEventHook() {
  if (g_flyoutHook) return;
  if (!g_flyout || !IsWindow(g_flyout)) g_flyout = FindWindowW(KS_DEFAULT_FLYOUT_CLASS, nullptr);
  if (!g_flyout) return;
  g_flyoutHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE, nullptr, FlyoutWinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
}

void DetachFlyoutEventHook() {
  if (g_flyoutHook) {
    UnhookWinEvent(g_flyoutHook);
    g_flyoutHook = nullptr;
  }
}

// ---------------------------------------------------------------- input synthetic switch

void WaitPump(DWORD ms) {
  ULONGLONG end = GetTickCount64() + ms;
  MSG msg;
  while (GetTickCount64() < end) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 4, QS_ALLINPUT);
  }
}

// Sends one Win+Space chord. The events must be paced: the shell's hotkey handler
// inspects modifier state when it dequeues the Space press, so an all-at-once batch is ignored.
// Sends one Win+Space chord as separate steps so the shell can be driven without blocking the
// UI thread: the phases are advanced from the message loop by UpdateSynthChord.
void SendWinDown() {
  INPUT in;
  ZeroMemory(&in, sizeof(in));
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = VK_LWIN;
  in.ki.wScan = 0x5B;
  in.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
  SendInput(1, &in, sizeof(INPUT));
}

void SendSpaceTap() {
  INPUT sp[2];
  ZeroMemory(sp, sizeof(sp));
  sp[0].type = INPUT_KEYBOARD;
  sp[0].ki.wVk = VK_SPACE;
  sp[0].ki.wScan = 0x39;
  sp[1] = sp[0];
  sp[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, sp, sizeof(INPUT));
}

void SendWinUp() {
  INPUT in;
  ZeroMemory(&in, sizeof(in));
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = VK_LWIN;
  in.ki.wScan = 0x5B;
  in.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
  SendInput(1, &in, sizeof(INPUT));
}

void SendWinSpaceTap() {
  SendWinDown();
  WaitPump(45);
  SendSpaceTap();
  WaitPump(40);
  SendWinUp();
}

// ---------------------------------------------------------------- profile matching

int MatchProfile(const LocalProfile& p, bool addAlias) {
  const int n = (int)g_items.size();
  if (p.id != 0) {
    for (int i = 0; i < n; ++i) {
      if (g_meta[i].isLayout && g_meta[i].hkl == p.id) return i;
    }
    for (int i = 0; i < n; ++i) {
      if (g_meta[i].isLayout && (g_meta[i].hkl & 0xFFFF) == (p.id & 0xFFFF)) return i;
    }
    for (int i = 0; i < n; ++i) {
      if (g_meta[i].isLayout && g_meta[i].langid == p.id) return i;
    }
    return -1;
  }
  if (p.kb.empty()) return -1;
  for (int i = 0; i < n; ++i) {
    if (g_meta[i].isLayout) continue;
    for (const std::wstring& nm : g_meta[i].names) {
      if (nm == p.kb) return i;
    }
  }
  for (int i = 0; i < n; ++i) {
    if (g_meta[i].isLayout) continue;
    for (const std::wstring& nm : g_meta[i].names) {
      if (!nm.empty() && nm.size() >= 2 && p.kb.size() >= 2 &&
          (nm.find(p.kb) != std::wstring::npos || p.kb.find(nm) != std::wstring::npos)) {
        if (addAlias) g_meta[i].names.push_back(p.kb);
        return i;
      }
    }
  }
  return -1;
}

void ApplyProfileData(const SwitchProfileData* d, bool live) {
  if (!d) return;
  LocalProfile p;
  p.id = d->id;
  p.langShort = SafeStr(d->langShort);
  p.lang = SafeStr(d->lang);
  p.kbShort = SafeStr(d->kbShort);
  p.kb = SafeStr(d->kb);
  p.locale = SafeStr(d->locale);

  int idx = MatchProfile(p, live);
  if (idx < 0) return;
  g_currentIndex = idx;

  if (live && (g_phase == kOpening || g_phase == kOpen)) {
    // While a Space-cycle is in flight/queued the overlay shows the optimistic target; do not let
    // intermediate profile updates pull the highlight backwards.
    if (g_synthBusy || g_cyclePending > 0 || g_previewIndex >= 0) return;
    if (g_target != idx) {
      if (g_target >= 0) {
        g_slideFrom = g_target;
        g_slideStart = GetTickCount64();
        g_sliding = true;
      }
      g_target = idx;
    }
    if (g_target < 0) g_sliding = false;
  }
}

void SwitchCallback::OnUpdateProfile(void* data) {
  ApplyProfileData((const SwitchProfileData*)data, true);
}

bool InitInputSwitchControl() {
  if (g_ctrl) return true;
  void* pv = nullptr;
  HRESULT hr = CoCreateInstance(KS_CLSID_InputSwitchControl, nullptr, CLSCTX_ALL, KS_IID_IInputSwitchControl, &pv);
  Log("isc: CoCreateInstance hr=0x%08X pv=%p", (unsigned)hr, pv);
  if (FAILED(hr) || !pv) return false;
  g_ctrl = (IInputSwitchControl*)pv;
  hr = g_ctrl->Init(100);
  Log("isc: Init(100) hr=0x%08X", (unsigned)hr);
  // Note: IInputSwitchControl::SetCallback is deliberately NOT used here. Inside explorer.exe it
  // faults in InputSwitch.dll (a member pointer is null for non-shell client types in that process).
  // GetCurrentProfile is polled from the overlay tick instead, which is sufficient for live updates.
  return true;
}

void SyncCurrent(bool live) {
  if (!g_ctrl) return;
  unsigned char buf[512];
  ZeroMemory(buf, sizeof(buf));
  if (SUCCEEDED(g_ctrl->GetCurrentProfile(buf))) {
    ApplyProfileData((const SwitchProfileData*)buf, live);
  }
}

// ---------------------------------------------------------------- profile enumeration (TSF)

struct ProfileKey {
  DWORD type = 0, langid = 0, hkl = 0;
  GUID clsid = {};
  GUID guidProfile = {};
};

void BuildItemsFromTSF() {
  g_items.clear();
  g_meta.clear();

  ITfInputProcessorProfiles* profs = nullptr;
  if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                              IID_ITfInputProcessorProfiles, (void**)&profs)) || !profs) {
    return;
  }
  static const GUID kIID_ITfInputProcessorProfileMgr =
      {0x71c6e74c, 0x0f28, 0x11d8, {0xa8, 0x2a, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c}};
  ITfInputProcessorProfileMgr* mgr = nullptr;
  if (FAILED(profs->QueryInterface(kIID_ITfInputProcessorProfileMgr, (void**)&mgr)) || !mgr) {
    profs->Release();
    return;
  }

  std::vector<ProfileKey> seen;
  IEnumTfInputProcessorProfiles* en = nullptr;
  if (SUCCEEDED(mgr->EnumProfiles(0, &en)) && en) {
    TF_INPUTPROCESSORPROFILE p;
    ULONG fetched = 0;
    while ((en->Next(1, &p, &fetched)) == S_OK && fetched == 1) {
      if (p.dwProfileType != TF_PROFILETYPE_INPUTPROCESSOR && p.dwProfileType != TF_PROFILETYPE_KEYBOARDLAYOUT) continue;
      if ((p.dwFlags & 2) == 0) continue;  // TF_IPP_FLAG_ENABLED
      if (!IsEqualGUID(p.catid, GUID_TFCAT_TIP_KEYBOARD)) continue;
      if (p.langid == 0) continue;

      bool dup = false;
      DWORD hkl32 = (DWORD)(ULONG_PTR)p.hkl;
      for (const ProfileKey& k : seen) {
        if (k.type != p.dwProfileType || k.langid != p.langid) continue;
        if (p.dwProfileType == TF_PROFILETYPE_KEYBOARDLAYOUT) {
          if (k.hkl == hkl32) { dup = true; break; }
        } else {
          if (IsEqualGUID(k.clsid, p.clsid) && IsEqualGUID(k.guidProfile, p.guidProfile)) { dup = true; break; }
        }
      }
      if (dup) continue;
      ProfileKey key;
      key.type = p.dwProfileType;
      key.langid = p.langid;
      key.hkl = hkl32;
      key.clsid = p.clsid;
      key.guidProfile = p.guidProfile;
      seen.push_back(key);

      TileView v;
      ItemMeta m;
      m.langid = p.langid;
      DWORD sayLang = p.langid;

      if (p.dwProfileType == TF_PROFILETYPE_KEYBOARDLAYOUT) {
        m.isLayout = true;
        m.hkl = hkl32;
        std::wstring text;
        wchar_t sub[64];
        swprintf(sub, 64, L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts\\%08X", hkl32 & 0xFFFF);
        HKEY hk = nullptr;
        LONG ro = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ, &hk);
        if (ro == ERROR_SUCCESS) {
          wchar_t val[128] = {0};
          DWORD sz = sizeof(val), type = 0;
          LONG rq = RegQueryValueExW(hk, L"Layout Text", nullptr, &type, (BYTE*)val, &sz);
          if (rq == ERROR_SUCCESS && type == REG_SZ && val[0]) {
            text = val;
          }
          Log("layout: hkl=0x%08X open=ok query=%ld textLen=%d", hkl32, ro, (int)text.size());
          RegCloseKey(hk);
        } else {
          Log("layout: hkl=0x%08X open=%ld (%ls)", hkl32, ro, sub);
        }
        if (text.empty()) {
          wchar_t code[16] = {0};
          if (GetLocaleInfoW((LCID)p.langid, LOCALE_SISO639LANGNAME, code, 16) > 0) {
            for (wchar_t* q = code; *q; ++q) {
              if (*q >= L'a' && *q <= L'z') *q = (wchar_t)(*q - 32);
            }
            text = code;
          }
        }
        if (text.empty()) text = L"??";
        v.title = text;
        bool asciiOnly = true;
        for (wchar_t ch : text) {
          if ((unsigned)ch > 0x7E) { asciiOnly = false; break; }
        }
        if (!asciiOnly) v.title = LocaleLangName(p.langid);
        v.subtitle = LocaleLangName(p.langid);
        v.badge = BadgeForLang(sayLang);
        m.names.push_back(v.title);
        m.names.push_back(LocaleLangName(p.langid));
      } else {
        m.isLayout = false;
        BSTR desc = nullptr;
        std::wstring title;
        if (SUCCEEDED(profs->GetLanguageProfileDescription(p.clsid, p.langid, p.guidProfile, &desc)) && desc) {
          title = desc;
          SysFreeString(desc);
        }
        if (title.empty()) title = L"Input Method";
        v.title = title;
        v.subtitle = LocaleLangName(p.langid);
        v.badge = BadgeForLang(sayLang);
        m.names.push_back(title);
        m.names.push_back(LocaleLangName(p.langid));
      }
      g_items.push_back(v);
      g_meta.push_back(m);
    }
    en->Release();
  }
  mgr->Release();
  profs->Release();
}

// ---------------------------------------------------------------- show / hide

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: {
      POINT pt;
      pt.x = (short)LOWORD(lp);
      pt.y = (short)HIWORD(lp);
      float dx = pt.x / g_dpiScale;
      float dy = pt.y / g_dpiScale;
      for (size_t i = 0; i < g_lay.tiles.size(); ++i) {
        const D2D1_RECT_F& r = g_lay.tiles[i];
        if (dx >= r.left && dx <= r.right && dy >= r.top && dy <= r.bottom) {
          PostMessageW(hwnd, KS_WM_TILE, (WPARAM)i, 0);
          return 0;
        }
      }
      return 0;
    }
    case WM_RBUTTONDOWN:
      BeginHide();
      return 0;
    case KS_WM_TILE: {
      int idx = (int)wp;
      if (g_phase == kOpening || g_phase == kOpen) {
        g_closeTarget = idx;
        BeginHide();
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case KS_MSG_STATUS:
      return (LRESULT)KS_VERSION;
    case KS_MSG_UNLOAD:
      PostQuitMessage(0);
      return 1;
    case KS_MSG_PREVIEW: {
      if (g_phase == kIdle) {
        StartShow(false);
        g_autoHideAt = GetTickCount64() + 1600;
        g_previewMode = true;
      }
      return 1;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlushPendingTrayOpen() {
  if (!g_trayOpenPending) return;
  g_trayOpenPending = false;
  if (g_phase == kIdle) {
    if (g_ctrl && !g_nativeHiding) {
      g_nativeHiding = true;
      g_ctrl->ForceHide();
      g_nativeHiding = false;
    }
    StartShow(false);
  }
}

void StartShow(bool fromHotkey) {
  if (!g_layValid || g_items.empty() || g_argusForeground) return;
  ULONGLONG now = GetTickCount64();
  if (g_phase == kIdle) {
    g_trayOpenPending = false;
    RefreshTheme();
    SyncCurrent(false);
    g_target = g_currentIndex;
    g_sliding = false;
    g_slideFrom = -1;
    g_hover = -1;
    g_closeTarget = -1;
    g_previewMode = false;
    g_fromHotkey = fromHotkey;
    g_winUpAt = 0;
    g_previewIndex = -1;
    g_cyclePending = 0;
    g_synthBusy = false;
    g_synthPhase = 0;
    g_synthWant = -1;
    g_synthAt = 0;
    g_finishPending = false;
    g_autoHideAt = now + (fromHotkey ? 4000 : kAutoHideMs);
    Log("show: hotkey=%d target=%d items=%d", (int)fromHotkey, g_target, (int)g_items.size());

    UpdateWindowPlacement();
    AttachFlyoutEventHook();
    ForceHideFlyout();

    timeBeginPeriod(1);
    g_phase = kOpening;
    g_phaseStart = now;
    ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
    SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_lastRender = 0;
  } else if (g_phase == kClosing) {
    g_phase = kOpening;
    g_phaseStart = now;
    g_fromHotkey = fromHotkey;
    g_winUpAt = 0;
    g_previewMode = false;
    g_cyclePending = 0;
    g_previewIndex = -1;
    g_synthWant = -1;
    g_closeTarget = -1;
    g_autoHideAt = now + (fromHotkey ? 4000 : kAutoHideMs);
    Log("show: resume hotkey=%d", (int)fromHotkey);
  } else {
    g_autoHideAt = now + (g_fromHotkey ? 4000 : kAutoHideMs);
  }
  ForceHideFlyout();
}

void BeginHide() {
  if (g_phase != kOpening && g_phase != kOpen) return;
  g_phase = kClosing;
  g_phaseStart = GetTickCount64();
  g_hover = -1;
}

void FinishHide() {
  // A synthetic chord may still be in flight (Win released mid-switch): let it finish first.
  if (g_synthBusy || g_synthPhase != 0) {
    g_finishPending = true;
    return;
  }
  ShowWindow(g_overlay, SW_HIDE);
  timeEndPeriod(1);
  Log("hide: done closeTarget=%d", g_closeTarget);
  ULONGLONG now = GetTickCount64();
  if (g_fromHotkey && g_closeTarget < 0) {
    // The stock flyout can appear lazily (cold start) after our overlay already closed.
    // Hide it silently for a moment instead of re-opening our overlay.
    g_suppressUntil = now + kClickSuppressMs;
  }
  g_phase = kIdle;
  g_hover = -1;
  g_sliding = false;
  g_slideFrom = -1;
  g_winUpAt = 0;
  g_previewIndex = -1;
  g_cyclePending = 0;
  g_synthBusy = false;
  g_synthPhase = 0;
  g_synthWant = -1;
  g_synthAt = 0;
  g_finishPending = false;
  if (g_closeTarget >= 0) {
    int t = g_closeTarget;
    g_closeTarget = -1;
    SwitchTo(t);
  }
}

void SetSlideTarget(int idx) {
  if (idx < 0 || idx == g_target) return;
  if (g_target >= 0) {
    g_slideFrom = g_target;
    g_slideStart = GetTickCount64();
    g_sliding = true;
  } else {
    g_sliding = false;
    g_slideFrom = -1;
  }
  g_target = idx;
}

// Each Space tap under a held Win starts one shell switch. The chord (Win down, Space, Win up)
// is sent in separate steps advanced from the message loop so frames keep rendering while the
// shell processes it; the highlight moves immediately on the tap (optimistic preview).
void UpdateSynthChord(ULONGLONG now) {
  bool visible = (g_phase == kOpening || g_phase == kOpen);
  if (g_synthPhase == 0) {
    if (g_cyclePending <= 0 || !visible) return;
    g_synthBusy = true;
    g_synthRetry = 0;
    SyncCurrent(false);
    int cur = g_currentIndex >= 0 ? g_currentIndex : 0;
    g_synthWant = (cur + 1) % (int)g_items.size();
    SendWinDown();
    g_synthPhase = 1;
    g_synthAt = now;
    return;
  }
  if (g_synthPhase == 1) {
    if (now - g_synthAt >= 45) {
      SendSpaceTap();
      g_synthPhase = 2;
      g_synthAt = now;
    }
    return;
  }
  if (g_synthPhase == 2) {
    if (now - g_synthAt >= 40) {
      SendWinUp();
      g_synthPhase = 3;
      g_synthAt = now;
    }
    return;
  }
  if (now - g_synthAt < 30) return;
  ForceHideFlyout();
  SyncCurrent(false);
  if (g_currentIndex != g_synthWant) {
    if (now - g_synthAt >= 180) {
      if (g_synthRetry < 3 && g_phase != kClosing) {
        g_synthRetry++;
        SyncCurrent(false);
        int cur = g_currentIndex >= 0 ? g_currentIndex : 0;
        g_synthWant = (cur + 1) % (int)g_items.size();
        SendWinDown();
        g_synthPhase = 1;
        g_synthAt = now;
        Log("cycle: retry=%d cur=%d want=%d", g_synthRetry, g_currentIndex, g_synthWant);
        return;
      }
      Log("cycle: give up cur=%d want=%d", g_currentIndex, g_synthWant);
      g_cyclePending = 0;
      g_previewIndex = -1;
      if (g_phase != kClosing) SetSlideTarget(g_currentIndex);
    }
    return;
  }
  if (g_cyclePending > 0) g_cyclePending--;
  Log("cycle: step ok cur=%d pending=%d", g_currentIndex, g_cyclePending);
  g_synthBusy = false;
  g_synthPhase = 0;
  g_synthWant = -1;
  g_synthAt = 0;
  g_suppressUntil = now + 180;
  g_autoHideAt = now + 5000;
  ForceHideFlyout();
  if (g_cyclePending <= 0) {
    g_previewIndex = -1;
    if (g_finishPending) {
      g_finishPending = false;
      FinishHide();
    }
  }
  FlushPendingTrayOpen();
}

void HotkeyPreviewTap() {
  ULONGLONG now = GetTickCount64();
  if (g_phase == kIdle) {
    StartShow(true);
  } else {
    if (g_phase == kClosing) {
      g_finishPending = false;
      g_phase = kOpening;
      g_phaseStart = now;
    }
    g_autoHideAt = now + 5000;
    ForceHideFlyout();
  }
  int n = (int)g_items.size();
  if (n < 2) return;
  int base = (g_cyclePending > 0 && g_previewIndex >= 0) ? g_previewIndex : g_currentIndex;
  if (base < 0) base = g_target >= 0 ? g_target : 0;
  g_previewIndex = (base + 1) % n;
  g_cyclePending++;
  SetSlideTarget(g_previewIndex);
  Log("cycle: tap preview=%d pending=%d cur=%d", g_previewIndex, g_cyclePending, g_currentIndex);
}

void SwitchTo(int idx) {
  const int n = (int)g_items.size();
  if (idx < 0 || idx >= n) return;
  g_switching = true;
  Log("switch: -> %d (current=%d)", idx, g_currentIndex);
  for (int step = 0; step < n; ++step) {
    SyncCurrent(false);
    if (g_currentIndex == idx) break;
    SendWinSpaceTap();
    WaitPump(230);
    SyncCurrent(false);
    Log("switch: step=%d current=%d", step, g_currentIndex);
  }
  SyncCurrent(false);
  g_switching = false;
  g_winUpAt = 0;
  g_suppressUntil = GetTickCount64() + kClickSuppressMs;
  ForceHideFlyout();
  FlushPendingTrayOpen();
}

// ---------------------------------------------------------------- keyboard hook

LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
  if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wParam, lParam);
  if (g_argusForeground) return CallNextHookEx(nullptr, code, wParam, lParam);
  const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lParam;
  bool injected = (k->flags & LLKHF_INJECTED) != 0;
  bool isWin = (k->vkCode == VK_LWIN || k->vkCode == VK_RWIN);
  bool isSpace = (k->vkCode == VK_SPACE);
  bool down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
  bool up = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
  bool overlayOpen = (g_phase == kOpening || g_phase == kOpen);

  // The overlay drives the switch itself for every Space tap under a held Win key; our own
// synthetic chord events and click-switch chords must not be mistaken for user input.
  if (g_switching) return CallNextHookEx(nullptr, code, wParam, lParam);
  // Ignore every injected key event: our synthetic chords must pass through untouched,
  // and other programs must not be able to hijack the hotkey by simulating Win/Space.
  if (injected) return CallNextHookEx(nullptr, code, wParam, lParam);

  // Swallow the release that matches a Space press we consumed.
  if (up && isSpace && g_spaceSwallow) {
    g_spaceSwallow = false;
    return 1;
  }
  if (down && isWin) {
    g_winDown = true;
  } else if (down && isSpace && g_winDown) {
    // Swallow the physical Space and switch ourselves so every tap cycles reliably while Win is held.
    if (!g_spaceSwallow) {
      g_spaceSwallow = true;
      HotkeyPreviewTap();
    }
    return 1;
  } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
    if (isWin) {
      g_winDown = false;
      // Releasing Win closes the overlay immediately (a chord still in flight finishes quietly).
      if (overlayOpen && !g_previewMode && g_fromHotkey) {
        g_cyclePending = 0;
        BeginHide();
      }
    }
  } else if (down && overlayOpen && !g_previewMode && !isWin) {
    // Any other key dismisses the overlay and is passed through to the target app.
    g_cyclePending = 0;
    BeginHide();
  }
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

void RefreshKeyboardHook() {
  HHOOK old = g_kbHook;
  g_kbHook = nullptr;
  if (old) UnhookWindowsHookEx(old);
  g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_inst, 0);
  if (!g_kbHook) {
    g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_inst, 0);
    if (!g_kbHook && !g_hookRefreshWarned) {
      g_hookRefreshWarned = true;
      Log("hook: refresh failed err=%lu", (unsigned long)GetLastError());
    }
  }
  g_lastHookRefresh = GetTickCount64();
}

void CALLBACK ForegroundWinEventProc(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD) {
  if (event == EVENT_SYSTEM_FOREGROUND) {
    g_hookRefreshPending = true;
    g_fgCheckPending = true;
  }
}

bool IsArgusForeground() {
  HWND fg = GetForegroundWindow();
  if (!fg) fg = g_lastAppFg;
  bool shellLike = false;
  if (fg) {
    wchar_t cls[64] = {0};
    GetClassNameW(fg, cls, 64);
    shellLike = !wcscmp(cls, L"Shell_TrayWnd") ||
                !wcscmp(cls, L"Shell_InputSwitchTopLevelWindow") ||
                !wcscmp(cls, L"Shell_InputSwitchDismissOverlay") ||
                !wcscmp(cls, L"KeySwitchOverlay") ||
                !wcscmp(cls, L"KeySwitchHost") ||
                !wcscmp(cls, L"Progman") ||
                !wcscmp(cls, L"WorkerW") ||
                !wcscmp(cls, L"ForegroundStaging") ||
                !wcscmp(cls, L"MultitaskingViewFrame") ||
                !wcscmp(cls, L"TaskListThumbnailWnd") ||
                !wcscmp(cls, L"ApplicationManager_ImmersiveShellWindow") ||
                wcsstr(cls, L"InputSite") != nullptr ||
                !wcscmp(cls, L"Windows.UI.Core.CoreWindow");
    if (!shellLike) g_lastAppFg = fg;
  }
  HWND target = shellLike && g_lastAppFg ? g_lastAppFg : fg;
  if (!target || !IsWindowVisible(target) || IsIconic(target)) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(target, &pid);
  bool argus = false;
  if (pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
      wchar_t path[512];
      DWORD sz = 512;
      if (QueryFullProcessImageNameW(h, 0, path, &sz)) {
        const wchar_t* base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        argus = _wcsnicmp(base, L"argus", 5) == 0;
      }
      CloseHandle(h);
    }
  }
  if (!argus) {
    wchar_t title[256] = {0};
    if (GetWindowTextW(target, title, 256)) {
      for (const wchar_t* p = title; *p; ++p) {
        if (_wcsnicmp(p, L"argus", 5) == 0) { argus = true; break; }
      }
    }
  }
  return argus;
}

// ---------------------------------------------------------------- rendering

void RenderCurrentFrame(ULONGLONG now) {
  if (g_phase == kIdle || !g_layValid) return;
  float alpha = 1.0f, ty = 0.0f, sc = 1.0f;
  if (g_phase == kOpening) {
    float t = Clamp01((float)(now - g_phaseStart) / (float)kOpenMs);
    float e = EaseOutCubic(t);
    alpha = e;
    ty = (1.0f - e) * 10.0f;
    sc = 0.965f + 0.035f * e;
    if (t >= 1.0f) {
      g_phase = kOpen;
    }
  } else if (g_phase == kClosing) {
    float t = Clamp01((float)(now - g_phaseStart) / (float)kCloseMs);
    float e = t * t;
    alpha = 1.0f - e;
    ty = e * 5.0f;
    sc = 1.0f - 0.02f * e;
  }

  float slideT = 1.0f;
  if (g_sliding) {
    float st = (float)(now - g_slideStart) / (float)kSlideMs;
    if (st >= 1.0f) {
      g_sliding = false;
      g_slideFrom = -1;
      slideT = 1.0f;
    } else {
      slideT = EaseOutCubic(Clamp01(st));
    }
  }

  FrameParams fp;
  fp.items = &g_items;
  fp.target = g_target;
  fp.slideFrom = g_sliding ? g_slideFrom : -1;
  fp.slideT = slideT;
  fp.hover = g_hover;
  fp.alpha = alpha;
  fp.translateY = ty;
  fp.scale = sc;
  fp.light = g_lightTheme;
  fp.accent = g_accent;
  fp.dpi = 96.0f * g_dpiScale;

  static int s_renderLogs = 0;
  ULONGLONG rt0 = GetTickCount64();
  if (g_render.Render(g_winW, g_winH, g_lay, fp)) {
    if (!g_render.Present(g_overlay, g_winX, g_winY, g_winW, g_winH)) {
      if (s_renderLogs < 8) { ++s_renderLogs; Log("present fail: %s", g_render.LastError()); }
    }
  } else {
    if (s_renderLogs < 8) { ++s_renderLogs; Log("render fail: %s", g_render.LastError()); }
  }
  static int s_frameLogs = 0;
  if (s_frameLogs < 6) { ++s_frameLogs; Log("frame: phase=%d ms=%llu", (int)g_phase, (unsigned long long)(GetTickCount64() - rt0)); }
}

void UpdateHover() {
  POINT pt;
  int h = -1;
  if (g_phase == kOpening || g_phase == kOpen) {
    if (GetCursorPos(&pt)) {
      float dx = (pt.x - g_winX) / g_dpiScale;
      float dy = (pt.y - g_winY) / g_dpiScale;
      for (size_t i = 0; i < g_lay.tiles.size(); ++i) {
        const D2D1_RECT_F& r = g_lay.tiles[i];
        if (dx >= r.left && dx <= r.right && dy >= r.top && dy <= r.bottom) {
          h = (int)i;
          break;
        }
      }
    }
    if (h >= 0) g_autoHideAt = GetTickCount64() + 1500;
  }
  g_hover = h;
}

void Tick() {
  ULONGLONG now = GetTickCount64();

  if (g_fgCheckPending || now - g_lastArgusCheck >= 150) {
    g_fgCheckPending = false;
    g_lastArgusCheck = now;
    bool nowArgus = IsArgusForeground();
    if (nowArgus != g_argusForeground) {
      g_argusForeground = nowArgus;
      Log("argus: foreground=%d", (int)nowArgus);
      if (nowArgus) {
        g_winDown = false;
        g_spaceSwallow = false;
        g_cyclePending = 0;
        g_previewIndex = -1;
        g_trayOpenPending = false;
        if (g_phase == kOpening || g_phase == kOpen) BeginHide();
      }
    }
  }

  if (now - g_lastHookRefresh >= 500) g_hookRefreshPending = true;
  if (g_hookRefreshPending && !g_switching && !g_synthBusy && g_synthPhase == 0 && !g_winDown) {
    g_hookRefreshPending = false;
    RefreshKeyboardHook();
  }

  if (g_ctrl && now >= g_nextProfilePoll) {
    bool active = (g_phase == kOpening || g_phase == kOpen);
    g_nextProfilePoll = now + (active ? 30 : 150);
    SyncCurrent(active);
  }

  bool vis = FlyoutVisible();
  if (vis && !g_argusForeground) {
    HandleNativeFlyoutShown(now);
  }
  if (g_phase != kIdle) {
    if (g_argusForeground && (g_phase == kOpening || g_phase == kOpen)) BeginHide();
    // Keep any late native swallow window away from our overlay (unless Argus is foreground).
    if (!g_argusForeground) ForceHideFlyout(!IsOwnSwitchActive());
    // Re-assert topmost periodically in case another topmost window appeared above us.
    if (now - g_lastTopmost >= 120) {
      g_lastTopmost = now;
      SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
  }
  if (g_trayOpenPending && !IsOwnSwitchActive() && g_phase == kIdle) FlushPendingTrayOpen();
  // The flyout may be created lazily after our first show: attach the event hook once it exists.
  if (g_phase != kIdle && !g_flyoutHook) AttachFlyoutEventHook();

  if (g_phase == kOpening || g_phase == kOpen) {
    UpdateSynthChord(now);
    if ((g_phase == kOpening || g_phase == kOpen) && !g_synthBusy && g_cyclePending <= 0) {
      UpdateHover();
      if (g_autoHideAt != 0 && now >= g_autoHideAt) BeginHide();
    }
  } else if (g_phase == kClosing) {
    UpdateSynthChord(now);
    if (now - g_phaseStart >= kCloseMs) FinishHide();
  }
}

// ---------------------------------------------------------------- cleanup / thread

void Cleanup() {
  if (g_phase != kIdle) {
    timeEndPeriod(1);
    g_phase = kIdle;
  }
  DetachFlyoutEventHook();
  if (g_kbHook) {
    UnhookWindowsHookEx(g_kbHook);
    g_kbHook = nullptr;
  }
  if (g_fgHook) {
    UnhookWinEvent(g_fgHook);
    g_fgHook = nullptr;
  }
  if (g_overlay) {
    DestroyWindow(g_overlay);
    g_overlay = nullptr;
  }
  if (g_host) {
    DestroyWindow(g_host);
    g_host = nullptr;
  }
  g_render.Shutdown();
  if (g_ctrl) {
    g_ctrl->Release();
    g_ctrl = nullptr;
  }
  UnregisterClassW(KS_OVERLAY_CLASS, g_inst);
  UnregisterClassW(KS_HOST_CLASS, g_inst);
  CoUninitialize();
}

DWORD WINAPI HostThread(LPVOID) {
  if (FindWindowExW(HWND_MESSAGE, nullptr, KS_HOST_CLASS, nullptr)) {
    FreeLibraryAndExitThread(g_inst, 0);
    return 0;
  }

  LogReset();
  Log("host: thread start");
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (!g_render.Init()) {
    Log("render: init failed");
    CoUninitialize();
    FreeLibraryAndExitThread(g_inst, 1);
    return 1;
  }
  Log("render: init ok");

  WNDCLASSEXW wc;
  ZeroMemory(&wc, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = HostWndProc;
  wc.hInstance = g_inst;
  wc.lpszClassName = KS_HOST_CLASS;
  RegisterClassExW(&wc);

  ZeroMemory(&wc, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = OverlayWndProc;
  wc.hInstance = g_inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = KS_OVERLAY_CLASS;
  RegisterClassExW(&wc);

  g_host = CreateWindowExW(0, KS_HOST_CLASS, L"KeySwitchHost", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_inst, nullptr);
  g_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                              KS_OVERLAY_CLASS, L"KeySwitchOverlay", WS_POPUP, 0, 0, 8, 8,
                              nullptr, nullptr, g_inst, nullptr);
  if (!g_host || !g_overlay) {
    Log("win: create failed host=%p overlay=%p err=%lu", g_host, g_overlay, (unsigned long)GetLastError());
    Cleanup();
    FreeLibraryAndExitThread(g_inst, 1);
    return 1;
  }
  Log("win: created host=%p overlay=%p", g_host, g_overlay);

  BuildItemsFromTSF();
  Log("tsf: items=%d", (int)g_items.size());
  g_layValid = g_render.ComputeLayout(g_items, &g_lay);
  if (!g_layValid) {
    Cleanup();
    FreeLibraryAndExitThread(g_inst, 1);
    return 1;
  }
  Log("layout: dipW=%.1f capW=%.1f", g_lay.dipW, g_lay.capW);
  for (size_t i = 0; i < g_lay.tiles.size(); ++i) {
    Log("layout: tile[%d] %.1f..%.1f", (int)i, g_lay.tiles[i].left, g_lay.tiles[i].right);
  }

  InitInputSwitchControl();
  SyncCurrent(false);
  Log("isc: currentIndex=%d", g_currentIndex);

  // Warm up Direct2D/WIC and the layered-window path at load time so the first open is instant.
  RefreshTheme();
  UpdateWindowPlacement();
  {
    FrameParams fp;
    fp.items = &g_items;
    fp.target = g_currentIndex;
    fp.slideFrom = -1;
    fp.slideT = 1.0f;
    fp.hover = -1;
    fp.alpha = 1.0f;
    fp.translateY = 0.0f;
    fp.scale = 1.0f;
    fp.light = g_lightTheme;
    fp.accent = g_accent;
    fp.dpi = 96.0f * g_dpiScale;
    ULONGLONG t0 = GetTickCount64();
    bool ok = g_render.Render(g_winW, g_winH, g_lay, fp);
    Log("warmup: render=%d ms=%llu", (int)ok, (unsigned long long)(GetTickCount64() - t0));
  }

  g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_inst, 0);
  if (!g_kbHook) {
    Log("hook: failed err=%lu", (unsigned long)GetLastError());
    Cleanup();
    FreeLibraryAndExitThread(g_inst, 1);
    return 1;
  }
  Log("hook: installed, pump start");
  g_lastHookRefresh = GetTickCount64();
  g_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                             ForegroundWinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);

  g_running = true;
  MSG msg;
  while (g_running) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) {
        g_running = false;
        break;
      }
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (!g_running) break;
    Tick();
    if (g_phase != kIdle) {
      ULONGLONG now = GetTickCount64();
      if (now - g_lastRender >= 6) {
        RenderCurrentFrame(now);
        g_lastRender = now;
      }
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_ALLINPUT);
    } else {
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 8, QS_ALLINPUT);
    }
  }

  Cleanup();
  Log("host: thread exit");
  FreeLibraryAndExitThread(g_inst, 0);
  return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_inst = hinst;
    DisableThreadLibraryCalls(hinst);
    HANDLE th = CreateThread(nullptr, 0, HostThread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
  }
  return TRUE;
}