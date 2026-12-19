# KeySwitch

KeySwitch replaces the stock Windows input-method switcher (`Shell_InputSwitchTopLevelWindow`, the "Select an input method" flyout shown by `Win+Space` or by clicking the taskbar input indicator) with a compact capsule overlay drawn with Direct2D.

![KeySwitch overlay](docs/preview.png)

The program is a single executable. Running it injects `KeySwitch.dll` into the taskbar's `explorer.exe`; no service, driver or installer is involved. While KeySwitch is active the system flyout is hidden and replaced by the overlay; as soon as the DLL is unloaded the stock flyout is back.

## Features

- **Fast open.** Every text layout is built once at load time and cached, Direct2D/DirectWrite and the layered-window path are warmed up during injection, and frames reuse the cached layouts. The open animation lasts 90 ms.
- **Hold Win, tap Space to cycle.** Keep `Win` held and tap `Space`: each tap moves the highlight to the next input method immediately (before the shell confirms), and the real switch is driven asynchronously in about 0.1 s without blocking rendering. Taps can be repeated as fast as you like (they queue). Releasing `Win` closes the overlay immediately.
- **One-click GUI.** Run `KeySwitch.exe` without arguments for a small window with **注入覆盖层** (inject) and **恢复系统界面** (restore) buttons and a live status indicator. The same actions remain available as CLI flags.
- **Live state.** The list is enumerated from TSF `ITfInputProcessorProfileMgr::EnumProfiles` and the active entry is read from `IInputSwitchControl::GetCurrentProfile`, so the overlay always matches the real system state.
- **Native look.** One tile per input method (language badge, name, localized language name), accent-coloured badge and a small accent bar on the active tile, sliding highlight, follows the system light/dark theme and the DWM accent colour, per-monitor DPI aware. No WinUI/XAML controls.
- **Click to switch.** Clicking a tile switches to that input method directly, and verifies the result.
- **Single file, no runtime.** `KeySwitch.exe` embeds the DLL and imports only system libraries.
- **Clean unload.** `KeySwitch.exe --remove` releases the DLL from `explorer.exe` immediately, no Explorer restart needed.
- **Stable inside Explorer.** `IInputSwitchControl::SetCallback` is deliberately not used: inside `explorer.exe` it faults in `InputSwitch.dll` (a null member pointer for non-shell client types), so state is polled instead.

## Requirements

- Windows 10 or Windows 11, x64. Developed and tested on Windows 11 (Chinese UI) at 125% scaling.
- At least one TSF input method or keyboard layout enabled.
- The injector and `explorer.exe` must run at the same integrity level. Normally just run `KeySwitch.exe` as the logged-in user; if injection fails with error 5, run it as administrator.

## Usage

```text
KeySwitch.exe             Open the GUI: one-click inject / restore with live status
KeySwitch.exe --inject    Inject into explorer.exe from the command line
KeySwitch.exe --status    Show whether the overlay is active and its version
KeySwitch.exe --preview   Show the overlay for about 1.6 seconds
KeySwitch.exe --remove    Unload the DLL and restore the stock Windows flyout
KeySwitch.exe --help      Show help
```

Injection finds the `explorer.exe` that owns the taskbar, writes `KeySwitch.dll` to `%LOCALAPPDATA%\KeySwitch\`, loads it there with `CreateRemoteThread` + `LoadLibraryW`, and waits until the overlay host answers. The GUI runs exactly the same actions on button click.

### Controls

| Action | Result |
| --- | --- |
| Hold `Win`, tap `Space` | Open the overlay and switch to the next input method. Keep `Win` held and tap `Space` again (release and press) to cycle further; the highlight slides to the next tile immediately on each tap and the real switch is confirmed about 0.1 s later. Forward cycling only (wrapping around). |
| Release `Win` | Close the overlay immediately (a switch still in flight finishes quietly). |
| Click a tile | Close the overlay and switch to that input method. |
| Right-click the overlay | Close it without switching. |
| Mouse hover | Subtle hover highlight; keeps the overlay open while you move to a tile. |
| Press any other key | Close the overlay; the key still reaches the active window. |
| Wait ~5 s without touching `Space` (overlay opened via tray/click) | The overlay fades out by itself. |

Notes:

- The overlay is shown on the monitor that contains the mouse cursor, bottom-centre above the taskbar work area.
- There is no autostart entry; put a shortcut in `shell:startup` if you want it at logon.
- If `explorer.exe` restarts (crash, update, "Restart Explorer"), KeySwitch is unloaded with it; run `KeySwitch.exe` again.
- The runtime copy of the DLL is written to `%LOCALAPPDATA%\KeySwitch\KeySwitch.dll`, and a diagnostic log is written to `%LOCALAPPDATA%\KeySwitch\KeySwitch.log` (cleared on each injection; records init, show/hide, clicks, synthetic switch steps, per-frame timings for the first frames and failures). Check the log first if something does not behave as expected.

## Build

Requires [Zig](https://ziglang.org/) (`zig c++` is used for both the DLL and the EXE; no Visual Studio or Windows SDK needed).

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
# or with an explicit compiler path:
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Zig C:\path\to\zig.exe
```

`build.ps1` performs three steps:

1. Compiles `src/overlay.cpp` and `src/render.cpp` into `build/KeySwitch.dll` (`x86_64-windows-gnu`).
2. Embeds the DLL bytes into the generated `src/dll_blob.inc`.
3. Compiles `src/injector.cpp` with the embedded blob into the single-file `build/KeySwitch.exe`.

The DLL links only against system libraries: `msctf`, `d2d1`, `dwrite`, `windowscodecs`, `ole32`, `oleaut32`, `user32`, `gdi32`, `advapi32`, `shell32`, `shlwapi`, `dwmapi`, `shcore`, `winmm`, `uuid`.

## Project layout

| Path | Purpose |
| --- | --- |
| `build\KeySwitch.exe` | The deliverable: standalone injector/controller with the DLL embedded. |
| `build\KeySwitch.dll` | The same DLL as a loose file (optional; this is also what the EXE writes to `%LOCALAPPDATA%\KeySwitch\KeySwitch.dll`). |
| `build.ps1` | Build script (Zig, single-file output). |
| `src\protocol.h` | Shared constants: window class names, window messages, CLSIDs, version. |
| `src\render.h`, `src\render.cpp` | Direct2D + DirectWrite + WIC capsule renderer: layout cache, animation frames, `UpdateLayeredWindow`. |
| `src\overlay.cpp` | The DLL hosted in `explorer.exe`: host thread, WinEvent hook for the stock flyout, TSF profile enumeration, `IInputSwitchControl` polling, keyboard hook, async chord/cycling state machine, click hit-testing. |
| `src\injector.cpp` | `KeySwitch.exe`: the GDI+ GUI (inject / restore buttons, status pill), the DLL blob writer, the remote-thread injector, and CLI handling. |
| `src\dll_blob.inc` | Auto-generated embedded DLL image (do not edit by hand). |
| `docs\preview.png` | Screenshot of the overlay. |

## How it works

```
KeySwitch.exe
  ├─ writes %LOCALAPPDATA%\KeySwitch\KeySwitch.dll
  └─ CreateRemoteThread(explorer pid, LoadLibraryW, path)   → KeySwitch.dll!DllMain
                                                                 │ CreateThread
                                                                 ▼
                                                       HostThread (inside explorer.exe)
                                                         ├─ message-only host window "KeySwitchHost"
                                                         ├─ layered overlay window "KeySwitchOverlay"
                                                         ├─ WH_KEYBOARD_LL hook  ──► Win+Space / Win release / bare Space
                                                         ├─ TSF EnumProfiles     ──► tile list (badges/titles)
                                                         ├─ IInputSwitchControl.GetCurrentProfile  (polled)
                                                         └─ SetWinEventHook(EVENT_OBJECT_SHOW/HIDE) on the stock flyout
```

- **Tap cycling under a held Win.** The `WH_KEYBOARD_LL` hook tracks `Win` and `Space`. While `Win` is held, every distinct `Space` press is swallowed (together with its release) so the shell does not also act on it. The tick immediately moves the highlight one tile forward (optimistic preview) and starts an asynchronous switch: `Win` down, `Space`, `Win` up are sent as separate steps advanced from the message loop (45 ms and 40 ms apart), so frames keep rendering at full rate during the chord. Once the polled profile matches the target (verified from 30 ms after `Win` up, up to 3 retries), the step counts as done; on failure the highlight snaps back to the real input method. Further taps during the chord are queued and processed one after another. Releasing `Win` closes the overlay immediately; if a chord is still in flight the window stays hidden-but-alive for a few milliseconds until the chord completes. Any other key dismisses the overlay and is passed through.
- **Hiding the stock flyout.** The stock window is class `Shell_InputSwitchTopLevelWindow` (owned by `explorer.exe`, implemented in `InputSwitch.dll`). While idle, the overlay thread polls for it; once found it is tracked by handle and a `SetWinEventHook` (`EVENT_OBJECT_SHOW`..`EVENT_OBJECT_HIDE`) hides it the moment it is shown. A short grace period after a hotkey-initiated hide prevents the lazily created flyout from re-triggering the overlay.
- **External trigger.** If the stock flyout shows up while the overlay is idle (for example via the taskbar input indicator or tray icon), it is hidden and the overlay opens in its place; click a tile to switch, right-click or press any key to dismiss.
- **Input method list.** `ITfInputProcessorProfiles::QueryInterface(ITfInputProcessorProfileMgr)` → `EnumProfiles(0)`, keeping enabled entries of `GUID_TFCAT_TIP_KEYBOARD` with `langid != 0`. Deduplication uses `(clsid, guidProfile)` for TIPs and `hkl` for keyboard layouts. Titles come from `GetLanguageProfileDescription` (TIPs) or the layout's `Layout Text` registry value (keyboard layouts, e.g. `US`); subtitles from `LOCALE_SLOCALIZEDLANGUAGENAME`; badges from the language id (`简`/`繁`/`EN`/...).
- **Active input method.** `CLSID_InputSwitchControl` (`InputSwitch.dll`): `Init(100)`, then `GetCurrentProfile` is polled (~30 ms while the overlay is active, 150 ms otherwise). `SetCallback` is **not** used (see Features).
- **Switch verification.** `ActivateProfile` / `ActivateInputProfile` return success but do not actually switch on current builds, so both click-to-switch and Space cycling synthesise paced `Win+Space` chords with `SendInput` until the polled current profile equals the target. The chord needs delays between `Win` down, `Space`, and `Win` up; an all-at-once batch is ignored by the shell. Click-to-switch runs this synchronously and blocks for the duration; Space cycling uses the non-blocking phases described above so the overlay stays smooth. After a switch the stock flyout is hidden silently for a short period.
- **Rendering.** Direct2D on a WIC bitmap → premultiplied 32bpp DIB → `UpdateLayeredWindow`. Per-tile DirectWrite text layouts are created once in `ComputeLayout` and reused every frame. Entrance is a 90 ms scale/fade/translate, closing is an 80 ms fade, the selection card slides for 95 ms. The window is `WS_POPUP` + `WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`, so it never takes focus, never appears in Alt+Tab, and clicks outside the capsule pixels pass through. Position and scale come from the monitor under the cursor (`GetDpiForMonitor`); fonts are Segoe UI Variable Display / Microsoft YaHei UI.

## Notes and limitations

- **Not code-signed.** SmartScreen may warn on first run.
- **Same-user session only.** The injector opens the desktop `explorer.exe`; run it at the same integrity level (if injection fails with error 5, run it as administrator).
- **`Win+Space` must be the standard shell hotkey.** If you remap it or use a third-party switcher, the overlay will not know about it, and Space cycling (which relies on simulated `Win+Space`) will not work either.
- **Forward-only cycling.** Both click-to-switch and Space cycling move forward through the list (wrapping around); they cannot jump backwards in one go.
- **The stock flyout is hidden by `ShowWindow(SW_HIDE)`** when it appears; on very slow systems it may flash for one frame before being hidden.
- **The keyboard hook is global while loaded.** It only swallows `Space` when the overlay is open or when `Win` is held after a cycle started; everything else is passed through.
- **x64 only.** Works with per-monitor DPI (tested at 100%/125% scaling); theme and accent colour are read from the registry / DWM each time the overlay opens.

## Uninstall

```powershell
.\build\KeySwitch.exe --remove
```

Then delete `KeySwitch.exe`, `KeySwitch.dll`, and optionally `%LOCALAPPDATA%\KeySwitch\`. Nothing is written to the registry or to Program Files.