# LaVista Platform Contract

LaVista's public API sits on top of a set of `platform_*` operations, implemented once per
platform under `src/cpp/platform/{win64,macos,linux,fallback}/` and declared, each with its own
comment, in `src/modules/lavista.internal.cppm`. This file is the contract those
implementations keep: what each family of operations does, how it reports failure, where the
platforms differ, and which `Capability` says whether it works.

---

## 1. The capability API

Apps should branch on *capability*, not on *platform*. `lavista::supports(Capability)` says
what the running platform and session actually do, so app code writes
`if (lavista::supports(lavista::Capability::FileDragOut))` instead of `#if _WIN32`. The enum
and `Window` are declared in `lavista.definitions.cppm`, and the other functions in `lavista.cppm`; each platform
answers in its own `platform_supports`, and the `fallback` build answers `false` to everything.

**The values describe what works today.** A capability whose operation is a no-op or fails
returns `false`.

| Capability | Windows | macOS | Linux | Why |
|------------|:-------:|:-----:|:-----:|-----|
| `FileDragOut`         | ✅ | ✅ | ✅ | Windows: staged `CF_HDROP` and an OLE drag source · macOS: file URLs on the drag pasteboard (folders and multiple files) · Linux: each file is copied into `<base>/lavista-dragout-<nonce>/<i>/<basename>` and the page puts those copies on `text/uri-list`, so a MOVE only moves the copy |
| `BinaryPostTransport` | ✅ | ❌ | ✅ | Windows: WebView2 shared buffer · Linux: the `lavista-bin` URI scheme · macOS: needs a scheme handler on the `WKWebViewConfiguration`, which can't change once the view exists, so the call fails |
| `PerWindowFrameTheme` | ✅ | ✅ | ❌ | Windows: `DWMWA_USE_IMMERSIVE_DARK_MODE` and `DWMWA_BORDER_COLOR` · macOS: `NSWindow.appearance` · Linux: GTK has only an app-wide dark preference |
| `OsColorSchemeEvents` | ✅ | ✅ | ✅ | `ColorSchemeChanged` is raised, and `query_color_scheme()` answers, from the same OS source (Windows: theme registry and `WM_SETTINGCHANGE`; macOS: `NSApp.effectiveAppearance` and the accessibility display options; Linux: the `org.freedesktop.appearance` settings portal, with a GtkSettings fallback). On Linux with no portal or session bus the event is never raised |
| `OsResumeEvents`      | ✅ | ✅ | ✅ | Windows: `WM_POWERBROADCAST` · macOS: `NSWorkspaceDidWakeNotification` · Linux: logind `PrepareForSleep(false)`, never raised when the system bus can't be reached |
| `WindowRaise`         | ✅ | ✅ | ⚙️ | `Window::move_to_top` raises the window. On Linux it is `true` on X11 and `false` on Wayland, where the compositor may refuse an unrequested raise |
| `EmbeddedBundle`      | ✅ | ❌ | ✅ | Windows: an RCDATA `LAVISTA_BUNDLE` resource · Linux: an image embedded in the ELF file · macOS: the page is served from files inside the `.app` |
| `InputFocusQuery`     | ✅ | ✅ | ✅ | Windows: the foreground `HWND` · macOS: `NSWindow.isKeyWindow` · Linux: the X11 focus chain, or `gtk_window_is_active` on Wayland |

⚙️ = decided at run time from the display backend (`gdk_display_get_default()` and
`GDK_IS_X11_DISPLAY`). Every other value is fixed for the build target.

---

## 2. Operation families

Each family lists its **semantics**, its **error mode** (`Result<>` failure, a `bool`, or a
`void` call with no way to fail), **platform differences**, and its **capability**:
a `Capability` value, `universal` when every platform implements it, or *by design* for a
documented no-op.

### 2.1 Displays and identity — `universal`

`platform_get_displays`, `platform_cursor_screen_point`, `platform_native_window_id`,
`platform_webview_runtime_version`, `platform_query_color_scheme`.

* **Semantics.** Queries only. `cursor_screen_point` gives the pointer position in desktop
  coordinates and the display under it, which a web page can't find out for itself.
  `query_color_scheme` returns `ColorScheme{dark, high_contrast}` from the same source that
  raises `ColorSchemeChanged` (§2.7), so the query and the event agree.
* **Error mode.** `list_displays` and `cursor_screen_point` return `Result<>`.
  `native_window_id` returns `0` where there is no stable id (Wayland, headless).
  `webview_version` returns `""` when it can't be read. `query_color_scheme` never
  fails; with no readable source it answers "light, no high contrast".
* **Differences.** macOS `native_window_id` (`windowNumber`) is `0` until the window is first
  shown. `cursor_screen_point` fails on Wayland, which has no global pointer query, so callers
  need a fallback.

### 2.2 Window lifecycle — `universal`

`platform_create_window`, `platform_show_window` / `_hide_window`, `platform_close_window`,
`platform_destroy_native`, `platform_pump_events` / `_wait_events`,
`platform_focus_window_content`, `platform_window_has_input_focus`.

* **Semantics.** Create, show, hide, close and destroy windows, and run the event loop.
  `close_window` goes through the same close handshake on every platform, so
  `Window::bind_before_close` can ask before the window closes, with a time limit.
* **Error mode.** `Result<>` for create, show, hide and focus. Close, destroy and the pump
  are `void` or `bool`. `Window::has_input_focus` is a `bool` and never answers `true`
  without knowing.
* **Differences.** macOS and Linux ignore `start_maximized` inside `Window::create`; the
  shared code maximizes the window when it is first shown.
* **Capability.** `Window::has_input_focus` ↔ `InputFocusQuery`.

### 2.3 Window state and geometry — `universal`, one run-time gate

`Window::placement`, `Window::set_position` / `_size`, `start_window_drag`,
`minimize` / `maximize` / `unmaximize` / `toggle_maximize` / `is_maximized`,
`Window::move_to_top`, `window_is_fullscreen` / `set_fullscreen`,
`sync_window_frame_from_native`.

* **Semantics.** `Window::placement` reads the restore bounds and maximized state together
  (like Win32 `GetWindowPlacement`), so the result can be saved and passed back through
  `WindowOptions`.
* **Error mode.** `Result<>` where the OS call can fail (position, size, fullscreen,
  placement). State toggles are `void`; `is_maximized` and `is_fullscreen` are `bool`. On
  macOS `set_fullscreen` reports a failed Space transition.
* **Differences.** On Linux, maximize and unmaximize wait up to one second for the window
  state to change. `Window::move_to_top` on Linux is `gtk_window_present()`, which a Wayland
  compositor may ignore; the call is `void`, so check `supports(WindowRaise)`.
* **Capability.** `Window::move_to_top` ↔ `WindowRaise`.

### 2.4 Frame and title bar — mixed

`apply_window_frame_theme`, `apply_frame_theme_to_native_handle`, creating and destroying the
title-bar webview, `layout_webviews`, `set_popup_titlebar_defaults` /
`sync_popup_titlebar_theme`, `install_new_window_handler`.

* **Semantics.** Colour the native frame to match the page, build and lay out the HTML title
  bar, and turn `window.open` / `target=_blank` into real native windows.
* **Error mode.** The theme calls are `void`. Creating and destroying the title-bar webview
  return `Result<>`.
* **Differences.** `apply_window_frame_theme` does nothing on Linux, by design (GTK has no
  per-window frame colour). `apply_frame_theme_to_native_handle` exists only for DWM, so it
  does nothing on macOS and Linux. `install_new_window_handler` sends `http(s)` and `mailto`
  to the system browser and other URIs to the page as a `lavista-open-uri` event.
* **Capability.** `apply_window_frame_theme` ↔ `PerWindowFrameTheme`.

### 2.5 Handles of windows — `universal`

* **Semantics.** A `Window` is a number that `Window::create` gives out once. It can be copied and
  kept, also in callbacks. The state behind it is found by that number (`window_ptr`), on the main
  thread only.
* **Error mode.** After `Window::destroy`, and for an empty `Window`, functions that return a
  `Result<>` fail with `Window is null`, and the others do nothing.
* **Callbacks of the system.** They get the number as their argument (`window_to_argument`), never
  the address of the state. One that comes after the window is gone finds nothing.

### 2.6 Webview teardown and renderer crashes — mixed

`prepare_content_webview_destroy`, `detach_renderer_for_forced_teardown`,
`restore_content_webview_after_failed_destroy`, and the renderer-crash listener.

* **Semantics.** Tear the content webview down in order, force teardown when the renderer is
  stuck, and tell the app when the page's content process dies.
* **Error mode.** `void`. A renderer crash reaches the app through the listener it registered.
* **Differences.** `detach_renderer_for_forced_teardown` does nothing on macOS and Linux:
  WebKit's script calls are synchronous, so teardown can't get stuck the way it can with
  WebView2. `restore_content_webview_after_failed_destroy` does nothing on Windows, by design.
  macOS reports `webViewWebContentProcessDidTerminate:` as `Crashed`.
* **Capability.** None; the no-ops are documented in the source.

### 2.7 Window and OS events — mixed

`StateChanged`, `DisplayChanged`, `Resumed`, `ColorSchemeChanged`, through
`notify_window_state_event` / `set_window_event_listener`.

* **Semantics.** Native changes, coalesced and passed to the app's listener without a
  payload; the listener queries what it needs.
* **Error mode.** Push only; nothing to fail.
* **Differences.** All four are raised on every platform. `ColorSchemeChanged` and
  `query_color_scheme()` read the same source (see the `OsColorSchemeEvents` row above), so
  the value read after an event always matches it. On Linux without a portal or session bus
  `ColorSchemeChanged` is never raised, as `Resumed` is never raised without the system bus.
  WebKitGTK does not pass the portal's setting on to CSS `prefers-color-scheme`, so on Linux a
  page that wants to follow the OS should listen for this event.
* **Capability.** `ColorSchemeChanged` ↔ `OsColorSchemeEvents`; `Resumed` ↔ `OsResumeEvents`.

### 2.8 Drag and drop — where the platforms differ most

Dropping files **in**, `platform_stage_file_drag`, `platform_begin_file_drag`,
`platform_drag_stage_dir`.

* **Semantics.** A file dropped from the OS is captured, its real paths are resolved on the
  host side, and one `lavista-external-drop` event goes to the page. The three platform
  captures (a WebView2 web message, `NSDraggingDestination`, `GtkDropTarget`) share one
  resolve-and-dispatch path. For dragging **out**, `stage_file_drag` puts files on disk into
  the next native drag, and `begin_file_drag` starts an OS drag source.
* **Error mode.** The drop resolver returns `""` to reject a drop, and nothing is sent.
  Drag-out calls return `Result<>` and fail where a platform has no way to do it; the failure
  tells the page to leave its own drag alone.
* **Differences.**
  * Dropping in works on all three.
  * `stage_file_drag` works on all three, in two ways. Windows (`DownloadURL` and a served
    `__lavista_drag__` route) and macOS (file URLs on the pasteboard) add the files to the drag
    the webview has already started, and return their input unchanged.
  * On Linux the page's drag reaches the desktop only through `text/uri-list`, and a drop on
    the same filesystem picks MOVE, which would move the user's file. So `stage_file_drag`
    copies each path into `<base>/lavista-dragout-<nonce>/<i>/<basename>`, building it in an
    `<i>.tmp` folder and renaming it so the copy only appears once complete, and returns the
    copies' paths. The page names the same `file:` URIs at `dragstart` (it supplies the nonce,
    because WebKitGTK has no synchronous call to the host) and allows MOVE, which then moves
    only the copy. Copies are used rather than hard links because a later in-place save would
    change a hard-linked file, and folders can't be hard-linked. Folders older than an hour are
    removed at startup and before each new drag, never at `dragend`, because the receiving app
    may read the files later.
  * The copy runs while the drag is in progress (GTK 4 drags don't block the main loop) and
    receivers read the files when the drop happens, so for ordinary file sizes the copy is
    finished in time. If a very large file is dropped before its copy completes, nothing lands
    for that file and the original is untouched.
  * `drag_stage_dir` returns the Linux base folder (`$XDG_RUNTIME_DIR` or `/tmp`) and clears
    old copies; the page asks for it once at startup. It fails on Windows, macOS and fallback.
  * `begin_file_drag` works on Windows (OLE `DoDragDrop`; WebView2 gives the page no
    `CF_HDROP`). It fails on macOS, where the staged pasteboard already covers folders and
    multiple files, and on Linux, which uses `stage_file_drag` instead.
* **Capability.** Dragging out ↔ `FileDragOut`.

### 2.9 Clipboard and binary data — mixed

`write_clipboard_text` / `read_clipboard_text`, `post_binary_data`.

* **Semantics.** Read and write clipboard text; send raw bytes to the page.
* **Error mode.** `Result<>`. When the clipboard fails the page can use the browser
  clipboard API instead. `post_binary_data` fails where it isn't available.
* **Differences.** The clipboard works on all three; on Linux each read runs its own
  short nested GLib loop. `post_binary_data` fails on macOS (see `BinaryPostTransport`).
* **Capability.** `post_binary_data` ↔ `BinaryPostTransport`.

### 2.10 Page bundle — mixed

`load_spa_bundle_into_webview`, `platform_load_embedded_bundle`.

* **Semantics.** Load the page into the content webview, optionally from a bundle embedded in
  the executable.
* **Error mode.** `Result<>`. `load_embedded_bundle` fails when no bundle was embedded; use
  `spa_bundle_path` then.
* **Differences.** Embedded bundles work on Windows (RCDATA) and Linux (ELF). macOS apps ship
  the page as files inside the `.app`.
* **Capability.** `load_embedded_bundle` ↔ `EmbeddedBundle`.

### 2.11 Shell integration — `universal`

`platform_reveal_path_in_file_manager`, `platform_open_external_target`,
`platform_move_to_trash`.

* **Semantics.** Show a path in the file manager with the item selected, open a URL or file
  with its default handler, and move a path to the trash.
* **Process.** These run in the process that owns the window, so the file manager or handler
  window can come to the front.
* **Error mode.** `Result<void>`. Reveal and open return once the request is handed to the
  OS; they fail only if it couldn't be launched at all. `move_to_trash` waits for the result
  and fails when the trash operation is refused.
* **Per platform.** Windows: `explorer /select`, `ShellExecuteW`,
  `SHFileOperationW(FO_DELETE | FOF_ALLOWUNDO)`. macOS: `open -R`, `open`,
  `-[NSFileManager trashItemAtURL:]`. Linux: `org.freedesktop.FileManager1.ShowItems`
  (through `dbus-send`), `xdg-open`, `gio trash`.
* **Capability.** `universal`, with no `supports()` gate; callers handle the `Result`.
  The fallback build fails all three (§4).

---

## 3. Environment guarantees

These must be the same on every platform; a difference here is a bug.

### 3.1 The page keeps its origin across launches

The page is served from a fixed origin, so its storage survives a relaunch:

* **Windows:** the WebView2 virtual host `https://lavista.bundle.invalid/`.
* **Linux:** the secure, CORS-enabled custom scheme `lavista-app://bundle`.
* **macOS:** `http://127.0.0.1:<port>` from a local server. The port is saved in
  `~/Library/Application Support/<program name>/lavista-spa-port` and reused on the next
  launch, so the origin stays the same. The server only answers requests with this host
  name, so a website cannot read the page by pointing its own name at this computer.

### 3.2 Storage lasts

`localStorage` and `sessionStorage` written by the page survive a relaunch on every
platform, because the origin (§3.1) does not change.

### 3.3 One navigation policy

Every platform makes navigation decisions in one function, `nav_policy::decide` in
`src/cpp/navigation_policy.cpp` (declared in `src/hpp/navigation_policy.hpp`). It maps a URL
and a kind — `TopLevel` (navigating the window itself) or `NewWindow` (`window.open`,
`target=_blank`) — to one `Verdict`:

| Verdict | Meaning |
|---------|---------|
| `AllowInPlace`    | let the navigation happen in the current view |
| `OpenNativePopup` | open a native popup window (blank / `about:blank`) |
| `OpenOsBrowser`   | cancel it and open `http(s)` / `mailto` in the system browser |
| `DispatchOpenUri` | send the URI to the page as a `lavista-open-uri` event |
| `Deny`            | refuse (a dropped `file://`, an unknown scheme) |

* **TopLevel:** the page's own origin, `about:`, and the title bar's own temporary
  `file://` page (`lavista-html-*.html`) → `AllowInPlace`. `http(s)` and `mailto`, including
  loopback addresses → `OpenOsBrowser`. A dropped `file://` or any other scheme → `Deny`.
* **NewWindow:** empty or `about:blank` → `OpenNativePopup`; `http(s)` and `mailto` →
  `OpenOsBrowser`; anything else → `DispatchOpenUri`.

The page's origin is the one per-platform input (`platform_spa_origin_prefix()`, see §3.1).
It is matched up to a boundary character, so `http://127.0.0.1:5000` does not match
`:50001` or `:5000.evil.com`.

Each platform's hooks only feed this decision:

* **Windows:** `NewWindowRequestedHandler` (NewWindow) and `NavigationStartingHandler`
  (TopLevel). `NavigationStarting` fires for the main frame only, so iframes are not affected.
* **Linux:** the WebKitGTK `decide-policy` handler (TopLevel) and the `create` handler
  (NewWindow). `decide-policy` also fires for subframes and governs them too.
* **macOS:** `decidePolicyForNavigationAction` on the navigation delegate (TopLevel) and
  `createWebViewWithConfiguration` on the UI delegate (NewWindow). Only real main-frame
  navigations are governed; a `nil` target frame (a new window) and iframes are let through.

`TestSuite` checks the verdicts for a table of URLs against `nav_policy::decide`
(`tests/cpp/navigation_policy.cpp`).

### 3.4 Origins and schemes per platform

Windows `https://lavista.bundle.invalid`, Linux `lavista-app://bundle`, macOS
`http://127.0.0.1:<port>`. Binary data uses the `lavista-bin` scheme on Windows and Linux.

---

## 4. Absent means fail or `false`, never a quiet success

**An operation a platform can't do either fails with a message (`fail(...)`) or sits
behind a capability that answers `false`. It never returns success while doing nothing.** A
stub that returns `{}` tells the caller the work happened. The two allowed forms are:

1. **Fail** — `Result<>::fail("…")` with a message that names the reason, so the page can
   take its fallback (for example, let the webview's own drag go ahead).
2. **Capability gap** — `supports(Capability) == false`, so the caller never tries.

Today: macOS `post_binary_data`, macOS and Linux `begin_file_drag`, and macOS
`load_embedded_bundle` fail; Linux `stage_file_drag` fails when it could copy nothing. The
`void` no-ops in §2.4 and §2.6 return nothing and promise nothing, so they don't break this
rule.

---

## 5. Tests

`TestSuite` covers what needs no window: the navigation policy, file-dialog filters, the
JSON helpers and the embedded-bundle format. `WindowTests` opens a real window and checks the
round trips between C++ and the page: function calls, events both ways, script evaluation,
title and size, file drops and binary data. Where `supports(BinaryPostTransport)` is
`false`, it checks that `post_binary_data` fails. On Windows it also checks that the
drop-capture script is installed and stops a page-level drop. Configure with
`-DLAVISTA_WINDOW_TESTS=ON` to run it under `ctest`.

A real drag from the file manager can't be driven by the tests: `Window::inject_file_drop`
enters the same resolve-and-dispatch path a real drop uses, but skips the OS gesture. Check
a real drag by hand on each platform after changing drop or drag-out code.
