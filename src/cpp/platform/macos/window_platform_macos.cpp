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

#include <functional> // S5 window-event listener

#include <algorithm> // popup registry erase
#include <chrono>
#include <cstdint> // external-drop window-id formatting
#include <cstdio>  // popup styleMask hex formatting
#include <cstdlib>
#include <filesystem>   // popup titlebar temp-file cleanup
#include <string>       // external-drop payload/JS assembly
#include <system_error> // popup titlebar temp-file cleanup
#include <utility>
#include <vector>       // external-drop path list

#include <sys/types.h> // pid_t (shell-integration op family: fork/exec of `open`)
#include <sys/wait.h>  // waitpid
#include <unistd.h>    // fork / execl / _exit

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include "window_platform_macos.hpp"

module lavista.internal;

namespace LaVista::_internal
{
  namespace
  {
    auto native_window(Window window) -> void *
    {
      return window == nullptr ? nullptr : window_ptr(window)->platform.native_window;
    }

    auto request_window_close(Window_T *state) -> void
    {
      if (state == nullptr)
      {
        return;
      }
      if (state->before_close_callback_bound && !state->close_confirmed)
      {
        if (!state->close_requested)
        {
          state->close_requested = true;
          state->close_requested_at = std::chrono::steady_clock::now();
          invoke_before_close_callback(*state);
        }
        return;
      }
      state->close_confirmed = true;
      state->close_teardown_requested = true;
    }
  }

  extern "C" bool lavista_macos_window_should_close(void *window_state)
  {
    auto *const state = static_cast<Window_T *>(window_state);
    if (state == nullptr)
    {
      return true;
    }
    request_window_close(state);
    return false; // LaVista destroys the NSWindow only after binding quiescence.
  }

  auto platform_cursor_screen_point() -> Result<CursorScreenPoint>
  {
    int cursor_x = 0;
    int cursor_y = 0;
    if (!lavista_macos_cursor_position(&cursor_x, &cursor_y))
    {
      return fail("lavista_macos_cursor_position failed");
    }
    CursorScreenPoint out{};
    out.x = static_cast<i32>(cursor_x);
    out.y = static_cast<i32>(cursor_y);

    // The display under the pointer, so a caller can clamp a new window onto it.
    if (auto displays = platform_get_displays(); displays.is_ok())
    {
      const Vec<DisplayInfo> &all = displays.unwrap();
      for (const DisplayInfo &candidate : all)
      {
        if (out.x >= candidate.x && out.x < candidate.x + candidate.width &&
            out.y >= candidate.y && out.y < candidate.y + candidate.height)
        {
          out.display = candidate;
          return out;
        }
      }
      if (!all.empty())
      {
        out.display = all.front();
      }
    }
    return out;
  }

  auto platform_get_displays() -> Result<Vec<DisplayInfo>>
  {
    lavista_macos_initialize_app();
    Vec<DisplayInfo> displays;
    const int count = lavista_macos_display_count();
    displays.reserve(count > 0 ? static_cast<usize>(count) : 0);
    for (int i = 0; i < count; ++i)
    {
      DisplayInfo display{};
      if (lavista_macos_display_at(i, &display.x, &display.y, &display.width, &display.height))
      {
        display.index = static_cast<i32>(displays.size());
        displays.push_back(display);
      }
    }
    return displays;
  }

  auto platform_create_window(Window_T &state, i32 width, i32 height, i32 window_x, i32 window_y, bool,
                              bool start_hidden, const String &title, const String &icon_path) -> Result<void>
  {
    lavista_macos_initialize_app();
    state.webview = webview_create(0, nullptr);
    if (state.webview == nullptr)
    {
      return fail("webview_create() failed");
    }
    state.platform.native_window =
        webview_get_native_handle(state.webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WINDOW);
    state.platform.content_view =
        webview_get_native_handle(state.webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET);
    if (state.platform.native_window == nullptr || state.platform.content_view == nullptr)
    {
      (void)webview_destroy(state.webview);
      state.webview = nullptr;
      return fail("webview returned incomplete Cocoa native handles");
    }
    state.platform.native_container = lavista_macos_configure_window(
        state.platform.native_window, &state, window_x, window_y, width, height, start_hidden, title.c_str(),
        icon_path.c_str());
    if (state.platform.native_container == nullptr)
    {
      (void)webview_destroy(state.webview);
      state.webview = nullptr;
      return fail("Failed to create the Cocoa webview container");
    }
    return {};
  }

  auto platform_apply_post_webview_setup(Window_T &state, i32 width, i32 height) -> Result<void>
  {
    lavista_macos_set_window_frame(state.platform.native_window, state.x, state.y, width, height, false, true);
    // Structural peer of the win64 arm, which calls apply_webview2_native_app_settings
    // here. Without it the engine's own browser UI leaked through -- most visibly as
    // WebKit's context menu stacking on top of the SPA's own.
    lavista_macos_apply_native_app_settings(state.platform.content_view);
    // S4 3B: the host owns the external OS file drop on this content view (COPY-only, in-app
    // drags declined) -- see lavista_macos_install_external_drop_capture.
    lavista_macos_install_external_drop_capture(state.platform.content_view);
    // ...and the synchronous drag-OUT staging channel, which replaces the racy JS binding hop.
    lavista_macos_install_sync_drag_stage(state.platform.content_view);
    lavista_macos_install_os_event_sources(state.platform.native_window, state.platform.content_view, &state);
    platform_layout_webviews(static_cast<Window>(&state));
    return {};
  }

  auto platform_show_window(Window window) -> Result<void>
  {
    lavista_macos_show_window(native_window(window));
    return {};
  }

  auto platform_hide_window(Window window) -> Result<void>
  {
    lavista_macos_hide_window(native_window(window));
    return {};
  }

  auto platform_focus_window_content(Window window) -> Result<void>
  {
    auto *const state = window_ptr(window);
    if (!lavista_macos_focus_content(state->platform.native_window, state->platform.content_view))
    {
      return fail("The content webview refused keyboard focus");
    }
    return {};
  }

  auto platform_prepare_content_webview_destroy(Window window) -> void
  {
    if (window != nullptr)
    {
      auto *state = window_ptr(window);
      lavista_macos_prepare_content_webview_destroy(state->platform.native_window, state->platform.content_view);
    }
  }

  auto platform_restore_content_webview_after_failed_destroy(Window window) -> void
  {
    platform_layout_webviews(window);
  }

  // WKWebView's user-script API is synchronous, so binding quiescence cannot block on a
  // wedged renderer here; nothing to detach ahead of a watchdog-forced teardown.
  auto platform_detach_renderer_for_forced_teardown(Window) -> void {}

  auto platform_destroy_native(Window window) -> void
  {
    if (window != nullptr)
    {
      window_ptr(window)->platform = {};
    }
  }

  auto platform_pump_events(Window window) -> bool
  {
    return window != nullptr && window_ptr(window)->platform.native_window != nullptr && lavista_macos_pump_event();
  }
  auto platform_native_window_id(Window window) -> u64
  {
    // NSWindow.windowNumber is the Cocoa peer of the HWND and the X11 XID: a
    // process-independent integer naming this window's window device, stable for
    // the window's lifetime. It is <= 0 (reported here as 0) until the window has
    // a device, i.e. before it is first ordered in.
    void *const native = native_window(window);
    return native == nullptr ? 0u : static_cast<u64>(lavista_macos_window_number(native));
  }

  auto platform_window_has_input_focus(Window window) -> bool
  {
    void *const native = native_window(window);
    return native != nullptr && lavista_macos_window_is_key(native);
  }

  auto platform_supports(Capability capability) -> bool
  {
    switch (capability)
    {
    case Capability::FileDragOut:         return true;  // staged NSPasteboard file URLs (folders + multi-select)
    case Capability::BinaryPostTransport: return false; // WKWebViewConfiguration immutable post-creation; fails loudly
    case Capability::PerWindowFrameTheme: return true;  // NSWindow.appearance (Aqua / DarkAqua) is per-window
    case Capability::OsColorSchemeEvents: return true;  // NSApp.effectiveAppearance query + KVO/accessibility-options raise
    case Capability::OsResumeEvents:      return true;  // NSWorkspaceDidWakeNotification
    case Capability::WindowRaise:         return true;  // orderFront/makeKeyAndOrderFront always honoured
    case Capability::EmbeddedBundle:      return false; // SPA served from files inside the .app, not an embedded image
    case Capability::InputFocusQuery:     return true;  // NSWindow.isKeyWindow
    }
    return false;
  }
  auto platform_wait_events(Window, u32 timeout_ms) -> void { lavista_macos_wait_event(timeout_ms); }

  auto platform_sync_window_frame_from_native(Window window) -> void
  {
    if (window == nullptr)
    {
      return;
    }
    int x = 0, y = 0, width = 0, height = 0;
    bool maximized = false;
    if (lavista_macos_window_frame(native_window(window), &x, &y, &width, &height, &maximized) && !maximized)
    {
      auto *state = window_ptr(window);
      state->x = x;
      state->y = y;
      state->width = width;
      state->height = height;
    }
  }

  auto platform_get_window_placement(Window window) -> Result<WindowPlacement>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    platform_sync_window_frame_from_native(window);
    WindowPlacement placement{};
    placement.x = window_ptr(window)->x;
    placement.y = window_ptr(window)->y;
    placement.width = window_ptr(window)->width;
    placement.height = window_ptr(window)->height;
    placement.maximized = lavista_macos_window_is_maximized(native_window(window));
    return placement;
  }

  auto platform_set_window_position(Window window, i32 x, i32 y) -> Result<void>
  {
    lavista_macos_set_window_frame(native_window(window), x, y, 0, 0, true, false);
    return {};
  }

  auto platform_set_window_size(Window window, i32 width, i32 height) -> Result<void>
  {
    lavista_macos_set_window_frame(native_window(window), 0, 0, width, height, false, true);
    platform_layout_webviews(window);
    return {};
  }

  auto platform_start_window_drag(Window window) -> void { lavista_macos_start_window_drag(native_window(window)); }
  auto platform_minimize_window(Window window) -> void { lavista_macos_minimize_window(native_window(window)); }
  auto notify_window_state_event(Window window, u8 kind) -> void;

  auto platform_toggle_maximize_window(Window window) -> void
  {
    lavista_macos_toggle_maximize_window(native_window(window));
    notify_window_state_event(window, 0 /* StateChanged */);
  }
  auto platform_window_is_maximized(Window window) -> bool
  {
    return lavista_macos_window_is_maximized(native_window(window));
  }

  // S5 3C window-state ops. The maximize half runs through Cocoa's `zoom:` and
  // the fullscreen half through `toggleFullScreen:` -- two independent AppKit
  // states, not one Win32-style spectrum. See window_platform_macos.hpp for the
  // distinction; the practical consequence is that a zoomed window stops at the
  // screen's usable frame while a fullscreen one owns the whole display, which
  // is the discriminator the window-state gate asserts.
  auto platform_maximize_window(Window window) -> void
  {
    if (!platform_window_is_maximized(window)) { platform_toggle_maximize_window(window); }
  }
  auto platform_unmaximize_window(Window window) -> void
  {
    lavista_macos_unmaximize_window(native_window(window));
    notify_window_state_event(window, 0 /* StateChanged */);
  }
  auto platform_move_window_top(Window window) -> void { lavista_macos_move_window_top(native_window(window)); }
  auto platform_window_is_fullscreen(Window window) -> bool
  {
    return lavista_macos_window_is_fullscreen(native_window(window));
  }
  auto platform_set_fullscreen(Window window, bool fullscreen) -> Result<void>
  {
    if (!lavista_macos_set_fullscreen(native_window(window), fullscreen))
    {
      // Reported rather than swallowed: AppKit refuses the transition for a
      // window that has no window device yet, and the bounded wait inside
      // lavista_macos_set_fullscreen expires if the Space transition never
      // completes. Either way the postcondition does not hold, and saying so is
      // the only answer that keeps a gate result meaningful.
      return fail("the window did not reach the requested fullscreen state");
    }
    platform_layout_webviews(window); // re-fit content + titlebar webviews to the new content area
    notify_window_state_event(window, 0 /* StateChanged: fullscreen transition */);
    return {};
  }

  // S5 3C native window/OS event notification (listener stored per platform TU; only the
  // platform that raises events calls notify, but the setter must link everywhere).
  namespace
  {
    std::function<void(Window, u8)> g_window_event_listener;
  }
  auto set_window_event_listener_internal(std::function<void(Window, u8)> listener) -> void
  {
    g_window_event_listener = std::move(listener);
  }
  auto notify_window_state_event(Window window, u8 kind) -> void
  {
    if (g_window_event_listener && window != nullptr)
    {
      g_window_event_listener(window, kind);
    }
  }

  // D2 renderer/webview death notification. The darwin arm wires no death signal this sprint
  // (WKWebView's webViewWebContentProcessDidTerminate: is a later item); the storage + setter exist
  // so LaVista::set_renderer_death_listener links on macOS. Peer of the window-event plumbing above.
  namespace
  {
    std::function<void(Window, u8)> g_renderer_death_listener;
  }
  auto set_renderer_death_listener_internal(std::function<void(Window, u8)> listener) -> void
  {
    g_renderer_death_listener = std::move(listener);
  }
  auto notify_renderer_death(Window window, u8 reason) -> void
  {
    if (g_renderer_death_listener && window != nullptr)
    {
      g_renderer_death_listener(window, reason);
    }
  }

  // The ObjC++ delegate proxy's activation callbacks land here -- `extern "C"`
  // so the .mm can call it by plain C name, the same arrangement
  // `lavista_macos_window_should_close` above already uses. `window_state` is
  // the `Window` the proxy was constructed with. This is the peer of win64's
  // WM_ACTIVATE arm; the maximize and fullscreen transitions notify from their
  // own ops, because the window's standard buttons are hidden and there is no
  // user-driven path into those states to miss.
  extern "C" void lavista_macos_window_state_changed(void *window_state)
  {
    notify_window_state_event(static_cast<Window>(window_state), 0 /* StateChanged (focus) */);
  }

  // Monitor topology or resolution changed. Peer of the win64 WM_DISPLAYCHANGE arm.
  extern "C" void lavista_macos_display_changed(void *window_state)
  {
    notify_window_state_event(static_cast<Window>(window_state), 1 /* DisplayChanged */);
  }

  // Woken from sleep. Peer of the win64 WM_POWERBROADCAST/PBT_APMRESUMEAUTOMATIC arm.
  extern "C" void lavista_macos_system_resumed(void *window_state)
  {
    notify_window_state_event(static_cast<Window>(window_state), 2 /* Resumed */);
  }

  // The OS colour-scheme preference moved (contract Phase 3b). Peer of the win64
  // WM_SETTINGCHANGE "ImmersiveColorSet" arm and the linux portal SettingChanged. The .mm
  // observer (KVO on NSApp.effectiveAppearance + the accessibility-display-options
  // notification) calls this; the host re-queries the whole scheme via
  // platform_query_color_scheme, which reads the very sources this observes.
  extern "C" void lavista_macos_color_scheme_changed(void *window_state)
  {
    notify_window_state_event(static_cast<Window>(window_state), 3 /* ColorSchemeChanged */);
  }

  // Defined in window_platform_macos.mm (ObjC++). Reads NSApp.effectiveAppearance (dark) and
  // NSWorkspace.accessibilityDisplayShouldIncreaseContrast (high-contrast) -- the query half,
  // the same state the observer above watches so query and event agree.
  extern "C" void lavista_macos_query_color_scheme(bool *out_dark, bool *out_high_contrast);

  auto platform_query_color_scheme() -> ColorScheme
  {
    ColorScheme scheme{};
    lavista_macos_query_color_scheme(&scheme.dark, &scheme.high_contrast);
    return scheme;
  }

  // ---- Shell-integration op family (contract Phase 3b) ------------------------------------
  // Moved verbatim below the seam from Axiom src/cpp/main.cpp's host `#elif __APPLE__` block:
  // the darwin shell verbs the host used to carry, now the macOS arm of the universal family.
  // reveal/open are plain `/usr/bin/open` fork-and-forget (no Cocoa, so they live in this C++
  // module TU); the trash op needs -[NSFileManager trashItemAtURL:] and forwards to the ObjC++
  // leaf window_platform_macos.mm (lavista_macos_move_to_trash), the peer of the win64 registry
  // read forwarding to lavista_macos_query_color_scheme above. bool -> Result<void>.
  //
  // Defined in window_platform_macos.mm. Returns true iff the item reached the Trash.
  extern "C" bool lavista_macos_move_to_trash(const char *path);

  auto platform_reveal_path_in_file_manager(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail("reveal-in-file-manager: empty path");
    }
    // `open -R` asks Finder to reveal and select the item.
    const pid_t pid = fork();
    if (pid == 0)
    {
      execl("/usr/bin/open", "open", "-R", path.c_str(), static_cast<char *>(nullptr));
      _exit(127);
    }
    if (pid <= 0)
    {
      return fail("reveal-in-file-manager: could not fork to invoke `open -R`");
    }
    int status = 0;
    if (waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0)
    {
      return {};
    }
    return fail("reveal-in-file-manager: Finder could not reveal the item");
  }

  auto platform_open_external_target(const String &target) -> Result<void>
  {
    if (target.empty())
    {
      return fail("open-external: empty target");
    }
    // `open <target>` hands a URL / file to its OS default handler (foreground app).
    const pid_t pid = fork();
    if (pid == 0)
    {
      execl("/usr/bin/open", "open", target.c_str(), static_cast<char *>(nullptr));
      _exit(127);
    }
    if (pid <= 0)
    {
      return fail("open-external: could not fork to invoke `open`");
    }
    int status = 0;
    if (waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0)
    {
      return {};
    }
    return fail("open-external: no OS default handler accepted the target");
  }

  auto platform_move_to_trash(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail("move-to-trash: empty path");
    }
    // NSFileManager trashItemAtURL: is the only undo-able, Trash-spec-correct route on macOS
    // (and it handles the non-boot-volume /Volumes/*/.Trashes case). It is in-process and
    // synchronous, unlike reveal/open, because the caller reports its result back to the
    // renderer -- see the header of window_platform_macos.mm for why the osascript route hung.
    if (lavista_macos_move_to_trash(path.c_str()))
    {
      return {};
    }
    return fail("move-to-trash: the Trash operation was refused");
  }

  /* The WKWebView content process died (parity Finding 1).
   *
   * Until now darwin never raised this at all, so a crashed renderer produced a dead
   * window with no crash-watcher report and no D2 recovery -- the one gap in this census
   * that loses information a user would need to report a crash. WKWebView gives no reason
   * with the termination, so it maps to the same generic "Crashed" win64 and linux use for
   * an unexplained death rather than inventing a distinction the API does not make.
   */
  extern "C" void lavista_macos_renderer_died(void *window_state)
  {
    notify_renderer_death(static_cast<Window>(window_state), 0 /* Crashed */);
  }
  auto platform_close_window(Window window) -> void
  {
    request_window_close(window == nullptr ? nullptr : window_ptr(window));
  }
  auto platform_apply_window_frame_theme(Window window, bool dark, u32 border_rgb) -> void
  {
    lavista_macos_apply_theme(native_window(window), dark, border_rgb);
  }
  auto platform_apply_frame_theme_to_native_handle(void *) -> void {}

  // ---- Popup (auxiliary window.open) title bars -------------------------------------
  //
  // The darwin peer of win64's popup title-bar machinery (webview_management_win64.cpp,
  // create_popup_titlebar and platform_set_popup_titlebar_* there). Popups are created
  // by the WKUIDelegate in window_platform_macos.mm, which calls
  // lavista_macos_popup_init_titlebar once the native window, container view and content
  // webview exist. Everything here runs on the AppKit main thread, so the registry needs
  // no locking (the same rule win64's g_popups relies on).
  namespace
  {
    struct MacPopupTitlebarCtx
    {
      void *popup_window = nullptr; // NSWindow*
      webview_t titlebar = nullptr;
    };

    struct MacPopupState
    {
      void *popup_window = nullptr;      // NSWindow*
      webview_t titlebar_webview = nullptr;
      void *titlebar_view = nullptr;     // WKWebView* (titlebar)
      MacPopupTitlebarCtx *ctx = nullptr;
      // Temp HTML file backing the title-bar webview (popups are not Window_T, so this
      // is tracked here and removed in lavista_macos_popup_will_close instead of via
      // Window_T::temp_files — same arrangement as win64's PopupState).
      filesystem::Path titlebar_temp_html{};
      String last_title{};
    };

    // Every live popup, so a workbench theme change can recolour all their title bars.
    Vec<MacPopupState *> g_mac_popups;

    // Main-window title-bar defaults + last theme colours, recorded so a popup's host
    // title bar is identical to the main window's (win64 keeps the same five globals).
    String g_popup_titlebar_theme;
    String g_popup_titlebar_icon_path;
    String g_popup_titlebar_bg;
    String g_popup_titlebar_fg;
    String g_popup_titlebar_border;

    // Height (CSS px == AppKit points) of the host-drawn title-bar strip, matching the
    // main window's default titlebar_height_px and win64's POPUP_TITLEBAR_HEIGHT_PX.
    constexpr int MAC_POPUP_TITLEBAR_HEIGHT_PX = 40;

    auto find_mac_popup(void *popup_window) -> MacPopupState *
    {
      for (MacPopupState *const state : g_mac_popups)
      {
        if (state != nullptr && state->popup_window == popup_window)
        {
          return state;
        }
      }
      return nullptr;
    }

    // A quoted, JSON-escaped string literal for embedding in a webview_eval script.
    // Local copy of LaVista::json_escape_for_string_literal (that lives in the `lavista`
    // module, which this `lavista.internal` unit does not import). Keep in sync with
    // internal.cpp and win64_json_escape.
    auto macos_json_escape(const String &raw) -> String
    {
      String out;
      out.reserve(raw.size() + 2);
      out.push_back('"');
      const char *const p = raw.c_str();
      const usize n = raw.size();
      for (usize i = 0; i < n; ++i)
      {
        const unsigned char c = static_cast<unsigned char>(p[i]);
        switch (c)
        {
        case '"':
          out += "\\\"";
          break;
        case '\\':
          out += "\\\\";
          break;
        case '\b':
          out += "\\b";
          break;
        case '\f':
          out += "\\f";
          break;
        case '\n':
          out += "\\n";
          break;
        case '\r':
          out += "\\r";
          break;
        case '\t':
          out += "\\t";
          break;
        default:
          if (c < 0x20U)
          {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
            out += buf;
          }
          else
          {
            out.push_back(static_cast<char>(c));
          }
        }
      }
      out.push_back('"');
      return out;
    }

    auto mac_popup_titlebar_reply(webview_t titlebar, const char *id, const char *result) -> void
    {
      if (titlebar != nullptr && id != nullptr && result != nullptr)
      {
        (void) webview_return(titlebar, id, 0, result);
      }
    }

    // Whole-bar drag region — verbatim copy of win64's popup DRAG_JS (same
    // mousedown-installer shape as configure_movable_drag_strip, hardcoded to the full
    // region since a popup bar is entirely draggable; the button exclusion selector
    // comes free). Keep in sync with webview_management_win64.cpp if it changes there.
    constexpr char MAC_POPUP_DRAG_JS[] =
        "(function(){"
        "window.__lavistaDragStrip={sx:0,sy:0,ex:100,ey:100,spx:-1,spy:-1,epx:-1,epy:-1};"
        "if(window.__lavistaDragMouseDownInstalled)return;"
        "window.__lavistaDragMouseDownInstalled=true;"
        "document.addEventListener('mousedown',function(e){"
        "var o=window.__lavistaDragStrip;if(!o)return;"
        "if(e.target.closest('button,a,[data-lavista-no-drag]'))return;"
        "var w=window.innerWidth,h=window.innerHeight;"
        "var left=o.spx>=0?o.spx:w*o.sx/100.0;"
        "var top=o.spy>=0?o.spy:h*o.sy/100.0;"
        "var right=o.epx>=0?o.epx:w*o.ex/100.0;"
        "var bottom=o.epy>=0?o.epy:h*o.ey/100.0;"
        "if(e.button===0&&e.clientX>=left&&e.clientX<right&&e.clientY>=top&&e.clientY<bottom){"
        "if(window.startWindowDrag)window.startWindowDrag();}"
        "},true);"
        "})();";

    // Sets the centred text of a popup's host title bar (mirrors win64's
    // set_popup_titlebar_title). Assigned via textContent so the title can't inject markup.
    auto mac_popup_eval_title(webview_t titlebar, const String &title) -> void
    {
      if (titlebar == nullptr)
      {
        return;
      }
      String js("(function(){var t=document.querySelector('.lavista-tb-title');if(!t)return;t.textContent=");
      js += macos_json_escape(title);
      js += ";})();";
      (void) webview_eval(titlebar, js.c_str());
    }
  }

  auto platform_set_popup_titlebar_defaults(const String &theme, const String &icon_path) -> void
  {
    g_popup_titlebar_theme = theme;
    g_popup_titlebar_icon_path = icon_path;
  }

  auto platform_sync_popup_titlebar_theme(const String &background, const String &foreground, const String &border)
      -> void
  {
    // Record for popups created later (baked into their initial inline style).
    g_popup_titlebar_bg = background;
    g_popup_titlebar_fg = foreground;
    g_popup_titlebar_border = border;

    // Recolour every open popup's title bar live — the same script set_titlebar_theme
    // evals on the main window's bar, run against each popup's title-bar webview
    // (win64 semantics, webview_management_win64.cpp platform_sync_popup_titlebar_theme).
    if (g_mac_popups.empty())
    {
      return;
    }
    const String bg = macos_json_escape(background);
    const String fg = macos_json_escape(foreground);
    const String bd = macos_json_escape(border);
    String js;
    js.reserve(bg.size() + fg.size() + bd.size() + 256);
    js += "(function(){var r=document.querySelector('.lavista-tb-root');if(!r)return;"
          "var s=function(k,v){if(v)r.style.setProperty(k,v);};"
          "s('--tb-bg',";
    js += bg;
    js += ");s('--tb-fg',";
    js += fg;
    js += ");s('--tb-fg-title',";
    js += fg;
    js += ");s('--tb-border',";
    js += bd;
    js += ");})();";
    for (MacPopupState *const state : g_mac_popups)
    {
      if (state != nullptr && state->titlebar_webview != nullptr)
      {
        (void) webview_eval(state->titlebar_webview, js.c_str());
      }
    }
  }

  // Builds the host-drawn title bar of a popup: a vendored-lib webview attached to the
  // popup NSWindow (like the main window's title bar) showing the same HTML minus the
  // hamburger, with min/max/close/drag bindings targeting the popup window. Called from
  // the .mm's UI delegate via dispatch_async — NEVER from inside the WebKit delegate
  // callback itself (win64 defers to WM_LAVISTA_POPUP_INIT_TITLEBAR for the same reason:
  // webview_create must not run re-entrantly inside an engine event callback).
  extern "C" void lavista_macos_popup_init_titlebar(void *popup_window, void *container, void *content_view,
                                                    unsigned long long style_mask)
  {
    if (popup_window == nullptr || container == nullptr || content_view == nullptr ||
        find_mac_popup(popup_window) != nullptr)
    {
      return;
    }
    auto *state = new MacPopupState{};
    state->popup_window = popup_window;

    webview_t tb = webview_create(0, popup_window);
    if (tb != nullptr)
    {
      state->titlebar_webview = tb;
      state->titlebar_view = webview_get_native_handle(tb, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET);
      // Same policy as the main window's titlebar webview: no engine context menu,
      // swipe navigation, pinch zoom or link preview on the chrome strip.
      lavista_macos_apply_native_app_settings(state->titlebar_view);
      // ...and an external file dropped on the chrome strip is INERT rather than a navigation.
      lavista_macos_install_external_drop_decline(state->titlebar_view);

      auto *ctx = new MacPopupTitlebarCtx{popup_window, tb};
      state->ctx = ctx;
      (void) webview_bind(
          tb, "LaVista_Minimize",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<MacPopupTitlebarCtx *>(arg);
            if (c != nullptr)
            {
              lavista_macos_minimize_window(c->popup_window);
              mac_popup_titlebar_reply(c->titlebar, id, "null");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_Maximize",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<MacPopupTitlebarCtx *>(arg);
            if (c != nullptr)
            {
              lavista_macos_toggle_maximize_window(c->popup_window);
              // Native `zoom:` doesn't click the HTML maximize button, so refresh the
              // max/restore glyph (win64 does this from WM_SIZE).
              (void) webview_eval(c->titlebar, "if(window.lavistaSyncMaxIcon)window.lavistaSyncMaxIcon();");
              mac_popup_titlebar_reply(c->titlebar, id, "null");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_QueryMaximized",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<MacPopupTitlebarCtx *>(arg);
            if (c != nullptr)
            {
              const bool maxed = lavista_macos_window_is_maximized(c->popup_window);
              mac_popup_titlebar_reply(c->titlebar, id, maxed ? "true" : "false");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_Close",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<MacPopupTitlebarCtx *>(arg);
            if (c != nullptr)
            {
              // Reply BEFORE requesting the close: the teardown destroys this webview.
              mac_popup_titlebar_reply(c->titlebar, id, "null");
              lavista_macos_popup_request_close(c->popup_window);
            }
          },
          ctx);
      (void) webview_bind(
          tb, "startWindowDrag",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<MacPopupTitlebarCtx *>(arg);
            if (c != nullptr)
            {
              // performWindowDragWithEvent: on NSApp.currentEvent — the same mechanism
              // the main window's titlebar drag uses (platform_start_window_drag).
              lavista_macos_start_window_drag(c->popup_window);
              mac_popup_titlebar_reply(c->titlebar, id, "null");
            }
          },
          ctx);

      // No hamburger (popups have no application menu); inline the current theme colours
      // so the bar paints correctly on first frame; empty title — it arrives via the
      // content webview's title KVO (the darwin peer of win64's DocumentTitleChanged).
      auto html_res =
          build_default_titlebar_html(String(""), g_popup_titlebar_icon_path, g_popup_titlebar_theme,
                                      /*show_menu_button=*/false, g_popup_titlebar_bg, g_popup_titlebar_fg,
                                      g_popup_titlebar_border);
      if (html_res.is_ok())
      {
        // Wrap the fragment in a minimal full document (margin:0 so the bar fills the
        // strip) — same shell win64's create_popup_titlebar applies.
        String doc = String("<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
                            "<style>html,body{margin:0;padding:0;width:100%;height:100%;overflow:hidden;}"
                            "</style></head><body>") +
                     std::move(html_res).unwrap() + "</body></html>";
        // window==nullptr: popups aren't Window_T, so capture the temp path here and
        // delete it in lavista_macos_popup_will_close.
        (void) load_inline_html_into_webview(nullptr, tb, std::move(doc), &state->titlebar_temp_html);
      }
      (void) webview_init(tb, MAC_POPUP_DRAG_JS);
      (void) webview_eval(tb, MAC_POPUP_DRAG_JS);
    }

    g_mac_popups.push_back(state); // removed in lavista_macos_popup_will_close

    // webview_create against an existing NSWindow temporarily replaces its contentView
    // (see the container comment in lavista_macos_configure_window); this layout call
    // restores the container and stacks titlebar-over-content exactly as the main window.
    lavista_macos_layout_webviews(popup_window, container, content_view, state->titlebar_view,
                                  state->titlebar_view != nullptr ? MAC_POPUP_TITLEBAR_HEIGHT_PX : 0);

    char mask_hex[32];
    std::snprintf(mask_hex, sizeof(mask_hex), "0x%llx", style_mask);
    au::auxid::get_thread_logger().info("[popup] darwin popup chrome applied: styleMask={} titlebar_webview_created={}",
                                        mask_hex, state->titlebar_view != nullptr ? 1 : 0);
  }

  // Torn down from the .mm popup teardown (webViewDidClose: / close-request fallback),
  // BEFORE the NSWindow is closed: destroys the title-bar webview, deletes its temp HTML
  // document and unregisters the popup.
  extern "C" void lavista_macos_popup_will_close(void *popup_window)
  {
    MacPopupState *const state = find_mac_popup(popup_window);
    if (state == nullptr)
    {
      return;
    }
    g_mac_popups.erase(std::remove(g_mac_popups.begin(), g_mac_popups.end(), state), g_mac_popups.end());
    if (state->titlebar_webview != nullptr)
    {
      // The titlebar WKWebView is a subview of the popup's container rather than
      // NSWindow.contentView, so the engine's Cocoa destructor will not detach it —
      // remove the AppKit owner before freeing the C++ engine (same rule as
      // platform_destroy_titlebar_webview above).
      lavista_macos_remove_view_from_superview(state->titlebar_view);
      (void) webview_destroy(state->titlebar_webview);
    }
    if (!state->titlebar_temp_html.empty())
    {
      std::error_code ec;
      filesystem::fs::remove(state->titlebar_temp_html, ec);
    }
    delete state->ctx;
    delete state;
  }

  // Content-webview document title changes, forwarded by the .mm's KVO observer — the
  // darwin peer of win64's PopupTitleChangedHandler.
  extern "C" void lavista_macos_popup_set_title(void *popup_window, const char *title_utf8)
  {
    MacPopupState *const state = find_mac_popup(popup_window);
    if (state == nullptr)
    {
      return;
    }
    state->last_title = title_utf8 == nullptr ? "" : title_utf8;
    mac_popup_eval_title(state->titlebar_webview, state->last_title);
  }

  auto platform_create_titlebar_webview(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    auto *state = window_ptr(window);
    state->titlebar_webview = webview_create(0, state->platform.native_window);
    if (state->titlebar_webview == nullptr)
    {
      return fail("webview_create(titlebar) failed");
    }
    state->platform.titlebar_view =
        webview_get_native_handle(state->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET);
    // The titlebar webview never had any handler installed, so right-clicking the
    // titlebar produced a bare WebKit menu with no SPA menu underneath it at all.
    lavista_macos_apply_native_app_settings(state->platform.titlebar_view);
    // ...and an external file dropped on the chrome strip is INERT rather than a navigation.
    lavista_macos_install_external_drop_decline(state->platform.titlebar_view);
    platform_layout_webviews(window);
    return {};
  }

  auto platform_destroy_titlebar_webview(Window window) -> Result<void>
  {
    if (window == nullptr || window_ptr(window)->titlebar_webview == nullptr)
    {
      return {};
    }
    auto *state = window_ptr(window);
    // The titlebar WKWebView is a subview of LaVista's container rather than
    // NSWindow.contentView, so webview's Cocoa destructor will not detach it.
    // Remove the AppKit owner before freeing the C++ engine and its callbacks.
    // If destruction reports failure, re-layout reattaches the retained view
    // so the caller can safely retry with an unchanged platform state.
    lavista_macos_remove_view_from_superview(state->platform.titlebar_view);
    auto result = webview_error_to_result(webview_destroy(state->titlebar_webview), "webview_destroy(titlebar)");
    if (result.is_err())
    {
      platform_layout_webviews(window);
      return fail(std::move(result.unwrap_err()));
    }
    state->titlebar_webview = nullptr;
    state->platform.titlebar_view = nullptr;
    platform_layout_webviews(window);
    return {};
  }

  auto platform_layout_webviews(Window window) -> void
  {
    if (window == nullptr)
    {
      return;
    }
    auto *state = window_ptr(window);
    lavista_macos_layout_webviews(state->platform.native_window, state->platform.native_container,
                                  state->platform.content_view, state->platform.titlebar_view,
                                  state->titlebar_height_px);
  }

  auto platform_post_binary_data(Window, const Span<const u8> &) -> Result<String>
  {
    return fail("binary URL transport is not available on macOS yet");
  }

  auto platform_stage_file_drag(Window, StringView paths_utf8) -> Result<String>
  {
    // StringView is not guaranteed NUL-terminated; the ObjC side takes a C string.
    const String paths(paths_utf8.data(), paths_utf8.size());
    lavista_macos_stage_file_drag(paths.c_str());
    // mac rewrites the WebKit dragging session's own pasteboard with real file URLs, so there
    // is no temp lane to report -- honour the Result<String> contract by echoing the caller's
    // input unchanged (contract Phase 4a: only linux's return differs from its input).
    return paths;
  }

  // Drag-out temp staging is a linux-only lane. mac stages onto the NSPasteboard of the drag
  // WebKit itself starts (folders and multi-select included), so it has no SPA-visible temp
  // base directory -- fail loudly, matching honest absence (docs/CONTRACT.md 2.7).
  auto platform_drag_stage_dir() -> Result<String>
  {
    return fail("drag stage dir is a linux-only lane (mac stages onto the WebKit drag pasteboard)");
  }

  /* ---- External OS file drop (S4 3B, darwin arm) --------------------------------------
   *
   * The capture itself is in the .mm (NSDraggingDestination on the content WKWebView); this is
   * the shared resolve + dispatch tail, kept here because the embedder's resolver and the au
   * logger live on the module side. It is the peer of the same-named pair in
   * webview_management_win64.cpp and window_platform_linux.cpp, and the ONLY difference between
   * a real drop and the test adapter's injection is which one supplies the raw paths.
   */
  namespace
  {
    ExternalFileDropResolver g_external_file_drop_resolver;

    // Percent-encode for decodeURIComponent, exactly as the win64 and Linux arms do: after this no
    // path byte can terminate the JS string literal or upset the script's own encoding. Everything
    // outside the RFC 3986 unreserved set is escaped, so the UTF-8 bytes survive verbatim.
    auto macos_percent_encode(const std::string &raw) -> std::string
    {
      static constexpr char kHex[] = "0123456789ABCDEF";
      std::string out;
      out.reserve(raw.size() * 3 / 2);
      for (const char ch : raw)
      {
        const auto byte = static_cast<unsigned char>(ch);
        const bool unreserved = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                                (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.' ||
                                byte == '~';
        if (unreserved)
        {
          out.push_back(ch);
        }
        else
        {
          out.push_back('%');
          out.push_back(kHex[(byte >> 4) & 0x0F]);
          out.push_back(kHex[byte & 0x0F]);
        }
      }
      return out;
    }

    // Darwin wchar_t is 4-byte UTF-32 (the encoding axiom_external_drop_posix.cpp decodes back
    // from). A malformed sequence yields an empty string so the path is skipped rather than
    // resolved half-decoded -- the same rule main.cpp's adapter verb applies.
    auto macos_utf8_to_wide(const char *utf8) -> std::wstring
    {
      std::wstring wide;
      if (utf8 == nullptr)
      {
        return wide;
      }
      const std::string s(utf8);
      for (std::size_t i = 0; i < s.size();)
      {
        const auto lead = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        std::size_t extra = 0;
        if (lead < 0x80) { cp = lead; }
        else if ((lead & 0xE0) == 0xC0) { cp = lead & 0x1Fu; extra = 1; }
        else if ((lead & 0xF0) == 0xE0) { cp = lead & 0x0Fu; extra = 2; }
        else if ((lead & 0xF8) == 0xF0) { cp = lead & 0x07u; extra = 3; }
        else { return {}; }
        if (i + extra >= s.size()) { return {}; }
        for (std::size_t k = 1; k <= extra; ++k)
        {
          const auto cont = static_cast<unsigned char>(s[i + k]);
          if ((cont & 0xC0) != 0x80) { return {}; }
          cp = static_cast<char32_t>((cp << 6) | (cont & 0x3Fu));
        }
        wide.push_back(static_cast<wchar_t>(cp));
        i += extra + 1;
      }
      return wide;
    }

    // Keyed on the VIEW, not a Window_T, so a popup (auxiliary/floating-editor window, which is not
    // a Window_T) routes into ITS OWN document -- the workbench contribution registers the
    // lavista-external-drop listener on the main window and every auxiliary window alike.
    auto macos_dispatch_external_drop(void *view, unsigned x, unsigned y,
                                      const std::vector<std::wstring> &paths) -> std::string
    {
      if (view == nullptr || paths.empty())
      {
        return {};
      }
      if (!g_external_file_drop_resolver)
      {
        au::auxid::get_thread_logger().warn("[external-drop] no resolver registered; dropped {} path(s)",
                                            paths.size());
        return {};
      }
      char win_id[40];
      std::snprintf(win_id, sizeof(win_id), "win-%llx",
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(view)));
      const std::string payload = g_external_file_drop_resolver(win_id, x, y, paths);
      if (payload.empty())
      {
        return {}; // resolver rejected / host-bug guard (already logged there)
      }
      std::string js("try{window.dispatchEvent(new CustomEvent('lavista-external-drop',{detail:decodeURIComponent('");
      js += macos_percent_encode(payload);
      js += "')}));}catch(e){}";
      lavista_macos_eval_on_view(view, js.c_str());
      au::auxid::get_thread_logger().info("[external-drop] dispatched {} path(s) at ({}, {})", paths.size(), x, y);
      return payload;
    }
  } // namespace

  auto set_external_drop_resolver(ExternalFileDropResolver resolver) -> void
  {
    g_external_file_drop_resolver = std::move(resolver);
  }

  // The webview_t-keyed entry the shared layer knows (inject_external_file_drop, the test adapter's
  // external-drop-inject). Real AppKit drops enter the same tail directly from the .mm capture, so
  // both exercise an identical resolve + dispatch.
  auto resolve_and_dispatch_external_drop(webview_t w, unsigned x, unsigned y,
                                          const std::vector<std::wstring> &paths) -> std::string
  {
    if (w == nullptr)
    {
      return {};
    }
    void *const view = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET);
    return macos_dispatch_external_drop(view, x, y, paths);
  }

  // Called from the .mm's performDragOperation: override with the raw OS paths AppKit handed it.
  extern "C" bool lavista_macos_external_drop_dispatch(void *view, unsigned x, unsigned y,
                                                       const char *const *paths_utf8, unsigned count)
  {
    if (paths_utf8 == nullptr || count == 0)
    {
      return false;
    }
    std::vector<std::wstring> paths;
    paths.reserve(count);
    std::size_t unconvertible = 0;
    for (unsigned i = 0; i < count; ++i)
    {
      std::wstring wide = macos_utf8_to_wide(paths_utf8[i]);
      if (wide.empty())
      {
        ++unconvertible;
        continue;
      }
      paths.push_back(std::move(wide));
    }
    if (unconvertible > 0)
    {
      au::auxid::get_thread_logger().warn("[external-drop] {} dropped item(s) had no decodable path; omitted",
                                          unconvertible);
    }
    return !macos_dispatch_external_drop(view, x, y, paths).empty();
  }

  // Not needed here: platform_stage_file_drag already rewrites WebKit's own dragging
  // session with real file URLs, so folders and multi-selections drag out natively while
  // the page keeps its in-app drag. Only Windows has to take the drag over wholesale.
  auto platform_begin_file_drag(Window, StringView) -> Result<void>
  {
    return fail("macOS drags files out through the staged pasteboard, not a host drag source");
  }

  auto platform_write_clipboard_text(Window, StringView utf8) -> Result<void>
  {
    if (!lavista_macos_write_clipboard(utf8.data(), utf8.size()))
    {
      return fail("Failed to write the macOS pasteboard");
    }
    return {};
  }

  auto platform_read_clipboard_text(Window, String &out_utf8) -> Result<void>
  {
    char *value = lavista_macos_read_clipboard();
    if (value == nullptr)
    {
      out_utf8.clear();
      return fail("The macOS pasteboard does not contain text");
    }
    out_utf8 = value;
    lavista_macos_free_string(value);
    return {};
  }

  // The macOS peer of the win64 WebView2 runtime-version query and the Linux
  // webkit_get_*_version accessors, for the host bootstrap's
  // renderer.engineVersion. Same contract as both: empty String when the version
  // cannot be established, never a placeholder that would read as a real engine.
  auto platform_webview_runtime_version() -> String
  {
    char *value = lavista_macos_webkit_version();
    if (value == nullptr)
    {
      return {};
    }
    String out;
    out.assign(value);
    lavista_macos_free_string(value);
    return out;
  }

  auto platform_install_new_window_handler(Window window) -> void
  {
    if (window != nullptr)
    {
      lavista_macos_install_new_window_handler(window_ptr(window)->platform.content_view);
    }
  }
} // namespace LaVista::_internal
