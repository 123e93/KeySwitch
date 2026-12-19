// KeySwitch.exe - standalone injector / controller for KeySwitch.dll.
// Run without arguments for the small GUI (one-click inject / restore); CLI flags stay available.
#include "protocol.h"
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <objbase.h>
#include <gdiplus.h>
#include <cstdio>
#include <cstdarg>
#include <cwchar>
#include <string>

#include "dll_blob.inc"

namespace {

void Out(const wchar_t* fmt, ...) {
  wchar_t buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vswprintf(buf, 1023, fmt, ap);
  buf[1023] = 0;
  va_end(ap);
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  if (h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
    DWORD w = 0;
    WriteConsoleW(h, buf, (DWORD)wcslen(buf), &w, nullptr);
    WriteConsoleW(h, L"\r\n", 2, &w, nullptr);
  } else {
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
      std::string s((size_t)n - 1, '\0');
      WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n - 1, nullptr, nullptr);
      fwrite(s.data(), 1, s.size(), stdout);
    }
    fputc('\n', stdout);
    fflush(stdout);
  }
}

DWORD FindExplorerPid() {
  HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
  DWORD pid = 0;
  if (tray) GetWindowThreadProcessId(tray, &pid);
  if (pid) return pid;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32W pe;
  pe.dwSize = sizeof(pe);
  if (Process32FirstW(snap, &pe)) {
    do {
      if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
        pid = pe.th32ProcessID;
        break;
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return pid;
}

HWND FindHost() {
  return FindWindowExW(HWND_MESSAGE, nullptr, KS_HOST_CLASS, nullptr);
}

bool HostActive() {
  HWND host = FindHost();
  if (!host) return false;
  DWORD_PTR res = 0;
  return SendMessageTimeoutW(host, KS_MSG_STATUS, 0, 0, SMTO_ABORTIFHUNG, 800, &res) && res != 0;
}

std::wstring DllPath() {
  wchar_t base[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
  std::wstring dir = (n > 0 && n < MAX_PATH) ? base : L"C:\\";
  dir += L"\\KeySwitch";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir + L"\\KeySwitch.dll";
}

bool WriteDllFile(const std::wstring& path) {
  // Skip rewriting when the on-disk file already matches the embedded blob.
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    LARGE_INTEGER sz;
    bool same = false;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart == (LONGLONG)kDllBlobSize) {
      unsigned char* buf = new unsigned char[kDllBlobSize];
      DWORD got = 0;
      if (ReadFile(f, buf, kDllBlobSize, &got, nullptr) && got == kDllBlobSize) {
        same = memcmp(buf, kDllBlob, kDllBlobSize) == 0;
      }
      delete[] buf;
    }
    CloseHandle(f);
    if (same) return true;
  }
  f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED) {
      // A previous build may still be mapped by explorer.exe: move it aside and retry.
      std::wstring old = path + L".old";
      MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
      f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
  }
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  BOOL ok = WriteFile(f, kDllBlob, kDllBlobSize, &written, nullptr);
  CloseHandle(f);
  return ok && written == kDllBlobSize;
}

bool IsKeySwitchModuleName(const wchar_t* name) {
  if (_wcsnicmp(name, L"KeySwitch", 9) != 0) return false;
  size_t len = wcslen(name);
  return len >= 13 && _wcsicmp(name + len - 4, L".dll") == 0;
}

HMODULE FindKeySwitchModule(DWORD pid) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if (snap == INVALID_HANDLE_VALUE) return nullptr;
  MODULEENTRY32W me;
  ZeroMemory(&me, sizeof(me));
  me.dwSize = sizeof(me);
  HMODULE found = nullptr;
  if (Module32FirstW(snap, &me)) {
    do {
      if (IsKeySwitchModuleName(me.szModule)) {
        found = (HMODULE)me.modBaseAddr;
        break;
      }
    } while (Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return found;
}

bool FreeRemoteModule(DWORD pid, HMODULE mod) {
  HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                 PROCESS_QUERY_LIMITED_INFORMATION,
                             FALSE, pid);
  if (!hProc) return false;
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  FARPROC freeLib = GetProcAddress(k32, "FreeLibrary");
  if (!freeLib) {
    CloseHandle(hProc);
    return false;
  }
  HANDLE th = CreateRemoteThread(hProc, nullptr, 0, (LPTHREAD_START_ROUTINE)freeLib, mod, 0, nullptr);
  bool ok = false;
  if (th) {
    WaitForSingleObject(th, 3000);
    DWORD code = 0;
    if (GetExitCodeThread(th, &code)) ok = code != 0;
    CloseHandle(th);
  }
  CloseHandle(hProc);
  return ok;
}

bool EnsureModuleUnloaded(DWORD pid, int maxFreeCalls) {
  for (int i = 0; i < maxFreeCalls; ++i) {
    HMODULE mod = FindKeySwitchModule(pid);
    if (!mod) return true;
    FreeRemoteModule(pid, mod);
    Sleep(35);
  }
  return FindKeySwitchModule(pid) == nullptr;
}

bool InjectDll(DWORD pid, const std::wstring& dllPath, DWORD* errOut) {
  *errOut = 0;
  HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                 PROCESS_QUERY_LIMITED_INFORMATION,
                             FALSE, pid);
  if (!hProc) {
    *errOut = GetLastError();
    return false;
  }
  size_t bytes = (dllPath.size() + 1) * sizeof(wchar_t);
  void* remote = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!remote) {
    *errOut = GetLastError();
    CloseHandle(hProc);
    return false;
  }
  if (!WriteProcessMemory(hProc, remote, dllPath.c_str(), bytes, nullptr)) {
    *errOut = GetLastError();
    VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
    CloseHandle(hProc);
    return false;
  }

  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  FARPROC loadLib = GetProcAddress(k32, "LoadLibraryW");
  HANDLE th = CreateRemoteThread(hProc, nullptr, 0, (LPTHREAD_START_ROUTINE)loadLib, remote, 0, nullptr);
  if (!th) {
    *errOut = GetLastError();
    VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
    CloseHandle(hProc);
    return false;
  }
  WaitForSingleObject(th, 8000);
  DWORD exitCode = 0;
  GetExitCodeThread(th, &exitCode);
  CloseHandle(th);
  VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
  CloseHandle(hProc);
  if (exitCode == 0) {
    *errOut = ERROR_MOD_NOT_FOUND;
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- actions (shared by CLI and GUI)

bool ActionInject(std::wstring* msg) {
  wchar_t buf[512];
  if (FindHost()) {
    *msg = L"覆盖层已经在运行。";
    return true;
  }
  DWORD pid = FindExplorerPid();
  if (!pid) {
    *msg = L"未找到 explorer.exe 进程。";
    return false;
  }
  std::wstring dllPath = DllPath();
  if (FindKeySwitchModule(pid)) {
    EnsureModuleUnloaded(pid, 40);
  }
  std::wstring injectPath = dllPath;
  if (FindKeySwitchModule(pid)) {
    // A stale copy is still pinned in explorer; use a unique file name so LoadLibrary runs DllMain.
    unsigned hash = 2166136261u;
    for (size_t i = 0; i < kDllBlobSize; ++i) {
      hash ^= kDllBlob[i];
      hash *= 16777619u;
    }
    wchar_t name[64];
    swprintf(name, 64, L"KeySwitch_%08X.dll", hash);
    size_t slash = dllPath.find_last_of(L"\\/");
    injectPath = (slash == std::wstring::npos ? L"" : dllPath.substr(0, slash + 1)) + name;
  }
  if (!WriteDllFile(injectPath)) {
    swprintf(buf, 512, L"无法写入 DLL（错误 %lu）。", (unsigned long)GetLastError());
    *msg = buf;
    return false;
  }
  DWORD err = 0;
  if (!InjectDll(pid, injectPath, &err)) {
    if (err == ERROR_ACCESS_DENIED) {
      *msg = L"注入失败：权限不足，请以管理员身份运行。";
    } else {
      swprintf(buf, 512, L"注入失败（错误 %lu）。", (unsigned long)err);
      *msg = buf;
    }
    return false;
  }
  for (int i = 0; i < 60; ++i) {
    if (FindHost()) break;
    Sleep(25);
  }
  if (!FindHost()) {
    *msg = L"注入后宿主未启动，可能被安全软件拦截。";
    return false;
  }
  swprintf(buf, 512, L"已注入 explorer.exe（PID %lu）。", (unsigned long)pid);
  *msg = buf;
  return true;
}

bool ActionRemove(std::wstring* msg) {
  HWND host = FindHost();
  if (!host) {
    *msg = L"覆盖层当前未启用。";
    return true;
  }
  DWORD_PTR res = 0;
  SendMessageTimeoutW(host, KS_MSG_UNLOAD, 0, 0, SMTO_ABORTIFHUNG, 2000, &res);
  for (int i = 0; i < 40; ++i) {
    if (!FindHost()) break;
    Sleep(50);
  }
  if (FindHost()) {
    *msg = L"卸载失败：宿主仍然存在。";
    return false;
  }
  DWORD pid = FindExplorerPid();
  if (pid) {
    // Wait for the host thread's FreeLibraryAndExitThread to finish so an immediate re-inject
    // does not race it and leave the module loaded without a host.
    for (int i = 0; i < 30; ++i) {
      if (!FindKeySwitchModule(pid)) break;
      Sleep(20);
    }
    if (FindKeySwitchModule(pid)) EnsureModuleUnloaded(pid, 40);
  }
  *msg = L"已恢复系统自带的输入法界面。";
  return true;
}

void PrintHelp() {
  Out(L"KeySwitch - 快速输入法切换覆盖层");
  Out(L"");
  Out(L"用法：");
  Out(L"  KeySwitch.exe            打开图形界面（一键注入 / 一键恢复）");
  Out(L"  KeySwitch.exe --inject   直接注入 explorer.exe 并启用覆盖层");
  Out(L"  KeySwitch.exe --preview  立即预览覆盖层约 1.6 秒");
  Out(L"  KeySwitch.exe --status   查看当前是否已启用");
  Out(L"  KeySwitch.exe --remove   从 explorer.exe 卸载覆盖层（恢复系统界面）");
  Out(L"  KeySwitch.exe --help     显示此帮助");
}

// ---------------------------------------------------------------- GUI

using namespace Gdiplus;

const int kDipW = 440;
const int kDipH = 248;
const int kMargin = 24;
const int kBtnH = 52;

HINSTANCE g_hinst = nullptr;
ULONG_PTR g_gdip = 0;
HWND g_win = nullptr;
bool g_guiActive = false;
int g_hover = -1;
int g_press = -1;
bool g_tracking = false;
bool g_light = false;
std::wstring g_note;
bool g_noteErr = false;
float g_scale = 1.0f;

int S(int v) { return (int)(v * g_scale + 0.5f); }

void ComputeButtons(RECT* b1, RECT* b2) {
  int w = kDipW, h = kDipH;
  int m = kMargin;
  int gap = 12;
  int bw = (w - m * 2 - gap) / 2;
  int y = 146;
  *b1 = {m, y, m + bw, y + kBtnH};
  *b2 = {m + bw + gap, y, w - m, y + kBtnH};
}

int HitButton(int x, int y) {
  float dx = x / g_scale;
  float dy = y / g_scale;
  RECT b1, b2;
  ComputeButtons(&b1, &b2);
  if (dx >= b1.left && dx <= b1.right && dy >= b1.top && dy <= b1.bottom) return 0;
  if (dx >= b2.left && dx <= b2.right && dy >= b2.top && dy <= b2.bottom) return 1;
  return -1;
}

void AddRound(GraphicsPath* p, const RectF& r, float rad) {
  float d = rad * 2.0f;
  if (d > r.Width) d = r.Width;
  if (d > r.Height) d = r.Height;
  p->AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
  p->AddArc(r.GetRight() - d, r.Y, d, d, 270.0f, 90.0f);
  p->AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0.0f, 90.0f);
  p->AddArc(r.X, r.GetBottom() - d, d, d, 90.0f, 90.0f);
  p->CloseFigure();
}

void FillRound(Graphics& g, const RectF& r, float rad, const Color& c) {
  GraphicsPath p;
  AddRound(&p, r, rad);
  SolidBrush br(c);
  g.FillPath(&br, &p);
}

void StrokeRound(Graphics& g, const RectF& r, float rad, const Color& c, float width) {
  GraphicsPath p;
  AddRound(&p, r, rad);
  Pen pen(c, width);
  g.DrawPath(&pen, &p);
}

void DrawText(Graphics& g, const wchar_t* text, const wchar_t* family, float px, int style,
              const Color& col, const RectF& rc, int align, int valign) {
  FontFamily ff(family);
  if (ff.GetLastStatus() != Ok) {
    FontFamily fb(L"Segoe UI");
    Font f(&fb, px, style, UnitPixel);
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment((StringAlignment)align);
    sf.SetLineAlignment((StringAlignment)valign);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(text, -1, &f, rc, &sf, &br);
    return;
  }
  Font f(&ff, px, style, UnitPixel);
  SolidBrush br(col);
  StringFormat sf;
  sf.SetAlignment((StringAlignment)align);
  sf.SetLineAlignment((StringAlignment)valign);
  sf.SetTrimming(StringTrimmingEllipsisCharacter);
  sf.SetFormatFlags(StringFormatFlagsNoWrap);
  g.DrawString(text, -1, &f, rc, &sf, &br);
}

void PaintGui(HWND hwnd) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  int cw = rc.right, ch = rc.bottom;
  HDC hdc = GetDC(hwnd);
  HDC mem = CreateCompatibleDC(hdc);
  HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
  HGDIOBJ old = SelectObject(mem, bmp);
  {
    Graphics g(mem);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);

    auto C = [](int r, int gr, int b, int a = 255) { return Color((BYTE)a, (BYTE)r, (BYTE)gr, (BYTE)b); };
    const Color bg = g_light ? C(245, 247, 251) : C(24, 26, 32);
    const Color text = g_light ? C(20, 24, 31) : C(240, 243, 248);
    const Color sub = g_light ? C(96, 106, 121) : C(148, 157, 172);
    const Color accent = g_light ? C(12, 112, 232) : C(56, 140, 255);
    const Color accentHover = g_light ? C(28, 126, 242) : C(82, 156, 255);
    const Color accentDis = g_light ? C(196, 208, 227) : C(46, 55, 72);
    const Color accentDisText = g_light ? C(140, 150, 165) : C(112, 122, 138);
    const Color neutral = g_light ? C(231, 235, 243) : C(40, 44, 53);
    const Color neutralHover = g_light ? C(220, 226, 237) : C(50, 56, 67);
    const Color neutralDis = g_light ? C(238, 241, 247) : C(30, 33, 40);
    const Color neutralText = g_light ? C(32, 38, 48) : C(226, 231, 240);
    const Color neutralDisText = g_light ? C(168, 176, 188) : C(96, 104, 118);
    const Color okCol = g_light ? C(13, 150, 104) : C(64, 221, 152);
    const Color okBg = g_light ? C(222, 243, 234) : C(27, 48, 39);
    const Color offCol = g_light ? C(110, 119, 133) : C(148, 157, 170);
    const Color offBg = g_light ? C(229, 233, 240) : C(37, 40, 47);
    const Color errCol = g_light ? C(205, 52, 52) : C(255, 118, 118);

    g.Clear(bg);

    // Title + subtitle.
    DrawText(g, L"KeySwitch", L"Microsoft YaHei UI", 24.0f, FontStyleBold, text,
             RectF((REAL)S(26), (REAL)S(22), (REAL)S(300), (REAL)S(34)), StringAlignmentNear, StringAlignmentCenter);
    DrawText(g, L"输入法切换覆盖层", L"Microsoft YaHei UI", 12.0f, FontStyleRegular, sub,
             RectF((REAL)S(27), (REAL)S(58), (REAL)S(300), (REAL)S(20)), StringAlignmentNear, StringAlignmentCenter);

    // Status pill (top right).
    {
      const wchar_t* st = g_guiActive ? L"已启用" : L"未启用";
      Color scol = g_guiActive ? okCol : offCol;
      Color sbg = g_guiActive ? okBg : offBg;
      RectF pill((REAL)S(320), (REAL)S(28), (REAL)S(94), (REAL)S(30));
      FillRound(g, pill, (REAL)S(15), sbg);
      SolidBrush dot(scol);
      g.FillEllipse(&dot, (REAL)S(334), (REAL)S(39), (REAL)S(8), (REAL)S(8));
      DrawText(g, st, L"Microsoft YaHei UI", 12.0f, FontStyleRegular, scol,
               RectF((REAL)S(348), (REAL)S(28), (REAL)S(60), (REAL)S(30)), StringAlignmentNear, StringAlignmentCenter);
    }

    // Thin hint strip under the header.
    {
      const wchar_t* tip = g_note.empty() ? L"按住 Win 连点空格切换，松开 Win 自动收起" : g_note.c_str();
      Color tc = g_note.empty() ? sub : (g_noteErr ? errCol : sub);
      RectF strip((REAL)S(26), (REAL)S(98), (REAL)S(kDipW - 52), (REAL)S(34));
      FillRound(g, strip, (REAL)S(10), g_light ? C(235, 239, 246) : C(31, 34, 41));
      DrawText(g, tip, L"Microsoft YaHei UI", 11.5f, FontStyleRegular, tc,
               RectF((REAL)S(40), (REAL)S(98), (REAL)S(kDipW - 80), (REAL)S(34)), StringAlignmentNear, StringAlignmentCenter);
    }

    // Buttons.
    RECT rb1, rb2;
    ComputeButtons(&rb1, &rb2);
    struct Btn { RECT r; const wchar_t* label; bool enabled; bool primary; };
    Btn btns[2] = {
        {rb1, g_guiActive ? L"已注入" : L"注入覆盖层", !g_guiActive, true},
        {rb2, g_guiActive ? L"恢复系统界面" : L"恢复系统界面", g_guiActive, false},
    };
    for (int i = 0; i < 2; ++i) {
      RectF r((REAL)S(btns[i].r.left), (REAL)S(btns[i].r.top), (REAL)S(btns[i].r.right - btns[i].r.left),
              (REAL)S(btns[i].r.bottom - btns[i].r.top));
      bool hot = btns[i].enabled && (g_hover == i || g_press == i);
      Color fill, fg;
      if (btns[i].primary) {
        fill = !btns[i].enabled ? accentDis : (hot ? accentHover : accent);
        fg = !btns[i].enabled ? accentDisText : C(255, 255, 255);
      } else {
        fill = !btns[i].enabled ? neutralDis : (hot ? neutralHover : neutral);
        fg = !btns[i].enabled ? neutralDisText : neutralText;
      }
      if (g_press == i && btns[i].enabled) fill = Color(255, fill.GetR(), (BYTE)(fill.GetG() > 18 ? fill.GetG() - 18 : 0),
                                                       (BYTE)(fill.GetB() > 18 ? fill.GetB() - 18 : 0));
      FillRound(g, r, (REAL)S(14), fill);
      if (!btns[i].primary && btns[i].enabled) {
        StrokeRound(g, r, (REAL)S(14), g_light ? C(203, 211, 224) : C(62, 68, 82), 1.0f);
      }
      DrawText(g, btns[i].label, L"Microsoft YaHei UI", 14.5f, FontStyleBold, fg,
               RectF(r.X, r.Y - (REAL)S(1), r.Width, r.Height), StringAlignmentCenter, StringAlignmentCenter);
    }

    // Footer.
    DrawText(g, L"点击按钮即可启用或恢复，无需重启资源管理器。", L"Microsoft YaHei UI", 10.5f, FontStyleRegular, sub,
             RectF((REAL)S(26), (REAL)S(kDipH - 38), (REAL)S(kDipW - 52), (REAL)S(18)), StringAlignmentNear,
             StringAlignmentCenter);
  }
  BitBlt(hdc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
  SelectObject(mem, old);
  DeleteObject(bmp);
  DeleteDC(mem);
  ReleaseDC(hwnd, hdc);
}

bool ReadLightTheme() {
  DWORD val = 1, sz = sizeof(val);
  HKEY k = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                    KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
    if (RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, nullptr, (BYTE*)&val, &sz) != ERROR_SUCCESS) val = 1;
    RegCloseKey(k);
  }
  return val != 0;
}

void DoAction(int id) {
  if (id == 0 && !g_guiActive) {
    std::wstring m;
    bool ok = ActionInject(&m);
    g_note = m;
    g_noteErr = !ok;
  } else if (id == 1 && g_guiActive) {
    std::wstring m;
    bool ok = ActionRemove(&m);
    g_note = m;
    g_noteErr = !ok;
  } else {
    return;
  }
  g_guiActive = HostActive();
  RECT rc;
  GetClientRect(g_win, &rc);
  InvalidateRect(g_win, nullptr, FALSE);
}

LRESULT CALLBACK GuiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(hwnd, &ps);
      PaintGui(hwnd);
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (!g_tracking) {
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        g_tracking = true;
      }
      int h = HitButton((short)LOWORD(lp), (short)HIWORD(lp));
      if (h != g_hover) {
        g_hover = h;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_MOUSELEAVE:
      g_tracking = false;
      if (g_hover != -1) {
        g_hover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_LBUTTONDOWN: {
      int h = HitButton((short)LOWORD(lp), (short)HIWORD(lp));
      bool enabled = (h == 0 && !g_guiActive) || (h == 1 && g_guiActive);
      if (enabled) {
        g_press = h;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_LBUTTONUP: {
      int p = g_press;
      g_press = -1;
      if (p >= 0) {
        ReleaseCapture();
        int h = HitButton((short)LOWORD(lp), (short)HIWORD(lp));
        if (h == p) DoAction(p);
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        int h = HitButton(pt.x, pt.y);
        bool enabled = (h == 0 && !g_guiActive) || (h == 1 && g_guiActive);
        SetCursor(LoadCursorW(nullptr, enabled ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_TIMER: {
      bool a = HostActive();
      if (a != g_guiActive) {
        g_guiActive = a;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunGui() {
  SetProcessDPIAware();
  g_light = ReadLightTheme();
  GdiplusStartupInput si;
  GdiplusStartup(&g_gdip, &si, nullptr);

  WNDCLASSEXW wc;
  ZeroMemory(&wc, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = GuiProc;
  wc.hInstance = g_hinst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = L"KeySwitchGui";
  RegisterClassExW(&wc);

  HDC screen = GetDC(nullptr);
  int dpi = GetDeviceCaps(screen, LOGPIXELSX);
  ReleaseDC(nullptr, screen);
  g_scale = dpi / 96.0f;

  DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
  RECT wr = {0, 0, S(kDipW), S(kDipH)};
  AdjustWindowRectEx(&wr, style, FALSE, 0);
  int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
  int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
  int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
  g_win = CreateWindowExW(0, L"KeySwitchGui", L"KeySwitch", style, sx, sy, ww, wh, nullptr, nullptr, g_hinst, nullptr);
  if (!g_win) return 1;

  g_guiActive = HostActive();
  SetTimer(g_win, 1, 500, nullptr);
  ShowWindow(g_win, SW_SHOW);
  UpdateWindow(g_win);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  GdiplusShutdown(g_gdip);
  return 0;
}

}  // namespace

int main() {
  g_hinst = GetModuleHandleW(nullptr);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring cmd;
  if (argc > 1 && argv && argv[1]) cmd = argv[1];
  if (argv) LocalFree(argv);

  if (cmd.empty()) return RunGui();

  if (cmd == L"--help" || cmd == L"-h" || cmd == L"/?" || cmd == L"help") {
    PrintHelp();
    return 0;
  }

  HWND host = FindHost();

  if (cmd == L"--status" || cmd == L"status") {
    if (!host) {
      Out(L"状态：未启用");
      return 1;
    }
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(host, KS_MSG_STATUS, 0, 0, SMTO_ABORTIFHUNG, 2000, &res) && res != 0) {
      Out(L"状态：已启用（版本 %u.%u.%u）", (unsigned)((res >> 16) & 0xFF), (unsigned)((res >> 8) & 0xFF), (unsigned)(res & 0xFF));
      return 0;
    }
    Out(L"状态：未启用（宿主窗口无响应）");
    return 1;
  }

  if (cmd == L"--remove" || cmd == L"unload" || cmd == L"remove") {
    std::wstring m;
    bool ok = ActionRemove(&m);
    if (ok && m == L"覆盖层当前未启用。") Out(L"KeySwitch 当前未启用。");
    else Out(L"%ls", m.c_str());
    return ok ? 0 : 1;
  }

  if (cmd == L"--preview" || cmd == L"preview") {
    if (!host) {
      Out(L"尚未启用。请先运行 KeySwitch.exe 注入。");
      return 1;
    }
    DWORD_PTR res = 0;
    SendMessageTimeoutW(host, KS_MSG_PREVIEW, 0, 0, SMTO_ABORTIFHUNG, 2000, &res);
    Out(L"已触发预览（约 1.6 秒）。");
    return 0;
  }

  if (cmd != L"inject" && cmd != L"--inject") {
    Out(L"未知参数：%ls", cmd.c_str());
    PrintHelp();
    return 2;
  }

  if (host) {
    Out(L"KeySwitch 已在运行（无需重复注入）。可用 --preview 预览，--remove 卸载。");
    return 0;
  }

  std::wstring m;
  bool ok = ActionInject(&m);
  Out(L"%ls", m.c_str());
  if (ok) Out(L"现在按 Win+Space 或点击任务栏输入法指示器即可看到新界面。");
  return ok ? 0 : 1;
}