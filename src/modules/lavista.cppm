// LaVista: A Modern Platform for C++ Desktop Apps.
//
// Copyright (C) 2026 I-A-S (ias@iasoft.dev)
// Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

/**
 * @file lavista.cppm
 * @brief LaVista public module interface.
 *
 * Import with `import lavista;` to access namespace `LaVista` and re-exported LibAuxid types from `au`.
 * Use `<auxid/macros.hpp>` for `AU_TRY_*` helpers.
 */

module;

#include <functional>
#include <string>
#include <vector>

export module lavista;

export import auxid;
export import lavista.definitions;

export namespace LaVista
{
  using namespace au;

  /**
   * @brief Opens a native file picker for a single file.
   *
   * @param filters NFD filter pairs (description, extension pattern, …); may be empty.
   * @param default_path Initial directory or file path shown in the dialog.
   * @return Selected path on success, empty `Option` if the user cancelled, or an error (see NFD message in result).
   */
  auto open_file_dialog(const Span<const char *const> &filters, const String &default_path = "")
      -> Result<Option<String>>;

  /**
   * @brief Opens a native file picker allowing multiple files.
   *
   * @param filters NFD filter pairs (description, extension pattern, …); may be empty.
   * @param default_path Initial directory shown in the dialog.
   * @return Selected paths on success, empty `Option` if cancelled, or an error.
   */
  auto open_files_dialog(const Span<const char *const> &filters, const String &default_path = "")
      -> Result<Option<Vec<String>>>;

  /**
   * @brief Opens a native folder picker.
   *
   * @param default_path Initial directory shown in the dialog.
   * @return Selected folder path on success, empty `Option` if cancelled, or an error.
   */
  auto open_folder_dialog(const String &default_path = "") -> Result<Option<String>>;

  /**
   * @brief Opens a native save-file dialog.
   *
   * @param filters NFD filter pairs (description, extension pattern, …); may be empty.
   * @param default_path Initial directory or suggested file path.
   * @return Chosen save path on success, empty `Option` if cancelled, or an error.
   */
  auto save_file_dialog(const Span<const char *const> &filters, const String &default_path = "")
      -> Result<Option<String>>;

  /**
   * @brief Queries connected displays.
   *
   * @return A vector of `DisplayInfo` entries with index, size, and position.
   */
  auto get_displays() -> Result<Vec<DisplayInfo>>;

  /**
   * @brief Current pointer position on the virtual desktop, with its display.
   *
   * Answers the question a web page cannot answer for itself on every platform:
   * where the pointer actually is in screen space. Fails on platforms with no
   * implementation, so callers keep whatever fallback they had.
   */
  auto cursor_screen_point() -> Result<CursorScreenPoint>;

  /**
   * @brief The installed renderer-runtime version string (WebView2 on Windows).
   *
   * A static query that needs no window/webview instance; used by the host to
   * populate `renderer.engineVersion` in the bootstrap payload. Empty string on
   * failure or where the platform has no queryable runtime version.
   */
  auto webview_runtime_version() -> String;

  /**
   * @brief The OS colour-scheme preference: light/dark plus the high-contrast flag.
   *
   * The portable answer to the one question the host's `ColorSchemeChanged` listener needs
   * off Windows, replacing the `#if _WIN32` registry read the host used to carry. On each
   * platform the query reads the very source that platform's `ColorSchemeChanged` raise site
   * watches (win64 the theme registry, linux the `org.freedesktop.appearance` settings portal,
   * macOS `NSApp.effectiveAppearance`), so the value re-read for an event agrees with the
   * event. Never fails: an unreachable preference source yields the safe "light, no high
   * contrast" default. `supports(OsColorSchemeEvents)` says whether the matching event fires.
   */
  auto query_color_scheme() -> ColorScheme;

  /**
   * @brief Reveal a path in the desktop file manager with the item selected.
   *
   * The portable OS-shell verb behind `INativeHostService.showItemInFolder`, moved below the
   * seam from the host's per-platform block (contract Phase 3b). Explorer `/select` on win64,
   * Finder `open -R` on macOS, the `org.freedesktop.FileManager1` D-Bus interface on linux.
   * Must run in the foreground host (the spawned window otherwise loses the foreground race);
   * LaVista is linked there, so it does. Best-effort: fails with an honest message where no
   * file manager answers, never a silent success.
   */
  auto reveal_path_in_file_manager(const String &path) -> Result<void>;

  /**
   * @brief Open a URL / file with its OS default handler, from the foreground host.
   *
   * Backs `INativeHostService.openExternal`. `ShellExecuteW` on win64, `open` on macOS,
   * `xdg-open` on linux. Host-owned for the same foreground-activation reason as
   * `reveal_path_in_file_manager`. Fails with an honest message where no handler is available.
   */
  auto open_external_target(const String &target) -> Result<void>;

  /**
   * @brief Move a file/folder to the OS trash (undo-able), from the foreground host.
   *
   * Backs `INativeHostService.trash` / the workbench delete-to-trash path. Recycle Bin via
   * `SHFileOperationW(FO_DELETE | FOF_ALLOWUNDO)` on win64, `-[NSFileManager trashItemAtURL:]`
   * on macOS, `gio trash` on linux. The one member of the family whose result the caller
   * reports back, so it is synchronous; fails honestly where the trash operation is refused.
   */
  auto move_to_trash(const String &path) -> Result<void>;

  /**
   * @brief Whether this build/platform supports a given capability.
   *
   * The one query the host should ask instead of `#if _WIN32`. Answers are honest about
   * the current seam: a capability that is a documented no-op or a loud failure on this
   * platform returns `false` (e.g. `FileDragOut` on Linux, `BinaryPostTransport` on
   * macOS, `OsColorSchemeEvents` off Windows). Compile-time per platform except
   * `WindowRaise` (and `InputFocusQuery` under Wayland), which read the live display
   * backend. See `docs/CONTRACT.md` for the per-capability contract and rationale.
   *
   * @param capability The capability to query.
   * @return True iff a real implementation exists and behaves on this platform/session.
   */
  auto supports(Capability capability) -> bool;

  /**
   * @brief Escapes text as a JSON string literal.
   *
   * Returns `raw` wrapped in double quotes with standard JSON escaping, suitable for embedding in JSON payloads
   * or JavaScript source text.
   *
   * @param raw UTF-8 input text.
   * @return JSON string literal.
   */
  auto json_escape_for_string_literal(StringView raw) -> String;

  /**
   * @brief Serializes strings as a JSON array.
   *
   * Each element is escaped via `json_escape_for_string_literal`, e.g. `["a","b"]`.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(const Vec<String> &items) -> String;

  /**
   * @brief Serializes integers as a JSON array of numbers.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(const Vec<i32> &items) -> String;

  /**
   * @brief Serializes floats as a JSON array of numbers.
   *
   * Non-finite values encode as `null`.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(const Vec<f32> &items) -> String;

  /**
   * @brief Creates a native window, loads the SPA bundle, and installs the default host title bar.
   *
   * The default title bar matches the hello-lavista example: `WindowCreateOptions.title` as the label and
   * `icon_path` embedded as a base64 data URI. Call `set_window_titlebar` later to replace or clear it.
   *
   * @param options Window creation options.
   * @return Opaque `Window` handle on success.
   */
  auto create_window(const WindowCreateOptions &options) -> Result<Window>;

  /**
   * @brief Presents and activates a window created with `WindowCreateOptions::start_hidden`.
   *
   * Calling this for an already-visible window is harmless.
   */
  auto show_window(Window window) -> Result<void>;

  /** @brief Hides a native window without destroying its browser state. */
  auto hide_window(Window window) -> Result<void>;

  /**
   * @brief Requests that a window close through the platform's normal user-close path.
   *
   * Unlike `destroy_window`, this preserves the vetoable close handshake and gives
   * the hosted application an opportunity to finish its asynchronous shutdown.
   * The request is asynchronous; keep pumping `update_window` until it returns false.
   */
  auto request_window_close(Window window) -> Result<void>;

  /**
   * @brief Returns a view of the SPA bundle embedded in the current executable.
   *
   * Locates the bundle image embedded by the `lavista_embed_bundle` CMake helper
   * (a Windows RCDATA resource; on other platforms a linked data symbol). Pass the
   * result as `WindowCreateOptions::spa_bundle_pack` to serve the SPA from the
   * executable with no loose files. The returned bytes live for the module's
   * lifetime. Errors if no bundle was embedded (e.g. a dev build that ships the
   * SPA on disk instead) — treat that as "use `spa_bundle_path`".
   *
   * @return A `BundlePackView` over the embedded image, or an error if none.
   */
  auto load_embedded_bundle() -> Result<BundlePackView>;

  /**
   * @brief Destroys a window and releases native resources.
   *
   * @param window Window handle from `create_window`.
   * @return Success or an error.
   */
  auto destroy_window(Window window) -> Result<void>;

  /**
   * @brief Pumps the platform event loop for one frame.
   *
   * @param window Window handle.
   * @return `true` while the window should keep running; `false` when closed.
   */
  auto update_window(Window window) -> bool;

  /**
   * @brief Blocks the calling thread until a window event arrives or a timeout elapses.
   *
   * Pair with `update_window` in an event-driven run loop so an idle window costs
   * ~no CPU instead of busy-spinning the loop:
   * @code
   *   while (update_window(window)) { wait_for_events(window); }
   * @endcode
   * The timeout bounds the block so timeout-driven work in `update_window` (e.g. the
   * vetoable-close watchdog) still runs at idle. Apps that render every iteration
   * (e.g. animations) should not call this and keep spinning `update_window` instead.
   *
   * @param window Window handle.
   * @param timeout_ms Maximum time to block, in milliseconds.
   */
  auto wait_for_events(Window window, u32 timeout_ms = 100) -> void;

  /**
   * @brief Returns the current client size in pixels.
   *
   * @param window Window handle.
   * @return `(width, height)` pair.
   */
  auto get_window_size(Window window) -> Result<Pair<i32, i32>>;

  /**
   * @brief Returns the window position in virtual desktop coordinates.
   *
   * @param window Window handle.
   * @return `(x, y)` pair.
   */
  auto get_window_position(Window window) -> Result<Pair<i32, i32>>;

  /**
   * @brief Returns the window's placement: restore ("normal") bounds + maximized state.
   *
   * Captured atomically (Win32 `GetWindowPlacement` semantics) so the maximized flag and the
   * normal bounds are consistent even while the window is maximized. Persist this and feed it
   * back via `WindowCreateOptions` (`x/y/width/height` + `start_maximized`) to reopen the window
   * where it was.
   *
   * @param window Window handle.
   * @return The window placement.
   */
  auto get_window_placement(Window window) -> Result<WindowPlacement>;

  /**
   * @brief Returns the current window title string.
   *
   * @param window Window handle.
   * @return Title text.
   */
  auto get_window_title(Window window) -> Result<String>;

  /**
   * @brief Sets the window title (OS chrome and default title bar label).
   *
   * @param window Window handle.
   * @param title New title text.
   * @return Success or an error.
   */
  auto set_window_title(Window window, const String &title) -> Result<void>;

  /**
   * @brief Resizes the window client area.
   *
   * @param window Window handle.
   * @param width New width in pixels.
   * @param height New height in pixels.
   * @return Success or an error.
   */
  auto set_window_size(Window window, i32 width, i32 height) -> Result<void>;

  /**
   * @brief Moves the window to the given virtual desktop coordinates.
   *
   * @param window Window handle.
   * @param x New X position.
   * @param y New Y position.
   * @return Success or an error.
   */
  auto set_window_position(Window window, i32 x, i32 y) -> Result<void>;

  /** @brief Minimizes the window to the taskbar. */
  auto minimize_window(Window window) -> Result<void>;

  /** @brief Maximizes the window (no-op while fullscreen). */
  auto maximize_window(Window window) -> Result<void>;

  /** @brief Restores a maximized window to its normal bounds (no-op while fullscreen). */
  auto unmaximize_window(Window window) -> Result<void>;

  /** @brief True when the window is maximized (Win32 `IsZoomed` semantics). */
  auto is_window_maximized(Window window) -> Result<bool>;

  /**
   * @brief Enters or leaves borderless fullscreen on the window's current monitor.
   *
   * Saves and restores the pre-fullscreen style and placement; the content and titlebar
   * webviews are re-laid-out for the new client area. Idempotent per target state.
   */
  auto set_window_fullscreen(Window window, bool fullscreen) -> Result<void>;

  /** @brief True while the window is in borderless fullscreen. */
  auto is_window_fullscreen(Window window) -> Result<bool>;

  /** @brief Raises the window to the top of the Z-order without stealing focus modes. */
  auto move_window_top(Window window) -> Result<void>;

  /** @brief Foregrounds the window and gives its content webview keyboard focus. */
  auto focus_window(Window window) -> Result<void>;

  /** Native window/OS transitions surfaced to the embedder (S5 3C). */
  enum class WindowStateEventKind : u8
  {
    StateChanged,       ///< maximize/restore/minimize, fullscreen enter/leave, focus/blur
    DisplayChanged,     ///< monitor topology or DPI change affecting the window
    Resumed,            ///< system resumed from suspend
    ColorSchemeChanged, ///< OS light/dark or high-contrast change
  };

  /**
   * @brief Registers a process-wide listener for native window/OS state transitions.
   *
   * Called on the UI thread with the affected window. The listener queries whatever detail it
   * needs (`is_window_maximized`, `is_window_fullscreen`, ...) and forwards to its renderer;
   * LaVista itself attaches no payload. Replaces any previous listener; pass a
   * default-constructed function to clear.
   */
  auto set_window_event_listener(std::function<void(Window, WindowStateEventKind)> listener) -> void;

  /** Why a renderer/webview content process died, as observed by the surviving host (D2). */
  enum class RendererDeathReason : u8
  {
    Crashed,      ///< abnormal exit of the web content process (WebView2 render-process-exited / WebKit crashed)
    KilledByOom,  ///< terminated for exceeding a memory limit (WebView2 OUT_OF_MEMORY / WebKit exceeded-memory-limit)
    Unresponsive, ///< the web content process hung (WebView2 render-process-unresponsive); it may still recover
  };

  /**
   * @brief Registers a process-wide listener for renderer/webview content-process death (D2).
   *
   * The host process SURVIVES a renderer/webview death, so its crash-watcher supervisor (armed for the
   * host) never sees one -- this callback is the only signal that a web content process died under it.
   * Called on the UI thread with the affected window and a mapped `RendererDeathReason`; LaVista
   * attaches no payload beyond the reason. This is the opposite direction of the host->renderer event
   * flow: the embedder registers a listener here and LaVista calls it; LaVista never calls back into
   * the embedder's own modules. Replaces any previous listener; pass a default-constructed function to
   * clear.
   */
  auto set_renderer_death_listener(std::function<void(Window, RendererDeathReason)> listener) -> void;

  /**
   * @brief Configures a drag-to-move strip over the SPA content webview.
   *
   * @param window Window handle.
   * @param drag_strip_options Region defined by percentages or pixels (see `WindowDragStripOptions`).
   * @return Success or an error.
   */
  auto set_window_drag_strip(Window window, const WindowDragStripOptions &drag_strip_options) -> Result<void>;

  /**
   * @brief Sets or clears a host-managed HTML title bar above the SPA.
   *
   * Renders `html` in a dedicated title-bar webview (replacing the default from `create_window`).
   * Pass a full HTML document or a body fragment (wrapped automatically). Pass an empty string to remove the bar;
   * window chrome bindings move back to the content webview.
   *
   * Drag-to-move for the title-bar band is enabled only when `html` is non-empty and `height_px` > 0.
   * If `height_px` is 0 with non-empty `html`, space is reserved but dragging is off.
   *
   * @param window Window handle.
   * @param html Title bar HTML, or empty to remove.
   * @param height_px Height of the title bar band in pixels.
   * @return Success or an error.
   */
  auto set_window_titlebar(Window window, const String &html, i32 height_px = 40) -> Result<void>;

  /**
   * @brief Recolours the active host title bar at runtime.
   *
   * Drives the title bar's CSS custom properties (`--tb-bg`, `--tb-fg`, `--tb-border`) so the bar can follow the
   * SPA's active colour theme without rebuilding its HTML. Each colour is any valid CSS colour string (e.g.
   * `#181818`, `rgb(...)`); an empty string leaves that property unchanged. No-op when no host title bar is active.
   *
   * @param window Window handle.
   * @param background Title-bar background colour, or empty to keep the current value.
   * @param foreground Title-bar text/icon colour, or empty to keep the current value.
   * @param border Bottom-border colour, or empty to keep the current value.
   * @return Success or an error.
   */
  auto set_titlebar_theme(Window window, const String &background, const String &foreground, const String &border)
      -> Result<void>;

  /**
   * @brief Binds a string-keyed callback invoked from the SPA via host events.
   *
   * @param window Window handle.
   * @param event Event name.
   * @param callback Handler receiving the event payload string.
   * @return Success or an error.
   */
  auto bind_window_event(Window window, const String &event, const std::function<void(const String &)> &callback)
      -> Result<void>;

  /**
   * @brief Removes a window event binding.
   *
   * @param window Window handle.
   * @param event Event name previously passed to `bind_window_event`.
   * @return Success or an error.
   */
  auto unbind_window_event(Window window, const String &event) -> Result<void>;

  /**
   * @brief Binds a host function on the SPA content webview (`window.<name>(...)`).
   *
   * The handler receives the JSON-encoded request argument from JavaScript and must return a UTF-8 string that is
   * a complete JSON value passed to the Promise on the JS side. Do not reuse the same `name` as `bind_window_event`.
   *
   * @param window Window handle.
   * @param name Function name exposed to JavaScript.
   * @param handler Callable returning a JSON value string.
   * @return Success or an error.
   */
  auto bind_window_function(Window window, const String &name, const std::function<String(const String &)> &handler)
      -> Result<void>;

  /**
   * @brief Removes a window function binding.
   *
   * @param window Window handle.
   * @param name Function name previously passed to `bind_window_function`.
   * @return Success or an error.
   */
  auto unbind_window_function(Window window, const String &name) -> Result<void>;

  /**
   * @brief Binds the default title bar menu button callback.
   *
   * @param window Window handle.
   * @param callback Invoked when the built-in title bar menu button is clicked.
   * @return Success or an error.
   */
  auto bind_window_menu_button(Window window, const std::function<void()> &callback) -> Result<void>;

  /**
   * @brief Removes the default title bar menu button callback.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto unbind_window_menu_button(Window window) -> Result<void>;

  /**
   * @brief Binds a callback invoked when the user requests to close the window.
   *
   * When bound, a native close request (title-bar close button, Alt+F4, OS close) does
   * NOT immediately destroy the window. Instead `callback` runs once -- the host can use
   * it to start an asynchronous shutdown in the SPA (flush UI state, write file backups,
   * stop the extension host) -- and the window stays alive until `confirm_window_close`
   * is called or an internal watchdog timeout elapses. With no before-close callback
   * bound, close proceeds immediately (the default behaviour).
   *
   * @param window Window handle.
   * @param callback Invoked once per close request, on the UI thread.
   * @return Success or an error.
   */
  auto bind_window_before_close(Window window, const std::function<void()> &callback) -> Result<void>;

  /**
   * @brief Removes the before-close callback; close requests proceed immediately again.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto unbind_window_before_close(Window window) -> Result<void>;

  /**
   * @brief Proceeds with a close that a `bind_window_before_close` callback deferred.
   *
   * Call this once the SPA's asynchronous shutdown has completed. The window then stops
   * running and `update_window` returns `false`, so the host's run loop tears it down.
   * No-op when no close is pending for the window.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto confirm_window_close(Window window) -> Result<void>;

  /**
   * @brief Cancels a close that a `bind_window_before_close` callback deferred.
   *
   * Call this when the SPA decides NOT to close (e.g. the user cancelled a save prompt).
   * The window stays open and the deferred-close state is cleared, so a later close
   * request starts a fresh handshake. No-op when no close is pending.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto cancel_window_close(Window window) -> Result<void>;

  /**
   * @brief Extends the watchdog deadline of a close that a `bind_window_before_close`
   * callback deferred (the S5 keep-alive).
   *
   * The SPA calls this periodically while its asynchronous shutdown is legitimately in
   * flight -- most importantly while a save prompt waits on the user, which can take
   * arbitrarily long. Each call restarts the internal watchdog timeout, so the watchdog
   * measures silence (a hung renderer) rather than total handshake duration. No-op when
   * no close is pending for the window.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto extend_window_close(Window window) -> Result<void>;

  /**
   * @brief Dispatches a JavaScript `CustomEvent` on the SPA content webview.
   *
   * @param window Window handle.
   * @param event_name Event type name.
   * @param detail_json Complete JSON value for `event.detail` (default `"null"`).
   * @return Success or an error.
   */
  auto dispatch_window_event(Window window, const String &event_name, const String &detail_json = "null")
      -> Result<void>;

  /**
   * @brief Dispatches a `CustomEvent` with a plain UTF-8 string payload.
   *
   * The text is JSON-escaped automatically and becomes `event.detail` on the JavaScript side.
   *
   * @param window Window handle.
   * @param event_name Event type name.
   * @param detail_text UTF-8 payload text.
   * @return Success or an error.
   */
  auto dispatch_window_event_text(Window window, const String &event_name, const String &detail_text) -> Result<void>;

  /**
   * @brief Registers a process-wide handler for external OS file drops (S4 3B).
   *
   * WebView2 keeps its default drag handling; the renderer re-posts the dropped files and LaVista
   * reads their real OS paths host-side. This handler receives those raw absolute paths (files and
   * folders) and returns a JSON payload to dispatch to the renderer as a `lavista-external-drop`
   * CustomEvent — letting the embedder apply its own security policy and payload shape before the
   * paths reach the page. Returning an empty string suppresses the dispatch. Replaces any previous
   * handler; pass a default-constructed function to clear it.
   *
   * @param resolver `(window_id, x, y, paths) -> detail_json`. Called on the UI thread.
   */
  auto set_external_file_drop_resolver(
      std::function<std::string(const std::string &window_id, unsigned x, unsigned y,
                                const std::vector<std::wstring> &paths)>
          resolver) -> void;

  /**
   * @brief Injects an external file drop programmatically (S4 3B; automation/test affordance).
   *
   * Runs the registered `set_external_file_drop_resolver` handler over `paths` and dispatches the
   * result to `window`'s renderer exactly as a real OS drop would — the same resolve + dispatch tail
   * the WebView2 drop capture uses, only skipping the DOM `postMessage` -> path-read hop. Lets a
   * harness drive the drop pipeline deterministically without a physical drag.
   *
   * @param window Target window.
   * @param x,y Client coordinates for the synthesized drop.
   * @param paths Absolute OS paths (files and/or folders).
   * @return The dispatched `shell.externalDrop` JSON payload on success (empty if nothing was
   *         dispatched — no resolver, empty input, or resolver rejection).
   *
   * @note Requires `LAVISTA_TEST_AFFORDANCES=1` (the default). When LaVista is built with the
   *       affordances excluded, this declaration remains but every call fails immediately with
   *       "test affordances are not compiled into this build". Real OS drops are unaffected.
   */
  auto inject_external_file_drop(Window window, unsigned x, unsigned y,
                                 const std::vector<std::wstring> &paths) -> Result<String>;

  /**
   * @brief Evaluates JavaScript source in the SPA content webview.
   *
   * Fire-and-forget: the script runs asynchronously on the webview's script thread and this call
   * returns as soon as it has been queued. It reports only whether the *request* was accepted, not
   * whether the script succeeded. To get a value back, have the script call a function installed with
   * `bind_window_function`.
   *
   * @param window Window handle.
   * @param javascript Source text to evaluate.
   * @return Success or an error.
   *
   * @note Requires `LAVISTA_TEST_AFFORDANCES=1` (the default). When LaVista is built with the
   *       affordances excluded, this declaration remains but every call fails immediately with
   *       "test affordances are not compiled into this build".
   */
  auto eval_window_script(Window window, const String &javascript) -> Result<void>;

  /**
   * @brief Gives native keyboard focus to the SPA content webview.
   *
   * Showing or activating the outer platform window does not necessarily move
   * focus into its embedded browser. This requests content focus through the
   * platform browser controller without synthesizing pointer input.
   *
   * @param window Window handle.
   * @return Success or an error.
   */
  auto focus_window_content(Window window) -> Result<void>;

  /**
   * @brief Returns the platform window handle behind a `Window`, as an integer.
   *
   * On Windows this is the `HWND`. Intended for host code that needs to reach the native window for
   * something LaVista does not wrap -- foreground activation, synthesized input, or posting a native
   * close message. Returned as an integer so callers need not include the platform headers.
   *
   * @param window Window handle.
   * @return The native handle, or an error on platforms where it is not exposed.
   */
  auto get_window_native_handle(Window window) -> Result<u64>;

  /**
   * @brief Whether `window` currently holds the platform's input focus.
   *
   * Windows compares the foreground HWND. X11 tests whether the window's GDK
   * surface appears on the ancestor chain of the X input focus -- robust to a
   * reparenting window manager, which inserts a frame window between the root
   * and the surface, so a naive id comparison at a fixed tree level fails.
   * Wayland and the headless fallback return false (they cannot tell), never a
   * fabricated true.
   *
   * @param window The window to test.
   * @return True iff this window holds input focus.
   */
  auto window_has_input_focus(Window window) -> bool;

  /**
   * @brief Posts binary data to the SPA script environment.
   *
   * On Windows, uses WebView2's shared buffer. On Linux, uses a custom URI scheme under the hood.
   * The SPA should use the `liblavista` package to receive buffers via `onBinaryData`.
   *
   * @param window Window handle.
   * @param buffer Raw bytes to post.
   * @return Success or an error.
   */
  auto post_binary_data(Window window, const Span<const u8> &buffer) -> Result<void>;
} // namespace LaVista
