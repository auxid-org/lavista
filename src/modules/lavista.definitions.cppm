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
 * @file lavista.definitions.cppm
 * @brief Shared LaVista types and option structs.
 *
 * Re-exported by `import lavista`. Types live in namespace `LaVista` and use LibAuxid aliases from `au`.
 */

module;

#include <auxid/macros.hpp>

export module lavista.definitions;

export import auxid;

AU_PROFILE(strict);

export namespace lavista
{
  using namespace au;

  /** @brief Metadata for a connected display. */
  struct DisplayInfo
  {
    i32 index{-1};  ///< Zero-based display index.
    i32 width{-1};  ///< Pixel width of the display.
    i32 height{-1}; ///< Pixel height of the display.
    i32 x{-1};      ///< X coordinate of the display origin (virtual desktop space).
    i32 y{-1};      ///< Y coordinate of the display origin (virtual desktop space).
  };

  /**
   * @brief Where the pointer is on the virtual desktop, and the display it is over.
   *
   * A page that wants to know whether a drag was released OUTSIDE its window (for
   * example to open what was dragged in a new window), and where to place that
   * window, cannot work it out from DOM coordinates: WebKit reports
   * `window.screenX/screenY` as 0 and a DragEvent's `screenX/screenY` relative to
   * the window, so "outside" is computed in the wrong space and a maximized window
   * can never satisfy it. Only the host knows the real answer.
   */
  struct CursorScreenPoint
  {
    i32 x{0};              ///< Pointer X in virtual-desktop coordinates.
    i32 y{0};              ///< Pointer Y in virtual-desktop coordinates.
    DisplayInfo display{}; ///< The display containing the pointer.
  };

  /**
   * @brief The OS colour-scheme preference: light/dark plus the high-contrast flag.
   *
   * The exact pair the host's `ColorSchemeChanged` listener forwards to the SPA (`dark`,
   * `high_contrast`). Answered by `query_color_scheme()`; on every platform the query reads
   * the same OS source the `ColorSchemeChanged` event watches, so the value the host re-reads
   * when an event fires always agrees with the event that woke it (win64 registry
   * `AppsUseLightTheme` + `SPI_GETHIGHCONTRAST`; linux the `org.freedesktop.appearance`
   * settings portal; macOS `NSApp.effectiveAppearance` +
   * `accessibilityDisplayShouldIncreaseContrast`). Both fields default to the safe
   * "light, no high contrast" answer — what every platform returns when its preference
   * source is unreachable, so the query never fails.
   */
  struct ColorScheme
  {
    bool dark{false};          ///< OS prefers a dark application colour scheme.
    bool high_contrast{false}; ///< OS high-contrast accessibility mode is active.
  };

  /**
   * @brief A non-owning view of an embedded SPA bundle image (a `.lvpack`).
   *
   * Produced at build time by `tools/lvpack.py` and embedded into the executable
   * via the `lavista_embed_bundle` CMake helper; obtain one at runtime with
   * `load_embedded_bundle()`. The bytes must outlive every window created with
   * it — for the RCDATA/embedded path that is the module lifetime, so a value
   * from `load_embedded_bundle()` is always safe to pass to `Window::create`.
   */
  struct BundlePackView
  {
    Span<const u8> AU_IN(static) bytes; ///< The pack image (not owned).

    [[nodiscard]] auto valid() const -> bool { return !bytes.empty(); }
  };

  /** @brief Options passed to `Window::create`. */
  struct WindowOptions
  {
    String title{"LaVista App"};   ///< Initial window title and default title-bar label.
    String spa_bundle_path{""};    ///< Path to the SPA build directory (e.g. Astro/Vite `dist/`).
    BundlePackView spa_bundle_pack{}; ///< Embedded SPA bundle. When `valid()`, it is served in place
                                   ///< of `spa_bundle_path` (which then need not exist) — the app ships
                                   ///< with no loose SPA files. `spa_query` semantics are unchanged.
                                   ///< Get one from `load_embedded_bundle()`. Windows + Linux (lavista-app
                                   ///< scheme); the fallback inline-HTML loader does not support packs.
    String spa_query{""};          ///< Optional query string (without leading '?') appended to the SPA entry URL,
                                   ///< e.g. "file=c%3A%5Cnotes.txt". Lets the host pass startup parameters to the SPA
                                   ///< via `location.search`. Windows (WebView2 virtual-host URL) only; ignored by
                                   ///< loaders that inline the SPA HTML (linux/fallback), which have no URL.
    String bootstrap_json{""};     ///< Host bootstrap payload (a complete JSON object) returned verbatim by the
                                   ///< `LaVista_Handshake` binding, JSON-string-escaped so the SPA receives it as a
                                   ///< string to validate. Empty here yields an empty handshake result.
    String icon_path{""};          ///< Path to a PNG/JPEG icon (required on supported platforms).
    String titlebar_theme{""};     ///< Default title-bar theme: "" (built-in default), "glass", "neon", "minimal", or "flat".

    i32 width{800};   ///< Initial client width in pixels.
    i32 height{600};  ///< Initial client height in pixels.
    i32 x{-1};        ///< Initial X position; `-1` lets the platform choose.
    i32 y{-1};        ///< Initial Y position; `-1` lets the platform choose.

    bool start_maximized{false}; ///< Create the window already maximized; `width/height/x/y` are then the
                                 ///< restore ("normal") bounds it un-maximizes to. Avoids a normal-then-maximize flash.
    bool start_hidden{false};    ///< Create without presenting the native window. Call `Window::show` once its
                                 ///< initial content is ready to avoid exposing a partially loaded frame.

    i32 display_index{-1}; ///< Target display index from `list_displays`; `-1` uses the primary display.
  };

  /**
   * @brief A window's placement: its restore ("normal") bounds plus whether it is maximized.
   *
   * Mirrors Win32 `WINDOWPLACEMENT` semantics — `x/y/width/height` are the bounds the window
   * occupies (or restores to, when `maximized`), captured atomically so maximize state and
   * normal bounds stay consistent. Feed straight back into `WindowOptions` to reopen a
   * window where it was.
   */
  struct WindowPlacement
  {
    i32 x{0};
    i32 y{0};
    i32 width{800};
    i32 height{600};
    bool maximized{false};
  };

  /**
   * @brief Drag-to-move region over the SPA content webview.
   *
   * Specify either percentage bounds (`start_*_percentage` / `end_*_percentage`) or pixel bounds
   * (`start_*_px` / `end_*_px`). Pixel values take precedence when non-negative.
   */
  struct WindowDragStripOptions
  {
    f32 start_x_percentage{0.0f};   ///< Left edge of the drag strip as a percentage of client width.
    f32 start_y_percentage{0.0f};   ///< Top edge as a percentage of client height.
    f32 end_x_percentage{100.0f};   ///< Right edge as a percentage of client width.
    f32 end_y_percentage{5.0f};     ///< Bottom edge as a percentage of client height.

    i32 start_x_px{-1}; ///< Left edge in pixels; used when >= 0.
    i32 start_y_px{-1}; ///< Top edge in pixels; used when >= 0.
    i32 end_x_px{-1};   ///< Right edge in pixels; used when >= 0.
    i32 end_y_px{-1};   ///< Bottom edge in pixels; used when >= 0.
  };

  /**
   * @brief A platform capability the embedder can query instead of branching on OS.
   *
   * The `platform_*` seam does not offer bit-identical behaviour on every OS: WebKit is
   * not Chromium, Wayland refuses unsolicited raises, and some transports have no peer on
   * a given toolkit. Rather than have the host re-derive those facts from `#if _WIN32`,
   * `lavista::supports(Capability)` answers them uniformly, so consumer code branches on
   * *capability*, not *platform*. Most values are a compile-time fact of the target;
   * `WindowRaise` on Linux is resolved from the live display
   * backend at runtime. The values reflect what the seam actually does today, not an
   * aspiration — see `docs/CONTRACT.md` for the per-capability rationale.
   */
  enum class Capability : u8
  {
    FileDragOut,         ///< Drag files OUT of the app to the desktop/Explorer (host drag source or staged pasteboard).
    BinaryPostTransport, ///< `post_binary_data` delivers raw bytes to the SPA (WebView2 shared buffer / custom URI scheme).
    PerWindowFrameTheme, ///< Theme the native window frame per-window (light/dark + border colour), not app-wide.
    OsColorSchemeEvents, ///< Raise `ColorSchemeChanged` when the OS light/dark or high-contrast preference changes.
    OsResumeEvents,      ///< Raise `Resumed` when the system wakes from suspend.
    WindowRaise,         ///< `Window::move_to_top` actually raises the window (compositor may decline on Wayland).
    EmbeddedBundle,      ///< Serve the SPA from a bundle embedded in the executable (`load_embedded_bundle`).
    InputFocusQuery,     ///< `Window::has_input_focus` returns a real answer (never a fabricated one).
  };

  /** @brief The size of a window's client area in pixels. */
  struct WindowSize
  {
    i32 width{0};
    i32 height{0};
  };

  /** @brief Where a window is on the virtual desktop, in pixels. */
  struct WindowPosition
  {
    i32 x{0};
    i32 y{0};
  };

  /** Native window/OS transitions surfaced to the embedder (S5 3C). */
  enum class WindowStateEventKind : u8
  {
    StateChanged,       ///< maximize/restore/minimize, fullscreen enter/leave, focus/blur
    DisplayChanged,     ///< monitor topology or DPI change affecting the window
    Resumed,            ///< system resumed from suspend
    ColorSchemeChanged, ///< OS light/dark or high-contrast change
  };

  /** Why a renderer/webview content process died, as observed by the surviving host (D2). */
  enum class RendererDeathReason : u8
  {
    Crashed,      ///< abnormal exit of the web content process (WebView2 render-process-exited / WebKit crashed)
    KilledByOom,  ///< terminated for exceeding a memory limit (WebView2 OUT_OF_MEMORY / WebKit exceeded-memory-limit)
    Unresponsive, ///< the web content process hung (WebView2 render-process-unresponsive); it may still recover
  };

  /**
   * @brief A window of the system with a web page in it. It is only a number, so it can be copied and kept.
   *
   * After `destroy` it names nothing, and every function of it returns an error. A number is never used
   * twice. An empty `Window` never names one. The destructor does nothing: `destroy` ends the window.
   *
   * All functions are for the main thread, unless they say something else.
   */
  class Window
  {
  public:
    constexpr Window() = default;
    constexpr explicit Window(u64 id) : m_id(id) {}

    [[nodiscard]] constexpr auto id() const -> u64 { return m_id; }

    [[nodiscard]] friend constexpr auto operator==(const Window &a, const Window &b) -> bool = default;

    /**
     * @brief Creates a native window, loads the SPA bundle, and installs the default host title bar.
     *
     * The default title bar matches the hello-lavista example: `WindowOptions.title` as the label and
     * `icon_path` embedded as a base64 data URI. Call `Window::set_titlebar` later to replace or clear it.
     *
     * @param options Window creation options.
     * @return The window. It lives until `destroy`.
     */
    [[nodiscard]] static auto create(const WindowOptions &options) -> Result<Window>;

    /**
     * @brief Presents and activates a window created with `WindowOptions::start_hidden`.
     *
     * Calling this for an already-visible window is harmless.
     */
    [[nodiscard]] auto show() const -> Result<void>;

    /** @brief Hides a native window without destroying its browser state. */
    [[nodiscard]] auto hide() const -> Result<void>;

    /**
     * @brief Requests that a window close through the platform's normal user-close path.
     *
     * Unlike `Window::destroy`, this preserves the vetoable close handshake and gives
     * the hosted application an opportunity to finish its asynchronous shutdown.
     * The request is asynchronous; keep pumping `Window::update` until it returns false.
     */
    [[nodiscard]] auto request_close() const -> Result<void>;

    /**
     * @brief Destroys a window and releases native resources.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto destroy() const -> Result<void>;

    /**
     * @brief Pumps the platform event loop for one frame.
     *
     * @return `true` while the window should keep running; `false` when closed.
     */
    [[nodiscard]] auto update() const -> bool;

    /**
     * @brief Blocks the calling thread until a window event arrives or a timeout elapses.
     *
     * Pair with `Window::update` in an event-driven run loop so an idle window costs
     * ~no CPU instead of busy-spinning the loop:
     * @code
     *   while (window.update()) { window.wait_for_events(); }
     * @endcode
     * The timeout bounds the block so timeout-driven work in `Window::update` (e.g. the
     * vetoable-close watchdog) still runs at idle. Apps that render every iteration
     * (e.g. animations) should not call this and keep spinning `Window::update` instead.
     *
     * @param timeout_ms Maximum time to block, in milliseconds.
     */
    auto wait_for_events(u32 timeout_ms = 100) const -> void;

    /**
     * @brief Returns the current client size in pixels.
     *
     * @return The size, without the frame of the window.
     */
    [[nodiscard]] auto size() const -> Result<WindowSize>;

    /**
     * @brief Returns the window position in virtual desktop coordinates.
     *
     * @return Where the top left corner is.
     */
    [[nodiscard]] auto position() const -> Result<WindowPosition>;

    /**
     * @brief Returns the window's placement: restore ("normal") bounds + maximized state.
     *
     * Captured atomically (Win32 `GetWindowPlacement` semantics) so the maximized flag and the
     * normal bounds are consistent even while the window is maximized. Persist this and feed it
     * back via `WindowOptions` (`x/y/width/height` + `start_maximized`) to reopen the window
     * where it was.
     *
     * @return The window placement.
     */
    [[nodiscard]] auto placement() const -> Result<WindowPlacement>;

    /**
     * @brief Returns the current window title string.
     *
     * @return Title text.
     */
    [[nodiscard]] auto title() const -> Result<String>;

    /**
     * @brief Sets the window title (OS chrome and default title bar label).
     *
     * @param title New title text.
     * @return Success or an error.
     */
    [[nodiscard]] auto set_title(StringView title) const -> Result<void>;

    /**
     * @brief Resizes the window client area.
     *
     * @param width New width in pixels.
     * @param height New height in pixels.
     * @return Success or an error.
     */
    [[nodiscard]] auto set_size(i32 width, i32 height) const -> Result<void>;

    /**
     * @brief Moves the window to the given virtual desktop coordinates.
     *
     * @param x New X position.
     * @param y New Y position.
     * @return Success or an error.
     */
    [[nodiscard]] auto set_position(i32 x, i32 y) const -> Result<void>;

    /** @brief Minimizes the window to the taskbar. */
    [[nodiscard]] auto minimize() const -> Result<void>;

    /** @brief Maximizes the window (no-op while fullscreen). */
    [[nodiscard]] auto maximize() const -> Result<void>;

    /** @brief Restores a maximized window to its normal bounds (no-op while fullscreen). */
    [[nodiscard]] auto unmaximize() const -> Result<void>;

    /** @brief True when the window is maximized (Win32 `IsZoomed` semantics). */
    [[nodiscard]] auto is_maximized() const -> Result<bool>;

    /**
     * @brief Enters or leaves borderless fullscreen on the window's current monitor.
     *
     * Saves and restores the pre-fullscreen style and placement; the content and titlebar
     * webviews are re-laid-out for the new client area. Idempotent per target state.
     */
    [[nodiscard]] auto set_fullscreen(bool fullscreen) const -> Result<void>;

    /** @brief True while the window is in borderless fullscreen. */
    [[nodiscard]] auto is_fullscreen() const -> Result<bool>;

    /** @brief Raises the window to the top of the Z-order without stealing focus modes. */
    [[nodiscard]] auto move_to_top() const -> Result<void>;

    /** @brief Foregrounds the window and gives its content webview keyboard focus. */
    [[nodiscard]] auto focus() const -> Result<void>;

    /**
     * @brief Configures a drag-to-move strip over the SPA content webview.
     *
     * @param drag_strip_options Region defined by percentages or pixels (see `WindowDragStripOptions`).
     * @return Success or an error.
     */
    [[nodiscard]] auto set_drag_strip(const WindowDragStripOptions &drag_strip_options) const -> Result<void>;

    /**
     * @brief Sets or clears a host-managed HTML title bar above the SPA.
     *
     * Renders `html` in a dedicated title-bar webview (replacing the default from `Window::create`).
     * Pass a full HTML document or a body fragment (wrapped automatically). Pass an empty string to remove the bar;
     * window chrome bindings move back to the content webview.
     *
     * Drag-to-move for the title-bar band is enabled only when `html` is non-empty and `height_px` > 0.
     * If `height_px` is 0 with non-empty `html`, space is reserved but dragging is off.
     *
     * @param html Title bar HTML, or empty to remove.
     * @param height_px Height of the title bar band in pixels.
     * @return Success or an error.
     */
    [[nodiscard]] auto set_titlebar(StringView html, i32 height_px = 40) const -> Result<void>;

    /**
     * @brief Recolours the active host title bar at runtime.
     *
     * Drives the title bar's CSS custom properties (`--tb-bg`, `--tb-fg`, `--tb-border`) so the bar can follow the
     * SPA's active colour theme without rebuilding its HTML. Each colour is any valid CSS colour string (e.g.
     * `#181818`, `rgb(...)`); an empty string leaves that property unchanged. No-op when no host title bar is active.
     *
     * @param background Title-bar background colour, or empty to keep the current value.
     * @param foreground Title-bar text/icon colour, or empty to keep the current value.
     * @param border Bottom-border colour, or empty to keep the current value.
     * @return Success or an error.
     */
    [[nodiscard]] auto set_titlebar_theme(StringView background, StringView foreground, StringView border) const -> Result<void>;

    /**
     * @brief Binds a string-keyed callback invoked from the SPA via host events.
     *
     * @param event Event name.
     * @param callback Handler receiving the event payload string.
     * @return Success or an error.
     */
    [[nodiscard]] auto bind_event(StringView event, Function<auto(StringView)->void> callback) const -> Result<void>;

    /**
     * @brief Removes a window event binding.
     *
     * @param event Event name previously passed to `Window::bind_event`.
     * @return Success or an error.
     */
    [[nodiscard]] auto unbind_event(StringView event) const -> Result<void>;

    /**
     * @brief Binds a host function on the SPA content webview (`window.<name>(...)`).
     *
     * The handler receives the JSON-encoded request argument from JavaScript and must return a UTF-8 string that is
     * a complete JSON value passed to the Promise on the JS side. Do not reuse the same `name` as `Window::bind_event`.
     *
     * @param name Function name exposed to JavaScript.
     * @param handler Callable returning a JSON value string.
     * @return Success or an error.
     */
    [[nodiscard]] auto bind_function(StringView name, Function<auto(StringView)->String> handler) const -> Result<void>;

    /**
     * @brief Removes a window function binding.
     *
     * @param name Function name previously passed to `Window::bind_function`.
     * @return Success or an error.
     */
    [[nodiscard]] auto unbind_function(StringView name) const -> Result<void>;

    /**
     * @brief Binds the default title bar menu button callback.
     *
     * @param callback Invoked when the built-in title bar menu button is clicked.
     * @return Success or an error.
     */
    [[nodiscard]] auto bind_menu_button(Function<auto()->void> callback) const -> Result<void>;

    /**
     * @brief Removes the default title bar menu button callback.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto unbind_menu_button() const -> Result<void>;

    /**
     * @brief Binds a callback invoked when the user requests to close the window.
     *
     * When bound, a native close request (title-bar close button, Alt+F4, OS close) does
     * NOT immediately destroy the window. Instead `callback` runs once -- the host can use
     * it to start an asynchronous shutdown in the SPA (flush UI state, write file backups,
     * stop the extension host) -- and the window stays alive until `Window::confirm_close`
     * is called or an internal watchdog timeout elapses. With no before-close callback
     * bound, close proceeds immediately (the default behaviour).
     *
     * @param callback Invoked once per close request, on the UI thread.
     * @return Success or an error.
     */
    [[nodiscard]] auto bind_before_close(Function<auto()->void> callback) const -> Result<void>;

    /**
     * @brief Removes the before-close callback; close requests proceed immediately again.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto unbind_before_close() const -> Result<void>;

    /**
     * @brief Proceeds with a close that a `Window::bind_before_close` callback deferred.
     *
     * Call this once the SPA's asynchronous shutdown has completed. The window then stops
     * running and `Window::update` returns `false`, so the host's run loop tears it down.
     * No-op when no close is pending for the window.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto confirm_close() const -> Result<void>;

    /**
     * @brief Cancels a close that a `Window::bind_before_close` callback deferred.
     *
     * Call this when the SPA decides NOT to close (e.g. the user cancelled a save prompt).
     * The window stays open and the deferred-close state is cleared, so a later close
     * request starts a fresh handshake. No-op when no close is pending.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto cancel_close() const -> Result<void>;

    /**
     * @brief Extends the watchdog deadline of a close that a `Window::bind_before_close`
     * callback deferred (the S5 keep-alive).
     *
     * The SPA calls this periodically while its asynchronous shutdown is legitimately in
     * flight -- most importantly while a save prompt waits on the user, which can take
     * arbitrarily long. Each call restarts the internal watchdog timeout, so the watchdog
     * measures silence (a hung renderer) rather than total handshake duration. No-op when
     * no close is pending for the window.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto extend_close() const -> Result<void>;

    /**
     * @brief Dispatches a JavaScript `CustomEvent` on the SPA content webview.
     *
     * @param event_name Event type name.
     * @param detail_json Complete JSON value for `event.detail` (default `"null"`).
     * @return Success or an error.
     */
    [[nodiscard]] auto dispatch_event(StringView event_name, StringView detail_json = "null") const -> Result<void>;

    /**
     * @brief Dispatches a `CustomEvent` with a plain UTF-8 string payload.
     *
     * The text is JSON-escaped automatically and becomes `event.detail` on the JavaScript side.
     *
     * @param event_name Event type name.
     * @param detail_text UTF-8 payload text.
     * @return Success or an error.
     */
    [[nodiscard]] auto dispatch_event_text(StringView event_name, StringView detail_text) const -> Result<void>;

    /**
     * @brief Injects an external file drop programmatically (S4 3B; automation/test affordance).
     *
     * Runs the registered `set_file_drop_resolver` handler over `paths` and dispatches the
     * result to `window`'s renderer exactly as a real OS drop would — the same resolve + dispatch tail
     * the WebView2 drop capture uses, only skipping the DOM `postMessage` -> path-read hop. Lets a
     * harness drive the drop pipeline deterministically without a physical drag.
     *
     * @param x,y Client coordinates for the synthesized drop.
     * @param paths Absolute OS paths (files and/or folders).
     * @return The dispatched JSON payload on success (empty if nothing was
     *         dispatched — no resolver, empty input, or resolver rejection).
     *
     * @note Requires `LAVISTA_TEST_AFFORDANCES=1` (the default). When LaVista is built with the
     *       affordances excluded, this declaration remains but every call fails immediately with
     *       "test affordances are not compiled into this build". Real OS drops are unaffected.
     */
    [[nodiscard]] auto inject_file_drop(u32 x, u32 y, Span<const String> paths) const -> Result<String>;

    /**
     * @brief Evaluates JavaScript source in the SPA content webview.
     *
     * Fire-and-forget: the script runs asynchronously on the webview's script thread and this call
     * returns as soon as it has been queued. It reports only whether the *request* was accepted, not
     * whether the script succeeded. To get a value back, have the script call a function installed with
     * `Window::bind_function`.
     *
     * @param javascript Source text to evaluate.
     * @return Success or an error.
     *
     * @note Requires `LAVISTA_TEST_AFFORDANCES=1` (the default). When LaVista is built with the
     *       affordances excluded, this declaration remains but every call fails immediately with
     *       "test affordances are not compiled into this build".
     */
    [[nodiscard]] auto eval_script(StringView javascript) const -> Result<void>;

    /**
     * @brief Gives native keyboard focus to the SPA content webview.
     *
     * Showing or activating the outer platform window does not necessarily move
     * focus into its embedded browser. This requests content focus through the
     * platform browser controller without synthesizing pointer input.
     *
     * @return Success or an error.
     */
    [[nodiscard]] auto focus_content() const -> Result<void>;

    /**
     * @brief Returns the platform window handle behind a `Window`, as an integer.
     *
     * On Windows this is the `HWND`. Intended for host code that needs to reach the native window for
     * something LaVista does not wrap -- foreground activation, synthesized input, or posting a native
     * close message. Returned as an integer so callers need not include the platform headers.
     *
     * @return The native handle, or an error on platforms where it is not exposed.
     */
    [[nodiscard]] auto native_handle() const -> Result<u64>;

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
     * @return True iff this window holds input focus.
     */
    [[nodiscard]] auto has_input_focus() const -> bool;

    /**
     * @brief Posts binary data to the SPA script environment.
     *
     * On Windows, uses WebView2's shared buffer. On Linux, uses a custom URI scheme under the hood.
     * The SPA should use the `liblavista` package to receive buffers via `onBinaryData`.
     *
     * @param buffer Raw bytes to post.
     * @return Success or an error.
     */
    [[nodiscard]] auto post_binary_data(Span<const u8> buffer) const -> Result<void>;

  private:
    u64 m_id = 0;
  };

  /**
   * @brief Returns a view of the SPA bundle embedded in the current executable.
   *
   * Locates the bundle image embedded by the `lavista_embed_bundle` CMake helper
   * (a Windows RCDATA resource; on other platforms a linked data symbol). Pass the
   * result as `WindowOptions::spa_bundle_pack` to serve the SPA from the
   * executable with no loose files. The returned bytes live for the module's
   * lifetime. Errors if no bundle was embedded (e.g. a dev build that ships the
   * SPA on disk instead) — treat that as "use `spa_bundle_path`".
   *
   * @return A `BundlePackView` over the embedded image, or an error if none.
   */
  auto load_embedded_bundle() -> Result<BundlePackView>;

  /**
   * @brief Registers a process-wide listener for native window/OS state transitions.
   *
   * Called on the UI thread with the affected window. The listener queries whatever detail it
   * needs (`Window::is_maximized`, `Window::is_fullscreen`, ...) and forwards to its renderer;
   * LaVista itself attaches no payload. Replaces any previous listener.
   */
  auto set_window_event_listener(Function<auto(Window, WindowStateEventKind)->void> listener) -> void;

  /** @brief Stops calling the listener of `set_window_event_listener`. */
  auto clear_window_event_listener() -> void;

  /**
   * @brief Registers a process-wide listener for renderer/webview content-process death (D2).
   *
   * The host process SURVIVES a renderer/webview death, so its crash-watcher supervisor (armed for the
   * host) never sees one -- this callback is the only signal that a web content process died under it.
   * Called on the UI thread with the affected window and a mapped `RendererDeathReason`; LaVista
   * attaches no payload beyond the reason. This is the opposite direction of the host->renderer event
   * flow: the embedder registers a listener here and LaVista calls it; LaVista never calls back into
   * the embedder's own modules. Replaces any previous listener.
   */
  auto set_renderer_death_listener(Function<auto(Window, RendererDeathReason)->void> listener) -> void;

  /** @brief Stops calling the listener of `set_renderer_death_listener`. */
  auto clear_renderer_death_listener() -> void;

  /**
   * @brief Registers a process-wide handler for external OS file drops (S4 3B).
   *
   * WebView2 keeps its default drag handling; the renderer re-posts the dropped files and LaVista
   * reads their real OS paths host-side. This handler receives those raw absolute paths (files and
   * folders) and returns a JSON payload to dispatch to the renderer as a `lavista-external-drop`
   * CustomEvent — letting the embedder apply its own security policy and payload shape before the
   * paths reach the page. Returning an empty string suppresses the dispatch. Replaces any previous
   * handler.
   *
   * @param resolver `(window_id, x, y, paths) -> detail_json`. Called on the UI thread.
   */
  auto set_file_drop_resolver(
      Function<auto(StringView window_id, u32 x, u32 y, Span<const String> paths)->String> resolver) -> void;

  /** @brief Stops calling the handler of `set_file_drop_resolver`. */
  auto clear_file_drop_resolver() -> void;
} // namespace lavista
