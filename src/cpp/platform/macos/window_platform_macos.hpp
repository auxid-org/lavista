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

#pragma once

#include <auxid/macros.hpp>

#include <cstddef>

AU_PROFILE(trusted, "the C interface between the module and the Cocoa code, with raw handles");

extern "C"
{
  void lavista_macos_initialize_app();
  // Installs the OS-event sources this window needs: renderer death (WKNavigationDelegate),
  // screen-parameter changes and wake-from-sleep. Idempotent per window.
  void lavista_macos_install_os_event_sources(void *window, void *content_view, void *window_state);
  void *lavista_macos_configure_window(void *window, void *window_state, int x, int y, int width, int height,
                                       bool hidden, const char *title, const char *icon_path);
  void lavista_macos_show_window(void *window);
  void lavista_macos_hide_window(void *window);
  bool lavista_macos_focus_content(void *window, void *content_view);
  bool lavista_macos_pump_event();
  void lavista_macos_wait_event(unsigned timeout_ms);
  // Stable integer identity of the window's window device (NSWindow.windowNumber),
  // or 0 when the window has no device yet. The peer of the HWND on Windows and
  // the XID on X11; callers treat 0 as "cannot identify this window".
  long long lavista_macos_window_number(void *window);
  // True when this window is the application's key window AND the application is
  // active -- NSApp.keyWindow is nil for an inactive app, which is exactly the
  // answer the foreground guard wants.
  bool lavista_macos_window_is_key(void *window);
  // Cross-thread wake for a run loop parked in lavista_macos_wait_event. Safe to
  // call from any thread; see the definition for why this posts a real NSEvent.
  void lavista_macos_wake_run_loop();
  bool lavista_macos_window_frame(void *window, int *x, int *y, int *width, int *height, bool *maximized);
  void lavista_macos_set_window_frame(void *window, int x, int y, int width, int height, bool move, bool resize);
  void lavista_macos_start_window_drag(void *window);
  void lavista_macos_minimize_window(void *window);
  void lavista_macos_toggle_maximize_window(void *window);
  bool lavista_macos_window_is_maximized(void *window);
  // Cocoa splits what Win32 spells with one word. `zoom:` is MAXIMIZE -- it
  // resizes to the screen's usable frame, respecting menu bar and Dock -- and is
  // a toggle, so unmaximize is the same call guarded on the current state.
  // `toggleFullScreen:` is FULLSCREEN, a separate mechanism that moves the
  // window into its own Space and hides the menu bar. The two are independent
  // states in AppKit, which is exactly the discriminator the window-state gate
  // asserts (fullscreen covers the whole display; maximized stops at the work
  // area).
  void lavista_macos_unmaximize_window(void *window);
  bool lavista_macos_window_is_fullscreen(void *window);
  // Returns whether the window reached the requested state. `toggleFullScreen:`
  // is ASYNCHRONOUS -- AppKit animates into the new Space and only then updates
  // styleMask -- so this waits for the transition, bounded, and reports honestly
  // if it never arrives. Callers on every other platform get a postcondition
  // that holds when the call returns, and this one keeps that contract.
  bool lavista_macos_set_fullscreen(void *window, bool fullscreen);
  void lavista_macos_move_window_top(void *window);
  void lavista_macos_close_window(void *window);
  void lavista_macos_apply_theme(void *window, bool dark, unsigned border_rgb);
  int lavista_macos_display_count();
  bool lavista_macos_display_at(int index, int *x, int *y, int *width, int *height);
  // Pointer position in the SAME top-left-origin virtual-desktop space as
  // lavista_macos_display_at, so callers never mix Cocoa's bottom-left origin with
  // the coordinates every other platform reports.
  bool lavista_macos_cursor_position(int *x, int *y);
  void lavista_macos_layout_webviews(void *window, void *container, void *content_view, void *titlebar_view,
                                     int titlebar_height);
  void lavista_macos_remove_view_from_superview(void *view);
  void lavista_macos_prepare_content_webview_destroy(void *window, void *content_view);
  void lavista_macos_install_new_window_handler(void *content_view);
  // Darwin peer of win64's apply_webview2_native_app_settings: strips the engine's
  // browser affordances (default context menu, swipe navigation, pinch zoom, link
  // preview) from a webview. Applied to the content AND titlebar views.
  void lavista_macos_apply_native_app_settings(void *view);
  // Stage newline-separated absolute paths as the payload of the NEXT dragging
  // session. Consumed once, by the session WebKit starts inside the same dragstart
  // dispatch; see the override in the .mm for why the handoff is one-shot.
  void lavista_macos_stage_file_drag(const char *paths_utf8);
  // Install the SYNCHRONOUS staging channel (a WKScriptMessageHandler named `lavistaDragStage`)
  // on a content webview. The `LaVista_StageFileDrag` binding above is a vendored-webview JS
  // binding and is therefore dispatch_async'd onto the main queue, which races WebKit's own
  // start-drag request; a handler we own stages inside the message delivery instead, so the
  // paths are always in place before the drag exists. The SPA prefers this channel.
  void lavista_macos_install_sync_drag_stage(void *view);
  // ---- External OS file drop (S4 3B, darwin arm) -----------------------------------
  // Make `view` (a content webview, never a title bar) the OS drop target for external file
  // drags: COPY-only, in-app drags declined, and WebKit never sees the drop -- so it cannot run
  // its file:// navigation default. Real drops enter the same resolve + dispatch tail as the
  // test-adapter injection.
  void lavista_macos_install_external_drop_capture(void *view);
  // The chrome peer of win64's apply_webview2_no_external_drop: `view` (a title bar) claims an
  // external file drag so WebKit cannot navigate it to the dropped file://, and routes nothing.
  void lavista_macos_install_external_drop_decline(void *view);
  // Evaluate a script in a specific webview. Keyed on the VIEW rather than a Window_T so a popup
  // (which is not a Window_T) is reachable too.
  void lavista_macos_eval_on_view(void *view, const char *js_utf8);
  // The resolve + dispatch tail for a captured drop. Implemented in the module implementation
  // unit (window_platform_macos.cpp), which owns the embedder's resolver and the logger, and
  // called from the .mm capture -- the same split lavista_macos_popup_init_titlebar uses.
  // `paths_utf8` is `count` absolute NUL-terminated UTF-8 paths. True when a payload was
  // dispatched (i.e. the embedder's security resolver accepted at least one item).
  bool lavista_macos_external_drop_dispatch(void *view, unsigned x, unsigned y,
                                            const char *const *paths_utf8, unsigned count);
  // ---- Popup (auxiliary window.open) chrome ----------------------------------------
  // The .mm's WKUIDelegate creates the frameless popup NSWindow + container + content
  // webview, then defers to this (via dispatch_async, mirroring win64's
  // WM_LAVISTA_POPUP_INIT_TITLEBAR rule) to build the host-drawn title-bar webview,
  // bind min/max/close/drag, and lay both webviews out. Implemented in the module
  // implementation unit (window_platform_macos.cpp), called from the .mm.
  void lavista_macos_popup_init_titlebar(void *popup_window, void *container, void *content_view,
                                         unsigned long long style_mask);
  // Destroys the popup's title-bar webview + temp HTML doc and unregisters it; called
  // by the .mm teardown BEFORE the NSWindow is closed. Implemented in the .cpp.
  void lavista_macos_popup_will_close(void *popup_window);
  // Content-document title changes (KVO in the .mm) -> centred title-bar text.
  // Implemented in the .cpp.
  void lavista_macos_popup_set_title(void *popup_window, const char *title_utf8);
  // Asks the popup's page to window.close() itself (so the popup's page runs its
  // unload lifecycle), with a bounded native-teardown fallback. Implemented in the .mm,
  // called by the title bar's LaVista_Close binding in the .cpp.
  void lavista_macos_popup_request_close(void *popup_window);
  bool lavista_macos_write_clipboard(const char *utf8, std::size_t size);
  char *lavista_macos_read_clipboard();
  char *lavista_macos_webkit_version();
  void lavista_macos_free_string(char *value);
}
