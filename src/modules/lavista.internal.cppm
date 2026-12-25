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

module;

#include <auxid/macros.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <LaVista_platform_context.hpp>

export module lavista.internal;

import auxid;
import lavista.definitions;

AU_PROFILE(trusted, "the state that the callbacks of an operating system share through raw handles, and the functions "
                    "that each platform implements. All of it is for the main thread");

/** @cond INTERNAL */
export namespace LaVista
{
  using namespace au;

  namespace _internal
  {
    struct DragBindCtx
    {
      Window window;
      webview_t sender = nullptr;
    };

    struct ChromeBindCtx
    {
      Window window;
      webview_t sender = nullptr;
    };
  } // namespace _internal

  template <typename Signature> class SharedCallback;

  /**
   * @brief What the app gave to be called, kept by the window and by every call that is running.
   *
   * A callback may unbind or replace itself, or run an event loop in which the page calls it again. So each call
   * holds a copy of this, and the function lives until the last of them returns. For the main thread only.
   */
  template <typename R, typename... Args>
  class AU_TRUSTED("a call can start while another one of the same function runs, as with any C++ lambda, and all of "
                   "them are on the main thread") SharedCallback<auto(Args...)->R>
  {
  public:
    SharedCallback() = default;

    // Not a constructor, because this class can be called too, so a Function could be made from it.
    [[nodiscard]] static auto of(Function<auto(Args...)->R> function) -> SharedCallback
    {
      SharedCallback out;
      out.m_function = make_arc<Function<auto(Args...)->R>>(std::move(function));
      return out;
    }

    explicit operator bool() const { return m_function.has_value(); }

    auto operator()(Args... args) const -> R
    {
      return const_cast<Function<auto(Args...)->R> &>(**m_function)(static_cast<Args &&>(args)...);
    }

  private:
    Option<au::Arc<Function<auto(Args...)->R>>> m_function;
  };

  struct BindingContext_T
  {
    Window window;
    String event;
  };

  struct JsonBindingContext_T
  {
    Window window;
    String name;
  };

  /// The windows that exist, so that a Window that is left over from an old one finds nothing. For the main thread only.
  struct Window_T;
  auto register_window(Window_T *state) -> Window;
  auto unregister_window(Window window) -> void;

  struct Window_T
  {
    Window_T() : handle(register_window(this)) {}
    ~Window_T() { unregister_window(handle); }
    Window_T(const Window_T &) = delete;
    auto operator=(const Window_T &) -> Window_T & = delete;

    const Window handle;
    webview_t webview = nullptr;
    String title;
    i32 width = 0;
    i32 height = 0;
    i32 x = -1;
    i32 y = -1;
    WindowDragStripOptions drag_strip{};
    WindowDragStripOptions drag_strip_backup{};
    bool drag_strip_backup_valid = false;
    bool content_drag_strip_js_installed = false;
    bool titlebar_drag_strip_js_installed = false;
    webview_t titlebar_webview = nullptr;
    i32 titlebar_height_px = 0;
    String titlebar_html{};
    bool running = true;
    bool show_maximized_on_present = false;
    // Normal/restore bounds captured when a maximized+hidden launch pre-sizes the
    // hidden window to the monitor work area (so the SPA's first layout measures
    // the real maximized client size instead of the small restore bounds).
    // platform_show_window puts these back right before SW_MAXIMIZE so the OS
    // records the true restore rectangle.
    bool present_restore_bounds_valid = false;
    i32 present_restore_x = 0;
    i32 present_restore_y = 0;
    i32 present_restore_width = 0;
    i32 present_restore_height = 0;
    HashMap<String, SharedCallback<auto(const String &)->void>> callbacks;
    SharedCallback<auto()->void> menu_button_callback;
    bool menu_button_callback_bound = false;
    // Vetoable-close handshake. When a before-close callback is bound, a native close
    // request (title-bar close / Alt+F4 / OS close) does not destroy the window: the
    // callback runs (the host starts an async SPA shutdown) and the window stays alive
    // until `confirm_window_close` is called or the watchdog in `update_window` fires.
    SharedCallback<auto()->void> before_close_callback;
    bool before_close_callback_bound = false;
    bool close_requested = false;
    bool close_confirmed = false;
    std::chrono::steady_clock::time_point close_requested_at{};
    // S5 keep-alive: refreshed by extend_window_close while the SPA's shutdown
    // handshake is legitimately in flight (e.g. a save prompt waiting on the user).
    // The close watchdog measures from the LATEST of request/extend, so it fires
    // only after a period of silence from the renderer, never mid-handshake.
    std::chrono::steady_clock::time_point close_extended_at{};
    // The vendored webview queues both native binding invocations (which retain
    // their raw context pointer) and webview_return() replies asynchronously.
    // Teardown therefore unbinds every producer and crosses a two-phase dispatch
    // barrier before freeing any binding context or webview engine. Per-reply
    // fences account replies during normal operation and make dispatch failure
    // fail closed.
    bool binding_callback_active = false;
    bool close_teardown_requested = false;
    bool bindings_unbound_for_teardown = false;
    // 0 = not started, 1 = phase one queued, 2 = phase two queued,
    // 3 = all pre-existing binding invocations and their replies are quiescent.
    u8 binding_quiescence_stage = 0;
    u32 binding_reply_dispatches_pending = 0;
    HashMap<String, Box<BindingContext_T>> binding_contexts;
    Vec<Box<BindingContext_T>> retired_binding_contexts;
    HashMap<String, SharedCallback<auto(const String &)->String>> json_binding_handlers;
    HashMap<String, Box<JsonBindingContext_T>> json_binding_contexts;
    Vec<Box<JsonBindingContext_T>> retired_json_binding_contexts;
    HashMap<String, Vec<u8>> pending_binary_buffers;
    u64 next_binary_buffer_id = 0;
    Box<_internal::DragBindCtx> content_drag_bind_ctx{nullptr};
    Box<_internal::DragBindCtx> titlebar_drag_bind_ctx{nullptr};
    Box<_internal::ChromeBindCtx> chrome_bind_ctx{nullptr};
    Vec<Box<_internal::DragBindCtx>> retired_drag_bind_contexts;
    Vec<Box<_internal::ChromeBindCtx>> retired_chrome_bind_contexts;
    PlatformWindowContext platform{};
    Vec<filesystem::Path> temp_files;
    // Absolute path of the SPA bundle directory served by the platform's app URI
    // scheme (Linux/WebKitGTK: the lavista-app scheme handler reads this to serve
    // files). Set by load_spa_bundle_into_webview before navigating.
    filesystem::Path spa_bundle_dir{};
    // Windows only: the SPA entry URL, navigated on the first update_window or
    // wait_for_events rather than inside create_window. WebView2 pumps messages while
    // create_window builds its controllers, so navigating there let the page run its
    // first scripts before the app had bound any functions. macOS and Linux already
    // load the page from the event loop, so they never set this.
    String pending_spa_url{};
  };

  /// Null if the window does not exist any more.
  [[nodiscard]] auto window_ptr(Window window) -> Window_T *;

  [[nodiscard]] inline auto is_open(Window window) -> bool
  {
    return window_ptr(window) != nullptr;
  }

  /// What a callback of the system or the webview gets as its argument, to find the window again. It is the number, not
  /// an address, so a callback that comes after the window is gone finds nothing.
  [[nodiscard]] inline auto window_to_argument(Window window) -> void *
  {
    static_assert(sizeof(void *) >= sizeof(u64), "the number of a window has to fit into a pointer");
    return reinterpret_cast<void *>(static_cast<std::uintptr_t>(window.id()));
  }

  [[nodiscard]] inline auto window_from_argument(const void *argument) -> Window
  {
    return Window(reinterpret_cast<std::uintptr_t>(argument));
  }

  namespace _internal
  {
    class BindingCallbackScope
    {
    public:
      explicit BindingCallbackScope(Window_T &state) : state_(state), was_active_(state.binding_callback_active)
      {
        state_.binding_callback_active = true;
      }

      ~BindingCallbackScope() { state_.binding_callback_active = was_active_; }

      BindingCallbackScope(const BindingCallbackScope &) = delete;
      auto operator=(const BindingCallbackScope &) -> BindingCallbackScope & = delete;

    private:
      Window_T &state_;
      bool was_active_;
    };

    inline auto invoke_before_close_callback(Window_T &state) -> void
    {
      // The callback may rebind itself or request synchronous teardown. Keep
      // its callable alive across rebinding and make destroy_window fail closed
      // until the native-close stack has unwound.
      const SharedCallback<auto()->void> callback = state.before_close_callback;
      if (callback)
      {
        const BindingCallbackScope callback_scope(state);
        callback();
      }
    }

    inline constexpr wchar_t SPA_VIRTUAL_HOST_NAME_W[] = L"lavista.bundle.invalid";
    inline constexpr char SPA_VIRTUAL_HOST_NAME[] = "lavista.bundle.invalid";

    // Linux/WebKitGTK: the SPA is served from a custom, secure, CORS-enabled URI
    // scheme so navigations can carry a ?query -- the file:// inline loader cannot.
    // Mirrors the WebView2 virtual host above. Origin is stable (lavista-app://bundle)
    // so the page's storage is preserved across re-navigations and relaunches.
    inline constexpr char SPA_APP_SCHEME[] = "lavista-app";
    inline constexpr char SPA_APP_HOST[] = "bundle";

    auto ensure_gtk_initialized() -> Result<void>;

    auto apply_webview2_default_background(webview_t w) -> void;
    auto apply_webview2_native_app_settings(webview_t w) -> void;
    auto apply_webview2_no_external_drop(webview_t w) -> void; // S5 C4-carry: inert chrome drops
    auto map_webview2_spa_virtual_host(webview_t w, const filesystem::Path &bundle_dir_abs) -> Result<void>;

    // D2 (win64): subscribe to ICoreWebView2::add_ProcessFailed on `w`'s content core webview so a
    // renderer/webview death is observed and mapped to a RendererDeathReason, then routed through
    // notify_renderer_death(window, ...). Attached from platform_apply_post_webview_setup alongside
    // apply_webview2_native_app_settings. `window` is the owning LaVista Window the death belongs to.
    auto attach_webview2_process_failed(webview_t w, Window window) -> void;

    // External file drop. The app registers a resolver that turns the host-read raw OS paths
    // (from ICoreWebView2File::get_Path) into a validated JSON payload (its own checks and
    // format); the WebView2 WebMessage handler dispatches that payload to the page. Uses std types so the boundary needs no au<->std conversion in
    // the embedder's resolution TU. Empty return = rejected/host-bug (nothing dispatched).
    using ExternalFileDropResolver =
        Function<auto(const std::string &window_id, unsigned x, unsigned y, const std::vector<std::wstring> &paths)
                     ->std::string>;
    auto set_external_drop_resolver(ExternalFileDropResolver resolver) -> void;

    // Shared tail of the external-drop path: run the registered resolver over the raw paths and
    // dispatch the resulting payload to `w`'s renderer as a lavista-external-drop CustomEvent.
    // Called by the WebView2 WebMessage handler (real drop) AND by inject_external_file_drop (test
    // adapter) so both exercise the identical resolve + dispatch. Returns the dispatched payload
    // JSON ("" when nothing was dispatched).
    auto resolve_and_dispatch_external_drop(webview_t w, unsigned x, unsigned y,
                                            const std::vector<std::wstring> &paths) -> std::string;

    // ---- Embedded SPA bundle (.lvpack) ------------------------------------
    // A parsed, in-memory index over an embedded bundle image (produced by
    // tools/lvpack.py, embedded via lavista_embed_bundle). The image bytes must
    // outlive the BundlePack (for the RCDATA path that is the module lifetime);
    // this holds pointers INTO them, it does not copy file data. Platform-
    // agnostic; see cpp/bundle_pack.cpp.
    struct BundlePackEntry
    {
      Span<const u8> AU_IN(static) data; // file bytes (not owned)
      StringView AU_IN(static) mime;     // UTF-8, NOT NUL-terminated
    };

    class BundlePack
    {
    public:
      // Parse a pack image. Validates magic/version and that every entry's
      // path/mime/data ranges lie within `image`. Errors on any inconsistency.
      static auto parse(Span<const u8> AU_IN(static) image) -> Result<BundlePack>;
      // Exact-case lookup on a forward-slash, percent-decoded, no-leading-slash
      // request path (e.g. "assets/index-BbizzebX.js"). nullptr if absent.
      [[nodiscard]] auto lookup(StringView path) const -> const BundlePackEntry *;
      [[nodiscard]] auto size() const -> usize { return entries_.size(); }

    private:
      HashMap<String, BundlePackEntry> entries_;
    };

    // Process-global embedded bundle, set by create_window when a window is
    // created with WindowCreateOptions::spa_bundle_pack. Popups and the
    // WebResourceRequested handler serve from it (mirrors g_spa_bundle_folder).
    // Null until a packed window is created.
    auto set_active_bundle_pack(BundlePack *pack) -> void;
    [[nodiscard]] auto active_bundle_pack() -> BundlePack *;

    // Platform-specific locator for the executable's embedded bundle image
    // (win64: RCDATA resource "LAVISTA_BUNDLE"; else: linked symbol / error).
    // Backs the public load_embedded_bundle().
    auto platform_load_embedded_bundle() -> Result<BundlePackView>;

    // Serve a packed window through the WebResourceRequested handler (Windows) —
    // the pack analogue of map_webview2_spa_virtual_host. The active pack
    // (active_bundle_pack) supplies the bytes.
    auto serve_webresource_from_pack(webview_t w) -> Result<void>;
    // Experimental: serve the SPA
    // origin from a WebResourceRequested handler instead of a folder mapping,
    // with the request-source-kinds filter so worker-initiated fetches are
    // intercepted too. Disk-backed at this stage — proves interception, not the
    // pack. Gated by env LAVISTA_WEBRESOURCE_INTERCEPT; folder mapping remains
    // the default path.
    auto setup_webresource_interception(webview_t w, const filesystem::Path &bundle_dir_abs) -> Result<void>;

    inline auto webview_error_to_result(webview_error_t err, const char *context) -> Result<void>
    {
      if (WEBVIEW_SUCCEEDED(err))
      {
        return {};
      }
      return fail("{} failed with webview error code {}", context, static_cast<int>(err));
    }

    enum class DialogKind : u8
    {
      OpenFile,
      OpenFolder,
      SaveFile,
    };

    /// Shows a dialog for one path. Every group is a list such as "png,jpg". Empty if the user cancelled.
    auto show_dialog(DialogKind kind, const Vec<String> &groups, const String &directory, const String &name)
        -> Result<Option<String>>;

    auto show_open_files_dialog(const Vec<String> &groups, const String &directory) -> Result<Option<Vec<String>>>;

    auto platform_get_displays() -> Result<Vec<DisplayInfo>>;

    /// Pointer position in virtual-desktop coordinates plus the display under it.
    auto platform_cursor_screen_point() -> Result<CursorScreenPoint>;

    /// Installed renderer runtime version (WebView2 on win64; empty on failure or unsupported platform).
    auto platform_webview_runtime_version() -> String;

    /// The OS colour-scheme preference (light/dark + high-contrast). Query half of the
    /// `ColorSchemeChanged` event: it MUST read the same OS source the platform's raise site
    /// watches, or an event and the value the host re-reads for it would disagree. win64
    /// registry `AppsUseLightTheme` + `SPI_GETHIGHCONTRAST`; linux the
    /// `org.freedesktop.appearance` settings portal (GtkSettings fallback); macOS
    /// `NSApp.effectiveAppearance` + `accessibilityDisplayShouldIncreaseContrast`. Returns the
    /// safe "light, no high contrast" default where the source is unreachable; never fails.
    auto platform_query_color_scheme() -> ColorScheme;

    /// This platform's stable SPA origin, as the prefix the shared navigation policy
    /// (`nav_policy::Context::spa_origin_prefix`) matches a navigation URL against:
    /// win64 "https://lavista.bundle.invalid", linux "lavista-app://" (scheme; host
    /// follows), macOS "http://127.0.0.1:<spa_port>" (the live loopback SPA-server
    /// origin). Empty on the fallback platform. Every engine hook and
    /// the QA verdict binding build their `nav_policy::Context` from this one accessor.
    auto platform_spa_origin_prefix() -> String;

    /// Per-platform capability answer backing the public LaVista::supports(). Each platform TU
    /// states its own honest values (the fallback TU answers false to everything). Compile-time
    /// except the runtime-gated cases (linux WindowRaise reads the live X11/Wayland backend).
    auto platform_supports(Capability capability) -> bool;

    auto platform_create_window(Window_T &state, i32 width, i32 height, i32 window_x, i32 window_y, bool start_maximized,
                                bool start_hidden, const String &title, const String &icon_path) -> Result<void>;

    auto platform_show_window(Window window) -> Result<void>;

    auto platform_hide_window(Window window) -> Result<void>;

    auto platform_focus_window_content(Window window) -> Result<void>;

    auto platform_get_window_placement(Window window) -> Result<WindowPlacement>;

    auto platform_apply_post_webview_setup(Window_T &state, i32 width, i32 height) -> Result<void>;

    auto platform_prepare_content_webview_destroy(Window window) -> void;

    /// Irreversibly detach a condemned window's renderer engine(s) so no later teardown
    /// step can block waiting on them. The close-handshake watchdog calls this the moment
    /// it force-completes a close: the renderer has already proven unresponsive, and on
    /// win64 the vendored webview's unbind path otherwise pumps a nested message loop
    /// waiting for an AddScriptToExecuteOnDocumentCreated completion the wedged renderer
    /// never delivers -- parking the host run loop forever. A closed WebView2 controller
    /// makes those calls fail fast instead. No-op on platforms whose user-script APIs are
    /// synchronous (GTK, WebKit) and on the fallback display.
    auto platform_detach_renderer_for_forced_teardown(Window window) -> void;

    auto platform_restore_content_webview_after_failed_destroy(Window window) -> void;

    auto platform_destroy_native(Window window) -> void;

    auto platform_pump_events(Window window) -> bool;

    auto platform_wait_events(Window window, u32 timeout_ms) -> void;

    /// The platform's stable integer window id, or 0 when this platform/backend
    /// has none (Wayland, headless). Windows returns the HWND; X11 returns the XID.
    auto platform_native_window_id(Window window) -> u64;

    /// Whether the window holds input focus. Windows: foreground HWND match.
    /// X11: the window's GDK surface is on the ancestor chain of the X focus.
    auto platform_window_has_input_focus(Window window) -> bool;

    auto platform_sync_window_frame_from_native(Window window) -> void;

    auto platform_set_window_position(Window window, i32 x, i32 y) -> Result<void>;

    auto platform_set_window_size(Window window, i32 width, i32 height) -> Result<void>;

    auto platform_start_window_drag(Window window) -> void;

    auto platform_minimize_window(Window window) -> void;
    auto platform_toggle_maximize_window(Window window) -> void;
    auto platform_window_is_maximized(Window window) -> bool;
    auto platform_maximize_window(Window window) -> void;
    auto platform_unmaximize_window(Window window) -> void;
    auto platform_move_window_top(Window window) -> void;
    auto platform_window_is_fullscreen(Window window) -> bool;
    auto platform_set_fullscreen(Window window, bool fullscreen) -> Result<void>;

    // S5 3C: platform layers call this on native transitions (wndproc messages, fullscreen op);
    // forwards to the embedder listener registered via LaVista::set_window_event_listener.
    // `kind` uses the public enum's underlying value to keep the partition decoupled from the
    // primary interface (0=StateChanged 1=DisplayChanged 2=Resumed 3=ColorSchemeChanged).
    auto notify_window_state_event(Window window, u8 kind) -> void;
    auto set_window_event_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void;

    // D2: platform layers call this when they OBSERVE the renderer/webview content process die
    // (WebView2 ProcessFailed / WebKitGTK web-process-terminated); forwards to the embedder listener
    // registered via LaVista::set_renderer_death_listener. `reason` carries the public
    // RendererDeathReason underlying value (0=Crashed 1=KilledByOom 2=Unresponsive). Peer of the
    // window-state event plumbing above: stored per platform TU, only the platform that raises the
    // signal calls notify, but the setter must link everywhere.
    auto notify_renderer_death(Window window, u8 reason) -> void;
    auto set_renderer_death_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void;

    auto platform_close_window(Window window) -> void;

    // OS clipboard access, exposed to the SPA through the `LaVista_WriteClipboard` /
    // `LaVista_ReadClipboard` window bindings. `utf8` is plain UTF-8; `out_utf8` receives
    // UTF-8. Platforms without an implementation return an error, and the SPA-side clipboard
    // service falls back to the browser clipboard API.
    auto platform_write_clipboard_text(Window window, StringView utf8) -> Result<void>;
    auto platform_read_clipboard_text(Window window, String &out_utf8) -> Result<void>;

    // Shell-integration op family. Uniform native OS-shell verbs,
    // all `universal` (every platform implements them for real): reveal a path in the desktop
    // file manager with the item selected, open a target (URL/file) with its OS default
    // handler, and move a path to the OS trash. They run in the process that owns the window
    // (the file-manager/handler window otherwise loses the foreground-activation race). `Result<void>` with an honest failure message where the OS refuses
    // (no file manager / no handler / trash refused), so the caller gets a real error
    // instead of a silent success.
    //   win64: `explorer /select` · `ShellExecuteW` · `SHFileOperationW(FO_DELETE|ALLOWUNDO)`.
    //   macOS: `open -R` · `open` · `-[NSFileManager trashItemAtURL:]` (Cocoa leaf in
    //          window_platform_macos.mm).
    //   linux: `org.freedesktop.FileManager1.ShowItems` (dbus-send) · `xdg-open` · `gio trash`.
    auto platform_reveal_path_in_file_manager(const String &path) -> Result<void>;
    auto platform_open_external_target(const String &target) -> Result<void>;
    auto platform_move_to_trash(const String &path) -> Result<void>;

    // Stage on-disk paths (newline-separated, absolute) as the payload of the NEXT native
    // drag the webview starts, so dragging out of the window copies real files instead of
    // dropping a text file containing the path. Exposed to the SPA through the
    // `LaVista_StageFileDrag` window binding, which the drag-start handler calls.
    //
    // macOS: replaces the next WebKit dragging session's items with real file URLs (WebKit
    // will not synthesise a file URL from a page-initiated drag). win64: records the first
    // regular file for the __lavista_drag__ WebResourceRequested route -- WebView2 promotes
    // Chromium's DownloadURL DataTransfer type into a real OLE file drop source, but refuses
    // to fetch its file:// URLs from the https SPA origin, so the SPA points DownloadURL back
    // at the vhost and the handler serves the staged file.
    //
    // linux: the page-initiated drag reaches the desktop only through
    // `text/uri-list`, and no single effectAllowed serves both the desktop (which picks MOVE
    // on a same-filesystem drop) and in-app drops -- so the SPA must hand the OS a URI that is
    // NOT the user's file. This op COPIES each named path into a per-drag temp directory
    // (`<base>/lavista-dragout-<nonce>/<i>/<basename>`, built in an `<i>.tmp` sibling then renamed
    // so the URI target only appears complete) and the SPA points `text/uri-list` there; a
    // desktop MOVE then relocates only the disposable copy. Copy, not hardlink: an app that saves
    // in place (truncate, same inode) would silently rewrite a hardlink on a later save -- and a drag-out is a snapshot, not a live alias. Directories and cross-filesystem
    // sources copy the same way (dirs cannot hardlink at all). The temp entry outlives the
    // async receiver, so its lifecycle is a reaper (see platform_drag_stage_dir), never
    // delete-on-dragend. Payload is `nonce\n<path>\n<path>...`; the nonce is the SPA-supplied
    // per-drag directory key so the SPA can name the same file:// URIs synchronously in
    // dragstart (there is no synchronous JS->host bridge on WebKitGTK to return them).
    //
    // Returns the staged on-disk absolute paths (newline-separated) on success.
    // win64/mac need no temp staging, so they RETURN THEIR INPUT
    // UNCHANGED (the payload echoed); only linux's return differs from its input.
    auto platform_stage_file_drag(Window window, StringView paths_utf8) -> Result<String>;

    // Return the base directory under which platform_stage_file_drag stages per-drag temp
    // copies (`<base>/lavista-dragout-<nonce>/...`), and sweep any stale `lavista-dragout-*` left
    // by a previous session while here (age-based reaper -- the temp entries must outlive an
    // async, possibly out-of-process receiver, so they are never deleted on dragend). The SPA
    // queries this ONCE at startup through the `LaVista_DragStageBaseDir` binding and caches
    // it, so it can name the staged file:// URIs synchronously during a later dragstart.
    // linux only; win64/mac/fallback fail loudly (they stage into the native drag directly and
    // have no SPA-visible temp lane). See docs/CONTRACT.md 2.7.
    auto platform_drag_stage_dir() -> Result<String>;

    // Start a REAL OS drag source for `paths_utf8` (newline-separated, absolute), so a drop
    // onto the desktop/Explorer copies the items themselves -- including DIRECTORIES and
    // MULTI-selections, neither of which Chromium's single-file `DownloadURL` transfer type
    // can express (see platform_stage_file_drag above). The SPA cancels its own dragstart
    // and calls this instead through the `LaVista_BeginFileDrag` window binding.
    //
    // win64: publishes an IDataObject carrying CF_HDROP plus CFSTR_PREFERREDDROPEFFECT =
    // DROPEFFECT_COPY and runs DoDragDrop on the host UI thread. The call itself only
    // records the payload and posts a message: DoDragDrop is a nested modal pump, and
    // running one inside a WebView2 event callback deadlocks the UI thread (the popup-close
    // freeze, LaVista 291fa2e). Other platforms: no-op -- macOS drags folders and
    // multi-selections through platform_stage_file_drag already, and linux has no drag
    // source lane. Returns an error when nothing draggable was named, so the SPA can let
    // Chromium's own drag proceed.
    auto platform_begin_file_drag(Window window, StringView paths_utf8) -> Result<void>;

    // Intercept WebView2 "new window" requests (window.open / target=_blank) so they never open
    // a bare popup webview. http/https/mailto links are handed to the OS default browser; every
    // other URI is forwarded to the SPA via a `lavista-open-uri` DOM event so the page
    // can handle it. No-op on platforms without WebView2.
    auto platform_install_new_window_handler(Window window) -> void;

    // Tints the native window frame/border so it follows the page's theme: `dark` switches the
    // OS frame between its light/dark variants (Win10 2004+), `border_rgb` sets the exact border
    // colour where supported (Win11). No-op on platforms without a themable native frame.
    auto platform_apply_window_frame_theme(Window window, bool dark, u32 border_rgb) -> void;

    // Applies the most recent frame theme (recorded by platform_apply_window_frame_theme)
    // to a raw native window handle — used for WebView2 popup windows, which are not
    // LaVista Windows but should match the app's frame/caption colours. No-op until a
    // theme has been pushed. `hwnd_raw` is a Win32 HWND on win64.
    auto platform_apply_frame_theme_to_native_handle(void *hwnd_raw) -> void;

    // Records the main window's title-bar theme class and icon path so WebView2 popup
    // windows can build an identical host title bar. No-op on platforms
    // without popup title bars.
    auto platform_set_popup_titlebar_defaults(const String &theme, const String &icon_path) -> void;

    // Records the last title-bar theme colours pushed to the main window (so a newly created
    // popup title bar paints the current theme on first frame) AND recolours every already-open
    // popup title bar live. No-op where unsupported.
    auto platform_sync_popup_titlebar_theme(const String &background, const String &foreground,
                                            const String &border) -> void;

    auto platform_create_titlebar_webview(Window window) -> Result<void>;
    auto platform_destroy_titlebar_webview(Window window) -> Result<void>;
    auto platform_layout_webviews(Window window) -> void;

    auto load_spa_bundle_into_webview(Window window, webview_t w, const filesystem::Path &index_html,
                                      const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>;

    // ---- page_html.cpp ----------------------------------------------------

    struct TitlebarLook
    {
      String title;
      String theme;            // "glass" (also for an empty or unknown name), "neon", "minimal" or "flat".
      bool menu_button = true; // Popups have no application menu.
      String background;       // CSS colors. Empty keeps the color of the theme.
      String text;
      String border;
    };

    struct RgbaImage
    {
      Vec<u8> pixels; // width * height * 4 bytes.
      i32 width = 0;
      i32 height = 0;
    };

    [[nodiscard]] auto escape_html(StringView text) -> String;

    [[nodiscard]] auto percent_encode_path(StringView path) -> String;

    /// The path is absolute, in UTF-8, and has forward slashes.
    [[nodiscard]] auto file_url_of(StringView absolute_path) -> String;

    /// Makes a page that expects to be at the root of a server work below `base_url`.
    [[nodiscard]] auto rewrite_spa_html(const String &html, StringView base_url) -> String;

    [[nodiscard]] auto image_mime_of(StringView path) -> StringView AU_IN(static);

    [[nodiscard]] auto base64_encode(StringView data) -> String;

    [[nodiscard]] auto titlebar_html(const TitlebarLook &look, StringView icon, StringView icon_mime) -> String;

    /// Empty if either size is.
    [[nodiscard]] auto resize_nearest(const RgbaImage &image, i32 width, i32 height) -> RgbaImage;

    // ---- page_scripts.cpp -------------------------------------------------

    /// See json_escape_for_string_literal.
    [[nodiscard]] auto json_string(StringView raw) -> String;

    /// The HTML as it is if it is a whole document, and else a document with it as the body.
    [[nodiscard]] auto titlebar_page(const String &html) -> String;

    /// Sends what the page writes to its console to __lavista_console_sink.
    [[nodiscard]] auto console_forward_script() -> String;

    /// Drags the window by a part of the page. Running it again only changes the part.
    [[nodiscard]] auto drag_script(const WindowDragStripOptions &options) -> String;
    [[nodiscard]] auto drag_region_script(const WindowDragStripOptions &options) -> String;

    [[nodiscard]] auto titlebar_theme_script(StringView background, StringView text, StringView border) -> String;
    [[nodiscard]] auto titlebar_title_script(StringView title) -> String;

    /// The detail is JSON that the app vouches for. Empty is null.
    [[nodiscard]] auto dispatch_event_script(StringView name, StringView detail_json) -> String;

    /// "#rgb", "#rrggbb", "#rrggbbaa", "rgb()" or "rgba()", as 0xRRGGBB.
    [[nodiscard]] auto parse_css_color(StringView css) -> Option<u32>;
    [[nodiscard]] auto is_dark_color(u32 rgb) -> bool;

    [[nodiscard]] auto percent_decode(StringView text) -> String;

    /// The first string of a request such as ["a%20b"], decoded. The page encodes it, so it has no quotes inside.
    [[nodiscard]] auto first_string_argument(StringView request) -> String;

    /// Extensions and scripts can log anything, and the log is kept. So this cuts long messages, and hides the values
    /// of keys that look like credentials. It is a second line of defence: it cannot know every secret.
    [[nodiscard]] auto redact_secrets(StringView message) -> String;

    enum class ConsoleLevel : u8
    {
      Info,
      Warning,
      Error,
    };

    struct ConsoleLine
    {
      ConsoleLevel level = ConsoleLevel::Info;
      String text; // Without secrets.
    };

    [[nodiscard]] auto parse_console_line(StringView request) -> ConsoleLine;

    // ---- page_server.cpp --------------------------------------------------

    struct PageRequest
    {
      u16 status = 400; // 200 if the path is worth looking for.
      bool head_only = false;
      String path; // Decoded, without the first slash. It can still have "..".
    };

    /// `head` is all until the empty line. `host` is the only name that this server answers to, with its port.
    [[nodiscard]] auto parse_page_request(StringView head, StringView host) -> PageRequest;
    [[nodiscard]] auto page_response_head(u16 status, StringView content_type, u64 content_length) -> String;
    [[nodiscard]] auto content_type_of(StringView path) -> StringView AU_IN(static);

    // ---- page_files.cpp ---------------------------------------------------

    /// With forward slashes.
    [[nodiscard]] auto utf8_of(const filesystem::Path &path) -> String;

    // Writes html_document to a temp file and navigates `w` to it. When `window` is non-null the
    // temp path is tracked in Window_T::temp_files for cleanup on window destroy. Popups are not
    // Window_T, so they pass `!is_open(window)` and receive the temp path via `out_temp_path`
    // (when non-null) to delete it themselves on WM_DESTROY.
    auto load_inline_html_into_webview(Window window, webview_t w, const String &html_document,
                                       filesystem::Path *out_temp_path = nullptr) -> Result<void>;

    auto build_default_titlebar_html(const TitlebarLook &look, const String &icon_path) -> Result<String>;

    auto load_image_rgba_from_file(const String &path) -> Result<RgbaImage>;

    auto platform_post_binary_data(Window window, const Span<const u8> &buffer) -> Result<String>;
  } // namespace _internal

  namespace utils
  {
    auto load_spa_bundle_file_scheme(Window window, webview_t w, const filesystem::Path &index_html,
                                     const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>;
  } // namespace utils
} // namespace LaVista
/** @endcond */
