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

#include <functional> // S5 window-event listener

#include <chrono>
#include <thread>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

module lavista.internal;

AU_PROFILE(trusted, "has the same raw handles in its interface as the other platforms");

namespace lavista::_internal
{
  auto platform_get_displays() -> Result<Vec<DisplayInfo>>
  {
    return fail(Status::Unsupported, "list_displays is not available on this platform");
  }

  auto platform_cursor_screen_point() -> Result<CursorScreenPoint>
  {
    return fail(Status::Unsupported, "cursor_screen_point is not available on this platform");
  }

  auto platform_apply_post_webview_setup(Window_T &state, i32 width, i32 height) -> Result<void>
  {
    return webview_error_to_result(webview_set_size(state.webview, width, height, WEBVIEW_HINT_NONE),
                                   "webview_set_size");
  }

  auto platform_get_window_placement(Window window) -> Result<WindowPlacement>
  {
    WindowPlacement placement;
    placement.width = window_ptr(window)->width;
    placement.height = window_ptr(window)->height;
    return placement;
  }

  auto platform_create_window(Window_T &state, i32 width, i32 height, i32 window_x, i32 window_y, bool start_maximized,
                              bool start_hidden, const String &title, const String &icon_path) -> Result<void>
  {
    (void) width;
    (void) height;
    (void) window_x;
    (void) window_y;
    (void) start_maximized;
    (void) start_hidden;
    (void) title;
    (void) icon_path;

    state.webview = webview_create(0, nullptr);
    if (state.webview == nullptr)
    {
      return fail(Status::Failed, "webview_create() failed");
    }
    return {};
  }

  auto platform_show_window(Window) -> Result<void> { return {}; }

  auto platform_hide_window(Window) -> Result<void> { return {}; }

  auto platform_focus_window_content(Window) -> Result<void>
  {
    return fail(Status::Unsupported, "Content focus is not available on this platform");
  }

  auto platform_prepare_content_webview_destroy(Window) -> void {}

  // No engine to detach: the fallback display has no renderer process at all.
  auto platform_detach_renderer_for_forced_teardown(Window) -> void {}

  auto platform_restore_content_webview_after_failed_destroy(Window) -> void {}

  auto platform_destroy_native(Window) -> void
  {
  }

  auto platform_pump_events(Window window) -> bool
  {
    (void) window;
    return true;
  }

  auto platform_native_window_id(Window) -> u64 { return 0; }
  auto platform_window_has_input_focus(Window) -> bool { return false; }

  // The fallback display is a complete stub set (unsupported targets only, never a shipped
  // configuration): it implements no platform op, so it supports no capability.
  auto platform_supports(Capability) -> bool { return false; }

  // No OS colour-scheme source on the fallback: the safe "light, no high contrast" default,
  // matching supports(OsColorSchemeEvents) == false here (no raise site either).
  auto platform_query_color_scheme() -> ColorScheme { return ColorScheme{}; }

  // Shell-integration op family: the fallback display has no OS shell, so
  // each verb fails loudly, matching the fallback's "implements nothing" posture (§4 honest
  // absence). Never a silent success.
  auto platform_reveal_path_in_file_manager(const String &) -> Result<void>
  {
    return fail(Status::Unsupported, "reveal-in-file-manager is not available on this platform");
  }

  auto platform_open_external_target(const String &) -> Result<void>
  {
    return fail(Status::Unsupported, "open-external is not available on this platform");
  }

  auto platform_move_to_trash(const String &) -> Result<void>
  {
    return fail(Status::Unsupported, "move-to-trash is not available on this platform");
  }

  auto platform_wait_events(Window window, u32 timeout_ms) -> void
  {
    (void) window;
    // No native event source in the fallback display; sleep out the timeout so a
    // caller's run loop does not busy-spin waiting on events that never post here.
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
  }

  auto platform_sync_window_frame_from_native(Window) -> void
  {
  }

  auto platform_set_window_position(Window, i32, i32) -> Result<void>
  {
    return {};
  }

  auto platform_set_window_size(Window window, i32 width, i32 height) -> Result<void>
  {
    return webview_error_to_result(webview_set_size(window_ptr(window)->webview, width, height, WEBVIEW_HINT_NONE),
                                   "webview_set_size");
  }

  auto platform_start_window_drag(Window) -> void
  {
  }

  auto platform_minimize_window(Window) -> void
  {
  }

  auto platform_toggle_maximize_window(Window) -> void
  {
  }

  auto platform_window_is_maximized(Window) -> bool
  {
    return false;
  }

  // Window-state ops: stubs or simple toggles in the fallback build.
  auto platform_maximize_window(Window window) -> void
  {
    if (!platform_window_is_maximized(window)) { platform_toggle_maximize_window(window); }
  }
  auto platform_unmaximize_window(Window window) -> void { (void) window; }
  auto platform_move_window_top(Window window) -> void { (void) window; }
  auto platform_window_is_fullscreen(Window window) -> bool { (void) window; return false; }
  auto platform_set_fullscreen(Window window, bool fullscreen) -> Result<void>
  {
    (void) window;
    (void) fullscreen;
    return fail(Status::Unsupported, "fullscreen is not implemented on this platform yet");
  }

  // S5 3C native window/OS event notification (listener stored per platform TU; only the
  // platform that raises events calls notify, but the setter must link everywhere).
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_window_event_listener;
  }
  auto set_window_event_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void
  {
    g_window_event_listener = std::move(listener);
  }
  auto notify_window_state_event(Window window, u8 kind) -> void
  {
    if (g_window_event_listener && is_open(window))
    {
      (*g_window_event_listener)(window, kind);
    }
  }

  // D2 renderer/webview death notification. The unsupported-platform fallback raises no death signal;
  // the storage + setter exist only so lavista::set_renderer_death_listener links everywhere.
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_renderer_death_listener;
  }
  auto set_renderer_death_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void
  {
    g_renderer_death_listener = std::move(listener);
  }
  auto notify_renderer_death(Window window, u8 reason) -> void
  {
    if (g_renderer_death_listener && is_open(window))
    {
      (*g_renderer_death_listener)(window, reason);
    }
  }

  auto platform_close_window(Window window) -> void
  {
    if (is_open(window))
    {
      window_ptr(window)->close_confirmed = true;
      window_ptr(window)->close_teardown_requested = true;
    }
  }

  auto platform_apply_window_frame_theme(Window, bool, u32) -> void
  {
  }

  auto platform_create_titlebar_webview(Window) -> Result<void>
  {
    return fail(Status::Unsupported, "Host-managed title bar is not supported for this platform configuration");
  }

  auto platform_destroy_titlebar_webview(Window window) -> Result<void>
  {
    (void) window;
    return {};
  }

  auto platform_layout_webviews(Window) -> void
  {
  }

  auto platform_post_binary_data(Window, const Span<const u8> &) -> Result<String>
  {
    return fail(Status::Unsupported, "post_binary_data is not available on this platform");
  }

  // Drag-out temp staging is a linux-only lane; the fallback display has
  // no OS drag lane at all, so its base directory query fails loudly like everything else here.
  auto platform_drag_stage_dir() -> Result<String>
  {
    return fail(Status::Unsupported, "drag stage dir is not available on this platform");
  }

  auto platform_write_clipboard_text(Window, StringView) -> Result<void>
  {
    return fail(Status::Unsupported, "clipboard is not available on this platform");
  }

  auto platform_read_clipboard_text(Window, String &out_utf8) -> Result<void>
  {
    out_utf8.clear();
    return fail(Status::Unsupported, "clipboard is not available on this platform");
  }

  auto platform_install_new_window_handler(Window) -> void
  {
  }

  // No stable web origin on the fallback (inline-HTML) loader; the navigation policy has no
  // SPA origin to recognise.
  auto platform_spa_origin_prefix() -> String
  {
    return String();
  }

  auto load_spa_bundle_into_webview(webview_t w, const filesystem::Path &index_html,
                                    const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    // Inline-HTML loader: no URL to carry a query string (see linux loader).
    return utils::load_spa_bundle_file_scheme(nullptr, w, index_html, bundle_dir_abs, spa_query);
  }

  // The fallback inline-HTML loader has no URL/origin, so embedded packs are
  // unsupported here — report none and let the consumer serve from disk.
  auto platform_load_embedded_bundle() -> Result<BundlePackView>
  {
    return fail(Status::Unsupported, "embedded bundle not supported by the fallback loader");
  }
} // namespace lavista::_internal
