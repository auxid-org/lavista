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

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>      // std::memcpy (spa-intercept response body)
#include <cwchar>       // _wcsicmp (spa-intercept MIME match)
#include <filesystem>   // filesystem::fs::remove (temp-file cleanup)
#include <fstream>      // std::ifstream (spa-intercept disk read)
#include <iterator>     // std::istreambuf_iterator (spa-intercept disk read)
#include <mutex>        // drag-download staging (spa-serve __lavista_drag__ route)
#include <string>
#include <string_view>  // nav_policy::decide argument (contract Phase 2b)
#include <system_error> // std::error_code (temp-file cleanup)
#include <vector>

#include <windows.h>
#include <objbase.h>
#include <shellapi.h> // ShellExecuteW
#include <shlwapi.h>  // SHCreateStreamOnFileEx (drag-download file stream)
#include <uxtheme.h>  // MARGINS (DwmExtendFrameIntoClientArea)
#include <dwmapi.h>

#if defined(__clang__)
#  ifndef interface
#    define interface struct
#  endif
#endif

#include <WebView2.h>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <navigation_policy.hpp> // the single navigation-policy decision (contract Phase 2b)

module lavista.internal;

namespace LaVista::_internal
{
  namespace
  {
    auto win64_utf16_to_utf8(const wchar_t *w) -> String
    {
      if (w == nullptr)
      {
        return {};
      }
      const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
      if (len <= 1)
      {
        return {};
      }
      Vec<char> buf;
      buf.resize(static_cast<usize>(len));
      WideCharToMultiByte(CP_UTF8, 0, w, -1, buf.data(), len, nullptr, nullptr);
      String out;
      out.assign(StringView(buf.data(), static_cast<usize>(len - 1))); // drop trailing NUL
      return out;
    }

    // Percent-encode so the URI can be embedded in a JS string literal with zero escaping
    // worries; the SPA side calls decodeURIComponent to recover the exact UTF-8 text.
    auto win64_percent_encode(const String &in) -> String
    {
      static const char hex[] = "0123456789ABCDEF";
      String out;
      const char *const p = in.c_str();
      const usize n = in.size();
      for (usize i = 0; i < n; ++i)
      {
        const unsigned char c = static_cast<unsigned char>(p[i]);
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved)
        {
          out.push_back(static_cast<char>(c));
        }
        else
        {
          out.push_back('%');
          out.push_back(hex[c >> 4]);
          out.push_back(hex[c & 0x0F]);
        }
      }
      return out;
    }

    auto win64_uri_has_scheme(const wchar_t *uri, const wchar_t *scheme) -> bool
    {
      const size_t len = wcslen(scheme);
      return _wcsnicmp(uri, scheme, len) == 0;
    }

    // A quoted, JSON-escaped string literal for embedding in a webview_eval script. Local copy
    // of LaVista::json_escape_for_string_literal (that lives in the `lavista` module, which this
    // `lavista.internal` unit does not import). Keep in sync with internal.cpp.
    auto win64_json_escape(const String &raw) -> String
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

    // Recorded by map_webview2_spa_virtual_host so popup webviews (below) can resolve the
    // same virtual host: auxiliary-window documents are about:blank shells scripted by the
    // opener, and the stylesheets/fonts they clone reference the SPA bundle origin.
    std::wstring g_spa_bundle_folder;

    // Forward decl: popups (defined below) register the pack SPA handler on their
    // content core when serving from an embedded bundle. Defined with the rest of
    // the SPA-serving machinery further down (same TU-local anonymous namespace).
    auto register_spa_handler_on_core(ICoreWebView2 *core, std::wstring disk_root) -> Result<void>;

    // Main-window title-bar defaults + last theme colours, recorded so a popup's host title
    // bar (built below) is identical to the main window's. See platform_set_popup_titlebar_*
    // and platform_record_popup_titlebar_theme.
    String g_popup_titlebar_theme;
    String g_popup_titlebar_icon_path;
    String g_popup_titlebar_bg;
    String g_popup_titlebar_fg;
    String g_popup_titlebar_border;

    // ---- WebView2 popup windows -------------------------------------------------------
    //
    // Backs the SPA's `window.open('about:blank', ...)` — VS Code auxiliary (floating
    // editor) windows. The popup is a plain resizable native window hosting a raw
    // ICoreWebView2Controller created from the parent's environment; the new core webview
    // is handed back through put_NewWindow so window.open returns a live, same-origin
    // WindowProxy the workbench can script.

    // Context for the popup title-bar webview's host bindings (min/max/close/drag). Stored
    // inside PopupState (heap, stable address) so it outlives the webview's bind callbacks.
    struct PopupState;

    struct PopupTitlebarCtx
    {
      HWND hwnd{nullptr};
      webview_t titlebar{nullptr};
      PopupState *state{nullptr};
    };

    struct PopupState
    {
      ICoreWebView2Controller *controller{nullptr};
      ICoreWebView2 *core{nullptr};
      EventRegistrationToken close_token{};
      EventRegistrationToken title_token{};
      webview_t titlebar_webview{nullptr};
      PopupTitlebarCtx titlebar_ctx{};
      // Temp HTML file backing the title-bar webview (popups aren't Window_T, so this is
      // tracked here and removed in WM_DESTROY instead of via Window_T::temp_files).
      filesystem::Path titlebar_temp_html{};
      // Set once a native close (button / Alt+F4 / OS) has asked the page to close via
      // window.close(); guards against re-entrant WM_CLOSE and marks the fallback timer live.
      bool close_requested{false};
      bool destroy_requested{false};
      bool titlebar_bindings_unbound{false};
      u8 titlebar_quiescence_stage{0};
      u32 titlebar_reply_dispatches_pending{0};
    };

    // Every live popup, so a workbench theme change can recolour all their title bars at once.
    // Registered at creation, removed in WM_DESTROY — all on the UI thread, so no locking.
    std::vector<PopupState *> g_popups;

    constexpr wchar_t POPUP_WINDOW_CLASS[] = L"LaVistaPopupWindowClass";

    // Posted to a popup after its content controller is live so the title-bar webview is
    // created on the normal message loop, NOT inside the WebView2 controller-completed
    // callback: webview_create pumps a blocking nested message loop, which must not run
    // re-entrantly inside a WebView2 event handler.
    constexpr UINT WM_LAVISTA_POPUP_INIT_TITLEBAR = WM_APP + 0x51;
    constexpr UINT WM_LAVISTA_POPUP_DESTROY_QUIESCENT = WM_APP + 0x52;
    // Posted by PopupCloseRequestedHandler so request_popup_destroy runs on the normal
    // message loop, NOT inside the WebView2 WindowCloseRequested callback: the teardown's
    // webview_unbind depletes the lib's run-loop queue through a nested GetMessageW pump
    // that waits on a WebView2 completion, and WebView2 cannot deliver it while one of its
    // event callbacks is still on the stack -- the pump then never returns (captured live:
    // Invoke -> request_popup_destroy -> webview_unbind -> deplete_run_loop_event_queue ->
    // GetMessageW, forever). That is the immortal floated-editor window, and interactions
    // stacked on the nested pump wedge every window on the shared UI thread. Same class of
    // rule as WM_LAVISTA_POPUP_INIT_TITLEBAR above.
    constexpr UINT WM_LAVISTA_POPUP_CLOSE_REQUESTED = WM_APP + 0x53;

    // Timer that force-destroys a popup if window.close() (fired on WM_CLOSE so the aux
    // window runs its unload lifecycle) never triggers WindowCloseRequested. ~700 ms is
    // ample for the page's pagehide/unload to run and the workbench to release the float.
    constexpr UINT_PTR POPUP_CLOSE_FALLBACK_TIMER_ID = 0x11A;
    constexpr UINT POPUP_CLOSE_FALLBACK_TIMEOUT_MS = 700;

    // Height (device px) reserved at the top of a popup for the host-drawn title bar,
    // matching the main window's default titlebar_height_px. The requested content size
    // sits below this strip. The title-bar webview itself is added in a later sprint;
    // reserving the space now keeps popup geometry stable across that change.
    constexpr int POPUP_TITLEBAR_HEIGHT_PX = 40;

    auto open_webview2_popup(Window parent, ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *args)
        -> bool;

    auto request_popup_destroy(HWND hwnd) -> void;

    auto popup_titlebar_reply(webview_t titlebar, PopupState *state, const char *id, const char *result) -> void
    {
      if (titlebar == nullptr || state == nullptr || state->titlebar_webview != titlebar || id == nullptr)
      {
        return;
      }
      if (WEBVIEW_FAILED(webview_return(titlebar, id, 0, result)))
      {
        return;
      }

      state->titlebar_reply_dispatches_pending++;
      const webview_error_t dispatched = webview_dispatch(
          titlebar,
          +[](webview_t sender, void *arg) {
            auto *const popup = static_cast<PopupState *>(arg);
            if (popup == nullptr || popup->titlebar_webview != sender ||
                popup->titlebar_reply_dispatches_pending == 0)
            {
              return;
            }
            popup->titlebar_reply_dispatches_pending--;
            if (popup->destroy_requested && popup->titlebar_quiescence_stage == 3 &&
                popup->titlebar_reply_dispatches_pending == 0 && popup->titlebar_ctx.hwnd != nullptr)
            {
              (void) PostMessageW(popup->titlebar_ctx.hwnd, WM_LAVISTA_POPUP_DESTROY_QUIESCENT, 0, 0);
            }
          },
          state);
      if (WEBVIEW_FAILED(dispatched))
      {
        // Keep the count raised. A popup teardown request will then fail closed
        // instead of destroying an engine retained by the queued reply.
        return;
      }
    }

    auto popup_titlebar_quiescence_phase_two(webview_t sender, void *arg) -> void
    {
      auto *const state = static_cast<PopupState *>(arg);
      if (state == nullptr || state->titlebar_webview != sender || state->titlebar_quiescence_stage != 2)
      {
        return;
      }
      state->titlebar_quiescence_stage = 3;
      if (state->destroy_requested && state->titlebar_reply_dispatches_pending == 0 &&
          state->titlebar_ctx.hwnd != nullptr)
      {
        // Do not destroy the webview from its own dispatch stack. A native
        // message runs only after this phase-two callback has fully unwound.
        (void) PostMessageW(state->titlebar_ctx.hwnd, WM_LAVISTA_POPUP_DESTROY_QUIESCENT, 0, 0);
      }
    }

    auto popup_titlebar_quiescence_phase_one(webview_t sender, void *arg) -> void
    {
      auto *const state = static_cast<PopupState *>(arg);
      if (state == nullptr || state->titlebar_webview != sender || state->titlebar_quiescence_stage != 1)
      {
        return;
      }
      state->titlebar_quiescence_stage = 2;
      if (WEBVIEW_FAILED(webview_dispatch(sender, popup_titlebar_quiescence_phase_two, state)))
      {
        state->titlebar_quiescence_stage = 0;
      }
    }

    auto request_popup_destroy(HWND hwnd) -> void
    {
      if (hwnd == nullptr || !IsWindow(hwnd))
      {
        return;
      }
      auto *const state = reinterpret_cast<PopupState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
      if (state == nullptr || state->titlebar_webview == nullptr)
      {
        DestroyWindow(hwnd);
        return;
      }

      state->destroy_requested = true;
      if (state->titlebar_quiescence_stage == 3)
      {
        if (state->titlebar_reply_dispatches_pending == 0)
        {
          (void) PostMessageW(hwnd, WM_LAVISTA_POPUP_DESTROY_QUIESCENT, 0, 0);
        }
        return;
      }
      if (state->titlebar_quiescence_stage != 0)
      {
        return;
      }

      if (!state->titlebar_bindings_unbound)
      {
        static constexpr const char *POPUP_BINDINGS[] = {
            "LaVista_Minimize", "LaVista_Maximize", "LaVista_QueryMaximized", "LaVista_Close", "startWindowDrag"};
        for (const char *name : POPUP_BINDINGS)
        {
          const webview_error_t unbound = webview_unbind(state->titlebar_webview, name);
          if (unbound != WEBVIEW_ERROR_OK && unbound != WEBVIEW_ERROR_NOT_FOUND)
          {
            return; // Retain the popup and retry on a future close request.
          }
        }
        state->titlebar_bindings_unbound = true;
      }

      state->titlebar_quiescence_stage = 1;
      if (WEBVIEW_FAILED(
              webview_dispatch(state->titlebar_webview, popup_titlebar_quiescence_phase_one, state)))
      {
        state->titlebar_quiescence_stage = 0;
      }
    }

    // Splits the popup client area: title-bar strip (lib webview child widget) on top, content
    // (raw controller) below. Mirrors platform_layout_webviews for the main window.
    auto popup_layout(HWND hwnd, PopupState *state) -> void
    {
      if (state == nullptr)
      {
        return;
      }
      RECT rc{};
      if (!GetClientRect(hwnd, &rc))
      {
        return;
      }
      const int w = rc.right - rc.left;
      const int total_h = rc.bottom - rc.top;
      int tb_h = POPUP_TITLEBAR_HEIGHT_PX;
      if (tb_h > total_h)
      {
        tb_h = total_h;
      }
      const int content_h = total_h - tb_h;

      if (state->titlebar_webview != nullptr && tb_h > 0)
      {
        HWND tb_widget =
            static_cast<HWND>(webview_get_native_handle(state->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
        if (tb_widget != nullptr)
        {
          MoveWindow(tb_widget, 0, 0, w, tb_h, TRUE);
        }
        void *const raw =
            webview_get_native_handle(state->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
        if (raw != nullptr)
        {
          (void) static_cast<ICoreWebView2Controller *>(raw)->NotifyParentWindowPositionChanged();
        }
      }

      if (state->controller != nullptr)
      {
        RECT cb{0, tb_h, w, tb_h + (content_h > 0 ? content_h : 1)};
        (void) state->controller->put_Bounds(cb);
      }
    }

    // Sets the centred text of a popup's host title bar (mirrors set_window_title's eval on the
    // main window). Assigned via textContent so the title can't inject markup.
    auto set_popup_titlebar_title(webview_t titlebar, const wchar_t *title_w) -> void
    {
      if (titlebar == nullptr)
      {
        return;
      }
      const String esc = win64_json_escape(win64_utf16_to_utf8(title_w));
      String js = String("(function(){var t=document.querySelector('.lavista-tb-title');if(!t)return;t.textContent=");
      js += esc;
      js += ";})();";
      (void) webview_eval(titlebar, js.c_str());
    }

    // Creates the host-drawn title bar on a popup: a vendored-lib webview (like the main
    // window's title bar) showing the same HTML minus the hamburger, with min/max/close/drag
    // bindings targeting the popup HWND. Must run on the message loop (webview_create blocks
    // on a nested loop) — invoked from WM_LAVISTA_POPUP_INIT_TITLEBAR, never a WebView2 event.
    auto create_popup_titlebar(HWND hwnd, PopupState *state) -> void
    {
      if (state == nullptr || state->titlebar_webview != nullptr)
      {
        return;
      }
      webview_t tb = webview_create(0, hwnd);
      if (tb == nullptr)
      {
        return;
      }
      state->titlebar_webview = tb;
      state->titlebar_ctx.hwnd = hwnd;
      state->titlebar_ctx.titlebar = tb;
      state->titlebar_ctx.state = state;
      apply_webview2_default_background(tb);
      apply_webview2_no_external_drop(tb); // S5 C4-carry: inert drops on popup chrome

      PopupTitlebarCtx *const ctx = &state->titlebar_ctx;

      (void) webview_bind(
          tb, "LaVista_Minimize",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<PopupTitlebarCtx *>(arg);
            if (c != nullptr && c->hwnd != nullptr)
            {
              ShowWindow(c->hwnd, SW_MINIMIZE);
            }
            if (c != nullptr && c->titlebar != nullptr && id != nullptr)
            {
              popup_titlebar_reply(c->titlebar, c->state, id, "null");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_Maximize",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<PopupTitlebarCtx *>(arg);
            if (c != nullptr && c->hwnd != nullptr)
            {
              ShowWindow(c->hwnd, IsZoomed(c->hwnd) != FALSE ? SW_RESTORE : SW_MAXIMIZE);
            }
            if (c != nullptr && c->titlebar != nullptr && id != nullptr)
            {
              popup_titlebar_reply(c->titlebar, c->state, id, "null");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_QueryMaximized",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<PopupTitlebarCtx *>(arg);
            const bool maxd = c != nullptr && c->hwnd != nullptr && IsZoomed(c->hwnd) != FALSE;
            if (c != nullptr && c->titlebar != nullptr && id != nullptr)
            {
              popup_titlebar_reply(c->titlebar, c->state, id, maxd ? "true" : "false");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "LaVista_Close",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<PopupTitlebarCtx *>(arg);
            if (c != nullptr && c->hwnd != nullptr)
            {
              (void) PostMessageW(c->hwnd, WM_CLOSE, 0, 0);
            }
            if (c != nullptr && c->titlebar != nullptr && id != nullptr)
            {
              popup_titlebar_reply(c->titlebar, c->state, id, "null");
            }
          },
          ctx);
      (void) webview_bind(
          tb, "startWindowDrag",
          +[](const char *id, const char *, void *arg) {
            auto *c = static_cast<PopupTitlebarCtx *>(arg);
            if (c != nullptr && c->hwnd != nullptr)
            {
              // Feign a caption click so Windows runs its mouse-tracking move loop (mirror
              // platform_start_window_drag). Release the webview's mousedown capture first.
              ReleaseCapture();
              (void) PostMessageW(c->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, static_cast<LPARAM>(GetMessagePos()));
            }
            if (c != nullptr && c->titlebar != nullptr && id != nullptr)
            {
              popup_titlebar_reply(c->titlebar, c->state, id, "null");
            }
          },
          ctx);

      // No hamburger (popups have no application menu); inline the current theme colours so the
      // bar paints correctly on first frame; empty title — it arrives via DocumentTitleChanged.
      auto html_res =
          build_default_titlebar_html(String(""), g_popup_titlebar_icon_path, g_popup_titlebar_theme,
                                      /*show_menu_button=*/false, g_popup_titlebar_bg, g_popup_titlebar_fg,
                                      g_popup_titlebar_border);
      if (html_res.is_ok())
      {
        // Wrap the fragment in a minimal full document (margin:0 so the bar fills the strip) —
        // same shell wrap_titlebar_html_body applies for the main window.
        String doc = String("<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
                            "<style>html,body{margin:0;padding:0;width:100%;height:100%;overflow:hidden;}"
                            "</style></head><body>") +
                     std::move(html_res).unwrap() + "</body></html>";
        // window==nullptr: popups aren't Window_T, so capture the temp path here and delete it
        // in WM_DESTROY (Window_T::temp_files can't track it).
        (void) load_inline_html_into_webview(nullptr, tb, std::move(doc), &state->titlebar_temp_html);
      }

      // Whole-bar drag region. This is the same mousedown-installer shape the main window builds
      // in configure_movable_drag_strip (window_management.cpp:219-233), hardcoded to the full
      // region {0,0..100,100} since a popup bar is entirely draggable (the button exclusion
      // selector comes free). Keep the region/exclusion logic in sync with that source if it
      // changes there. init covers the load; eval covers the already-navigated page — idempotent.
      static constexpr char DRAG_JS[] =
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
      (void) webview_init(tb, DRAG_JS);
      (void) webview_eval(tb, DRAG_JS);

      // Seed the current document title in case the workbench set it before the bar existed;
      // later changes arrive via PopupTitleChangedHandler.
      if (state->core != nullptr)
      {
        LPWSTR current_title = nullptr;
        if (SUCCEEDED(state->core->get_DocumentTitle(&current_title)) && current_title != nullptr)
        {
          set_popup_titlebar_title(tb, current_title);
          CoTaskMemFree(current_title);
        }
      }

      popup_layout(hwnd, state);
    }

    auto CALLBACK popup_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) -> LRESULT
    {
      auto *const state = reinterpret_cast<PopupState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
      switch (msg)
      {
        case WM_ERASEBKGND:
          return 1;
        case WM_LAVISTA_POPUP_INIT_TITLEBAR:
          create_popup_titlebar(hwnd, state);
          return 0;
        case WM_SIZE:
          popup_layout(hwnd, state);
          // Native maximize/restore (Win+arrow, Aero snap, caption double-click) doesn't click
          // the HTML maximize button, so refresh the max/restore glyph here on those transitions.
          if ((wparam == SIZE_MAXIMIZED || wparam == SIZE_RESTORED) && state != nullptr &&
              state->titlebar_webview != nullptr)
          {
            (void) webview_eval(state->titlebar_webview, "if(window.lavistaSyncMaxIcon)window.lavistaSyncMaxIcon();");
          }
          return 0;
        case WM_MOVE:
          if (state != nullptr)
          {
            if (state->controller != nullptr)
            {
              (void) state->controller->NotifyParentWindowPositionChanged();
            }
            if (state->titlebar_webview != nullptr)
            {
              void *const raw = webview_get_native_handle(state->titlebar_webview,
                                                          WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
              if (raw != nullptr)
              {
                (void) static_cast<ICoreWebView2Controller *>(raw)->NotifyParentWindowPositionChanged();
              }
            }
          }
          return 0;
        case WM_DPICHANGED:
        {
          const RECT *const suggested = reinterpret_cast<RECT *>(lparam);
          if (suggested != nullptr)
          {
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
          }
          return 0;
        }
        case WM_NCCALCSIZE:
        {
          if (wparam != TRUE)
          {
            return DefWindowProcW(hwnd, msg, wparam, lparam);
          }

          /* Borderless-but-resizable window (mirrors the main window, see the
           * WM_NCCALCSIZE handler in window_platform_win64.cpp): keep the OS sizing frame
           * (left/right/bottom edges + corners resize natively, Windows paints its thin
           * border), but reclaim the top frame so our custom title-bar webview reaches the
           * very top edge instead of leaving a native caption strip there. */
          auto *const params = reinterpret_cast<NCCALCSIZE_PARAMS *>(lparam);
          const LONG requested_top = params->rgrc[0].top;

          // Let Windows compute the default client rect (removes caption + all sizing borders).
          const LRESULT ret = DefWindowProcW(hwnd, msg, wparam, lparam);
          if (ret != 0)
          {
            return ret;
          }

          if (IsZoomed(hwnd) != FALSE)
          {
            // Maximized: a thick-frame window is sized to the work area expanded by the frame on
            // every side, so the default client already sits within the work area (taskbar stays
            // visible). Just drop the caption inset by re-adding the frame height to the top.
            params->rgrc[0].top =
                requested_top + GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
          }
          else
          {
            // Restored: reclaim the full top frame so the title bar meets the top edge.
            params->rgrc[0].top = requested_top;
          }
          return 0;
        }
        case WM_CLOSE:
          // Route the native close (title-bar button, Alt+F4, OS close) through the page so the
          // aux window runs its pagehide/unload lifecycle — the workbench moves/closes the floated
          // editors, exactly as when the float is closed from VS Code's own UI (which also calls
          // window.close()). The page's window.close() fires WindowCloseRequested →
          // PopupCloseRequestedHandler → request_popup_destroy. A watchdog timer requests the
          // same quiescent teardown if the page never closes (e.g. a hung renderer).
          if (state != nullptr && state->core != nullptr && !state->close_requested)
          {
            state->close_requested = true;
            (void) state->core->ExecuteScript(L"window.close()", nullptr);
            SetTimer(hwnd, POPUP_CLOSE_FALLBACK_TIMER_ID, POPUP_CLOSE_FALLBACK_TIMEOUT_MS, nullptr);
            return 0;
          }
          request_popup_destroy(hwnd);
          return 0;
        case WM_TIMER:
          if (wparam == POPUP_CLOSE_FALLBACK_TIMER_ID)
          {
            KillTimer(hwnd, POPUP_CLOSE_FALLBACK_TIMER_ID);
            request_popup_destroy(hwnd);
            return 0;
          }
          break;
        case WM_LAVISTA_POPUP_CLOSE_REQUESTED:
          // The page closed itself (WindowCloseRequested); the handler deferred here so
          // the teardown's nested pump runs on the normal loop, where WebView2 can still
          // deliver the completions it waits on.
          KillTimer(hwnd, POPUP_CLOSE_FALLBACK_TIMER_ID);
          request_popup_destroy(hwnd);
          return 0;
        case WM_LAVISTA_POPUP_DESTROY_QUIESCENT:
          if (state == nullptr || state->titlebar_webview == nullptr ||
              (state->titlebar_quiescence_stage == 3 && state->titlebar_reply_dispatches_pending == 0))
          {
            if (state != nullptr && state->titlebar_webview != nullptr)
            {
              const webview_error_t destroyed = webview_destroy(state->titlebar_webview);
              if (WEBVIEW_FAILED(destroyed))
              {
                // Keep the popup HWND, engine, and PopupState alive so another
                // close request can retry without exposing freed callback state.
                return 0;
              }
              state->titlebar_webview = nullptr;
              state->titlebar_ctx.titlebar = nullptr;
            }
            DestroyWindow(hwnd);
          }
          return 0;
        case WM_DESTROY:
          if (state != nullptr)
          {
            KillTimer(hwnd, POPUP_CLOSE_FALLBACK_TIMER_ID); // no-op if never armed / already fired
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            state->titlebar_ctx.hwnd = nullptr; // poison callbacks before this HWND value can be reused
            g_popups.erase(std::remove(g_popups.begin(), g_popups.end(), state), g_popups.end());
            if (state->titlebar_webview != nullptr)
            {
              const webview_error_t destroyed = webview_destroy(state->titlebar_webview);
              if (WEBVIEW_FAILED(destroyed))
              {
                // An external native destruction bypassed the normal pre-destroy
                // barrier. The HWND is already gone, so retain the state/engine
                // allocation as a fail-closed quarantine rather than freeing a
                // raw callback argument that the engine may still reference.
                return 0;
              }
              state->titlebar_webview = nullptr;
              state->titlebar_ctx.titlebar = nullptr;
            }
            if (!state->titlebar_temp_html.empty())
            {
              std::error_code ec;
              filesystem::fs::remove(state->titlebar_temp_html, ec);
            }
            if (state->core != nullptr)
            {
              (void) state->core->remove_WindowCloseRequested(state->close_token);
              (void) state->core->remove_DocumentTitleChanged(state->title_token);
              state->core->Release();
            }
            if (state->controller != nullptr)
            {
              (void) state->controller->Close();
              state->controller->Release();
            }
            delete state;
          }
          return 0;
        default:
          break;
      }
      return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    auto ensure_popup_window_class_registered() -> void
    {
      static bool registered = false;
      if (registered)
      {
        return;
      }
      WNDCLASSEXW wc{};
      wc.cbSize = sizeof(wc);
      wc.style = CS_HREDRAW | CS_VREDRAW;
      wc.lpfnWndProc = popup_wnd_proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
      wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
      wc.lpszClassName = POPUP_WINDOW_CLASS;
      // First icon group in the executable (the app icon), if any.
      wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
      RegisterClassExW(&wc);
      registered = true;
    }

    /** JS `window.close()` inside a popup -> destroy its native window. */
    class PopupCloseRequestedHandler : public ICoreWebView2WindowCloseRequestedEventHandler
    {
    public:
      PopupCloseRequestedHandler(HWND hwnd, PopupState *state) : hwnd_(hwnd), state_(state) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2WindowCloseRequestedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2WindowCloseRequestedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }

      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG c = InterlockedDecrement(&ref_);
        if (c == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(c);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *, IUnknown *) -> HRESULT override
      {
        if (IsWindow(hwnd_) &&
            GetWindowLongPtrW(hwnd_, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(state_))
        {
          // Defer to the normal message loop; see WM_LAVISTA_POPUP_CLOSE_REQUESTED.
          // Calling request_popup_destroy here ran webview_unbind's nested pump inside
          // this WebView2 callback and deadlocked the UI thread.
          (void) PostMessageW(hwnd_, WM_LAVISTA_POPUP_CLOSE_REQUESTED, 0, 0);
        }
        return S_OK;
      }

    private:
      LONG ref_ = 1;
      HWND hwnd_ = nullptr;
      PopupState *state_ = nullptr;
    };

    /** Keeps the popup's native caption AND host title-bar text in sync with its document.title. */
    class PopupTitleChangedHandler : public ICoreWebView2DocumentTitleChangedEventHandler
    {
    public:
      PopupTitleChangedHandler(HWND hwnd, PopupState *state) : hwnd_(hwnd), state_(state) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2DocumentTitleChangedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2DocumentTitleChangedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }

      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG c = InterlockedDecrement(&ref_);
        if (c == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(c);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *sender, IUnknown *) -> HRESULT override
      {
        LPWSTR title = nullptr;
        if (sender != nullptr && SUCCEEDED(sender->get_DocumentTitle(&title)) && title != nullptr)
        {
          if (IsWindow(hwnd_) &&
              GetWindowLongPtrW(hwnd_, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(state_))
          {
            SetWindowTextW(hwnd_, title); // taskbar / alt-tab
            // Also update the host title bar's centred text.
            set_popup_titlebar_title(state_->titlebar_webview, title);
          }
          CoTaskMemFree(title);
        }
        return S_OK;
      }

    private:
      LONG ref_ = 1;
      HWND hwnd_ = nullptr;
      PopupState *state_ = nullptr;
    };

    /**
     * Handles WebView2 `NewWindowRequested` (window.open / target=_blank) -- this platform's
     * new-window engine hook. Defers to the one shared decision (nav_policy::decide,
     * NavKind::NewWindow -- contract Phase 2b): a blank open becomes a real native window
     * (open_webview2_popup), web/mail links go to the OS default browser, and anything else
     * is forwarded to the SPA as a `lavista-open-uri` event for the workbench to open (e.g.
     * an editor tab). A bare WebView2 popup is never allowed.
     */
    class NewWindowRequestedHandler : public ICoreWebView2NewWindowRequestedEventHandler
    {
    public:
      explicit NewWindowRequestedHandler(Window window) : window_(window) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NewWindowRequestedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2NewWindowRequestedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }

      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG c = InterlockedDecrement(&ref_);
        if (c == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(c);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *args)
          -> HRESULT override
      {
        if (args == nullptr)
        {
          return S_OK;
        }

        LPWSTR uri = nullptr;
        const bool have_uri = SUCCEEDED(args->get_Uri(&uri)) && uri != nullptr;
        const String uri_utf8 = have_uri ? win64_utf16_to_utf8(uri) : String();

        const String origin = platform_spa_origin_prefix();
        const nav_policy::Context ctx{std::string_view(origin.c_str(), origin.size())};
        const nav_policy::Verdict verdict = nav_policy::decide(
            ctx, nav_policy::NavKind::NewWindow, std::string_view(uri_utf8.c_str(), uri_utf8.size()));

        switch (verdict)
        {
        case nav_policy::Verdict::OpenNativePopup:
          // Blank popups back the SPA's window.open('about:blank') -- VS Code auxiliary
          // (floating editor) windows. Host them in a real native window.
          if (have_uri)
          {
            CoTaskMemFree(uri);
          }
          if (!open_webview2_popup(window_, sender, args))
          {
            (void) args->put_Handled(TRUE); // hosting failed: still no bare WebView2 popup
          }
          return S_OK;
        case nav_policy::Verdict::OpenOsBrowser:
          (void) args->put_Handled(TRUE); // never let WebView2 open a bare popup window
          if (have_uri)
          {
            (void) ShellExecuteW(nullptr, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
          }
          break;
        case nav_policy::Verdict::DispatchOpenUri:
        default:
          (void) args->put_Handled(TRUE); // never let WebView2 open a bare popup window
          if (have_uri && window_ != nullptr && window_ptr(window_)->webview != nullptr)
          {
            const String pct = win64_percent_encode(uri_utf8);
            String js =
                String("try{window.dispatchEvent(new CustomEvent('lavista-open-uri',{detail:decodeURIComponent('");
            js += pct;
            js += "')}));}catch(e){}";
            (void) webview_eval(window_ptr(window_)->webview, js.c_str());
          }
          break;
        }
        if (have_uri)
        {
          CoTaskMemFree(uri);
        }
        return S_OK;
      }

    private:
      LONG ref_ = 1;
      Window window_ = nullptr;
    };

    /**
     * Handles WebView2 `NavigationStarting` -- this platform's TOP-LEVEL (main-frame)
     * navigation hook. WebView2 raises this only for the main frame (iframe navigations
     * fire the separate FrameNavigationStarting, which is intentionally not hooked), so
     * webview/media-preview iframes are unaffected. It defers to the same shared decision
     * as every platform (nav_policy::decide, NavKind::TopLevel -- contract Phase 2b): the
     * SPA's own origin, about:, and backend loopback asset routes proceed untouched;
     * external http(s)/mailto is cancelled and opened in the OS browser; a file:// (drop)
     * navigation or an unknown scheme is cancelled outright. Before Phase 2b win64 had no
     * top-level navigation policy at all (it relied on Chromium refusing file: from the
     * https SPA origin); this makes the single model real on all three engines.
     */
    class NavigationStartingHandler : public ICoreWebView2NavigationStartingEventHandler
    {
    public:
      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NavigationStartingEventHandler)
        {
          *ppv = static_cast<ICoreWebView2NavigationStartingEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }

      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG c = InterlockedDecrement(&ref_);
        if (c == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(c);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT override
      {
        if (args == nullptr)
        {
          return S_OK;
        }
        LPWSTR uri = nullptr;
        if (FAILED(args->get_Uri(&uri)) || uri == nullptr)
        {
          return S_OK;
        }
        const String uri_utf8 = win64_utf16_to_utf8(uri);
        const String origin = platform_spa_origin_prefix();
        const nav_policy::Context ctx{std::string_view(origin.c_str(), origin.size())};
        switch (nav_policy::decide(ctx, nav_policy::NavKind::TopLevel,
                                   std::string_view(uri_utf8.c_str(), uri_utf8.size())))
        {
        case nav_policy::Verdict::OpenOsBrowser:
          (void) args->put_Cancel(TRUE);
          (void) ShellExecuteW(nullptr, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
          break;
        case nav_policy::Verdict::Deny:
          (void) args->put_Cancel(TRUE);
          break;
        case nav_policy::Verdict::AllowInPlace:
        default:
          break; // proceed: the SPA origin, about:, and backend loopback routes
        }
        CoTaskMemFree(uri);
        return S_OK;
      }

    private:
      LONG ref_ = 1;
    };

    /** Native-app settings + background for a popup's raw controller (the webview_t
     *  helpers below can't be reused: popups aren't wrapped by the vendored library). */
    auto apply_popup_webview_settings(ICoreWebView2 *core, ICoreWebView2Controller *controller) -> void
    {
      ICoreWebView2Settings *settings = nullptr;
      if (SUCCEEDED(core->get_Settings(&settings)) && settings != nullptr)
      {
        (void) settings->put_AreDefaultContextMenusEnabled(FALSE);
        (void) settings->put_IsZoomControlEnabled(FALSE);
        (void) settings->put_IsStatusBarEnabled(FALSE);
        ICoreWebView2Settings3 *settings3 = nullptr;
        if (SUCCEEDED(settings->QueryInterface(IID_ICoreWebView2Settings3, reinterpret_cast<void **>(&settings3))) &&
            settings3 != nullptr)
        {
          (void) settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
          settings3->Release();
        }
        settings->Release();
      }

      ICoreWebView2Controller2 *controller2 = nullptr;
      if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void **>(&controller2))) &&
          controller2 != nullptr)
      {
        COREWEBVIEW2_COLOR bg{};
        bg.A = 255;
        bg.R = 0x47;
        bg.G = 0x55;
        bg.B = 0x69;
        (void) controller2->put_DefaultBackgroundColor(bg);
        controller2->Release();
      }
    }

    /** Finishes popup creation once the raw controller is ready, then completes the
     *  NewWindowRequested deferral so the renderer's window.open resolves. */
    class PopupControllerCompletedHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler
    {
    public:
      PopupControllerCompletedHandler(Window parent, HWND hwnd, PopupState *state,
                                      ICoreWebView2NewWindowRequestedEventArgs *args, ICoreWebView2Deferral *deferral)
          : parent_(parent), hwnd_(hwnd), state_(state), args_(args), deferral_(deferral)
      {
        args_->AddRef();
        deferral_->AddRef();
      }

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)
        {
          *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }

      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG c = InterlockedDecrement(&ref_);
        if (c == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(c);
      }

      auto STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller *controller) -> HRESULT override
      {
        // The user may have closed the popup while the controller was being created; the
        // window's PopupState is gone in that case (WM_DESTROY freed it).
        if (!IsWindow(hwnd_) ||
            GetWindowLongPtrW(hwnd_, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(state_))
        {
          if (controller != nullptr)
          {
            (void) controller->Close();
          }
          deferral_->Complete();
          return S_OK;
        }
        if (FAILED(result) || controller == nullptr)
        {
          deferral_->Complete();
          DestroyWindow(hwnd_);
          return S_OK;
        }

        ICoreWebView2 *core = nullptr;
        if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
        {
          deferral_->Complete();
          DestroyWindow(hwnd_);
          return S_OK;
        }

        controller->AddRef();
        state_->controller = controller; // released in WM_DESTROY
        state_->core = core;             // owns the get_CoreWebView2 ref; released in WM_DESTROY

        apply_popup_webview_settings(core, controller);

        // Popups (floating-editor windows) are about:blank shells scripted by the
        // opener; the stylesheets/fonts they clone reference the SPA origin, so
        // the popup webview must serve that origin the same way the main window
        // does. Pack mode -> register the pack handler on this core; disk/dev
        // mode -> re-apply the parent's folder mapping. (webview_create for the
        // popup's title bar runs later on the message loop; this is the content
        // core.)
        if (active_bundle_pack() != nullptr)
        {
          (void) register_spa_handler_on_core(core, std::wstring());
        }
        else if (!g_spa_bundle_folder.empty())
        {
          ICoreWebView2_3 *core3 = nullptr;
          if (SUCCEEDED(core->QueryInterface(IID_ICoreWebView2_3, reinterpret_cast<void **>(&core3))) &&
              core3 != nullptr)
          {
            (void) core3->SetVirtualHostNameToFolderMapping(SPA_VIRTUAL_HOST_NAME_W, g_spa_bundle_folder.c_str(),
                                                            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY);
            core3->Release();
          }
        }

        auto *const close_handler = new PopupCloseRequestedHandler(hwnd_, state_);
        (void) core->add_WindowCloseRequested(close_handler, &state_->close_token);
        close_handler->Release();

        auto *const title_handler = new PopupTitleChangedHandler(hwnd_, state_);
        (void) core->add_DocumentTitleChanged(title_handler, &state_->title_token);
        title_handler->Release();

        // Route the popup's own new-window requests (links, nested window.open) exactly
        // like the parent's; events dispatched into the parent SPA window.
        auto *const new_window_handler = new NewWindowRequestedHandler(parent_);
        EventRegistrationToken new_window_token{};
        (void) core->add_NewWindowRequested(new_window_handler, &new_window_token);
        new_window_handler->Release();

        (void) controller->put_IsVisible(TRUE);
        // Position content in the reserved region (below the title-bar strip). The title bar
        // itself is created just after, from a posted message (see below).
        popup_layout(hwnd_, state_);

        (void) args_->put_NewWindow(core);
        (void) args_->put_Handled(TRUE);
        deferral_->Complete();

        // Create the host title bar on the message loop, not here: webview_create pumps a
        // nested loop and must not run inside this WebView2 completion callback.
        (void) PostMessageW(hwnd_, WM_LAVISTA_POPUP_INIT_TITLEBAR, 0, 0);
        return S_OK;
      }

    private:
      ~PopupControllerCompletedHandler()
      {
        args_->Release();
        deferral_->Release();
      }

      LONG ref_ = 1;
      Window parent_ = nullptr;
      HWND hwnd_ = nullptr;
      PopupState *state_ = nullptr;
      ICoreWebView2NewWindowRequestedEventArgs *args_ = nullptr;
      ICoreWebView2Deferral *deferral_ = nullptr;
    };

    auto open_webview2_popup(Window parent, ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *args)
        -> bool
    {
      if (sender == nullptr)
      {
        return false;
      }

      ICoreWebView2_2 *core2 = nullptr;
      if (FAILED(sender->QueryInterface(IID_ICoreWebView2_2, reinterpret_cast<void **>(&core2))) || core2 == nullptr)
      {
        return false;
      }
      ICoreWebView2Environment *environment = nullptr;
      const HRESULT env_hr = core2->get_Environment(&environment);
      core2->Release();
      if (FAILED(env_hr) || environment == nullptr)
      {
        return false;
      }

      // Content size/position from the window.open feature string, when provided.
      int x = CW_USEDEFAULT;
      int y = CW_USEDEFAULT;
      int width = 1024;
      int height = 768;
      ICoreWebView2WindowFeatures *features = nullptr;
      if (SUCCEEDED(args->get_WindowFeatures(&features)) && features != nullptr)
      {
        BOOL has = FALSE;
        UINT32 value = 0;
        if (SUCCEEDED(features->get_HasSize(&has)) && has == TRUE)
        {
          if (SUCCEEDED(features->get_Width(&value)) && value > 0)
          {
            width = static_cast<int>(value);
          }
          if (SUCCEEDED(features->get_Height(&value)) && value > 0)
          {
            height = static_cast<int>(value);
          }
        }
        has = FALSE;
        if (SUCCEEDED(features->get_HasPosition(&has)) && has == TRUE)
        {
          if (SUCCEEDED(features->get_Left(&value)))
          {
            x = static_cast<int>(value);
          }
          if (SUCCEEDED(features->get_Top(&value)))
          {
            y = static_cast<int>(value);
          }
        }
        features->Release();
      }

      ensure_popup_window_class_registered();

      // The requested size is the CONTENT size (the area below the title bar). Because the
      // window is frameless at the top (WM_NCCALCSIZE reclaims the caption + top border into
      // the client), AdjustWindowRect's caption/top-border inset would overshoot — the client
      // is only inset by the sizing frame on the left/right/bottom. So size the outer rect by
      // hand: client = content + titlebar strip; outer = client + side/bottom frame only.
      const int frame_x = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
      const int frame_y = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
      const int outer_w = width + 2 * frame_x;
      const int outer_h = height + POPUP_TITLEBAR_HEIGHT_PX + frame_y;

      HWND hwnd = CreateWindowExW(0, POPUP_WINDOW_CLASS, L"",
                                  WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, x, y,
                                  outer_w, outer_h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
      if (hwnd == nullptr)
      {
        environment->Release();
        return false;
      }

      // Force the frameless WM_NCCALCSIZE to take effect for the INITIAL frame — without this
      // Windows still draws the native caption until the first resize, so a freshly dragged-out
      // popup shows the OS title bar on top of our host bar (two title bars). Extend the frame
      // 1px so DWM keeps the drop shadow + thin border. Mirrors platform_create_window.
      const MARGINS shadow_margins{0, 0, 1, 0};
      (void) DwmExtendFrameIntoClientArea(hwnd, &shadow_margins);
      SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

      // Match the app's frame/caption theme (dark caption on Windows 10, exact
      // workbench titleBar colours on Windows 11) instead of the stock white frame.
      platform_apply_frame_theme_to_native_handle(hwnd);

      ICoreWebView2Deferral *deferral = nullptr;
      if (FAILED(args->GetDeferral(&deferral)) || deferral == nullptr)
      {
        DestroyWindow(hwnd);
        environment->Release();
        return false;
      }

      auto *const state = new PopupState();
      g_popups.push_back(state); // removed in WM_DESTROY
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

      auto *const completed = new PopupControllerCompletedHandler(parent, hwnd, state, args, deferral);
      const HRESULT create_hr = environment->CreateCoreWebView2Controller(hwnd, completed);
      environment->Release();
      if (FAILED(create_hr))
      {
        // The completion handler will never be invoked: complete the deferral ourselves
        // (window.open then resolves to null) and tear the window down.
        deferral->Complete();
        completed->Release();
        deferral->Release();
        DestroyWindow(hwnd);
        return false;
      }
      completed->Release(); // CreateCoreWebView2Controller holds its own reference
      deferral->Release();  // the completion handler holds its own reference
      return true;
    }
  } // namespace

  auto apply_webview2_default_background(webview_t w) -> void
  {
    if (w == nullptr)
    {
      return;
    }
    void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return;
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2Controller2 *controller2 = nullptr;
    if (FAILED(controller->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void **>(&controller2))) ||
        controller2 == nullptr)
    {
      return;
    }
    COREWEBVIEW2_COLOR bg{};
    bg.A = 255;
    bg.R = 0x47;
    bg.G = 0x55;
    bg.B = 0x69;
    (void) controller2->put_DefaultBackgroundColor(bg);
    controller2->Release();
  }

  // S5 3C (C4 carry): reject external OS drops on a webview. Applied to titlebar/chrome webviews
  // where no external-drop capture runs -- a file dropped on the title bar should be inert, not
  // navigate the chrome page. The content webview keeps AllowExternalDrop=TRUE (approach e).
  auto apply_webview2_no_external_drop(webview_t w) -> void
  {
    if (w == nullptr)
    {
      return;
    }
    void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return;
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2Controller4 *controller4 = nullptr;
    if (SUCCEEDED(controller->QueryInterface(IID_ICoreWebView2Controller4, reinterpret_cast<void **>(&controller4))) &&
        controller4 != nullptr)
    {
      (void) controller4->put_AllowExternalDrop(FALSE);
      controller4->Release();
    }
  }

  namespace
  {
    // External file drop (S4 3B, approach e). WebView2 keeps AllowExternalDrop=TRUE (default); the
    // renderer intercepts the DOM drop (capture phase, external file drags only), preventDefaults it
    // (no SPA navigation), and re-posts the dropped items' File objects via
    // chrome.webview.postMessageWithAdditionalObjects. Here the host reads their real OS paths
    // (ICoreWebView2File::get_Path — works for files AND folders), hands the raw path list to the
    // embedder's resolver (Axiom's resolve_external_drop: the doc 05 security matrix + the generated
    // shell.externalDrop payload), and dispatches the resulting payload to the renderer as a
    // lavista-external-drop CustomEvent, which reuses the existing workbench drop targets. Internal
    // DND and text drags stay on the native DOM path (this only fires for external file drags).
    ExternalFileDropResolver g_external_file_drop_resolver;

    auto parse_uint_field(const wchar_t *json, const wchar_t *key) -> unsigned
    {
      const wchar_t *p = wcsstr(json, key);
      if (p == nullptr) { return 0; }
      p += wcslen(key);
      return static_cast<unsigned>(wcstoul(p, nullptr, 10));
    }

    class ExternalFileDropCapture final : public ICoreWebView2WebMessageReceivedEventHandler
    {
    public:
      explicit ExternalFileDropCapture(webview_t w) : webview_(w) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (riid == __uuidof(IUnknown) || riid == IID_ICoreWebView2WebMessageReceivedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2WebMessageReceivedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) { delete this; }
        return static_cast<ULONG>(r);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT override
      {
        LPWSTR msg = nullptr;
        if (FAILED(args->TryGetWebMessageAsString(&msg)) || msg == nullptr) { return S_OK; }
        const bool ours = wcsstr(msg, L"lavista.externalDrop") != nullptr;
        if (!ours)
        {
          ::CoTaskMemFree(msg);
          return S_OK; // not our message; webview.h's own handler routes RPC binds (no "method" -> ignored)
        }
        const unsigned x = parse_uint_field(msg, L"\"x\":");
        const unsigned y = parse_uint_field(msg, L"\"y\":");
        ::CoTaskMemFree(msg);

        // Read the posted File objects' real OS paths (ICoreWebView2File::get_Path; files + folders).
        std::vector<std::wstring> paths;
        ICoreWebView2WebMessageReceivedEventArgs2 *args2 = nullptr;
        if (SUCCEEDED(args->QueryInterface(IID_ICoreWebView2WebMessageReceivedEventArgs2,
                                           reinterpret_cast<void **>(&args2))) &&
            args2 != nullptr)
        {
          ICoreWebView2ObjectCollectionView *objs = nullptr;
          if (SUCCEEDED(args2->get_AdditionalObjects(&objs)) && objs != nullptr)
          {
            UINT count = 0;
            (void) objs->get_Count(&count);
            for (UINT i = 0; i < count; ++i)
            {
              IUnknown *unk = nullptr;
              if (FAILED(objs->GetValueAtIndex(i, &unk)) || unk == nullptr) { continue; }
              ICoreWebView2File *file = nullptr;
              if (SUCCEEDED(unk->QueryInterface(IID_ICoreWebView2File, reinterpret_cast<void **>(&file))) &&
                  file != nullptr)
              {
                LPWSTR path = nullptr;
                if (SUCCEEDED(file->get_Path(&path)) && path != nullptr && path[0] != L'\0')
                {
                  paths.emplace_back(path);
                }
                if (path != nullptr) { ::CoTaskMemFree(path); }
                file->Release();
              }
              unk->Release();
            }
            objs->Release();
          }
          args2->Release();
        }

        // Resolve host-side (security matrix + protocol payload) and dispatch to the renderer, which
        // synthesizes the drop at (x,y) and reuses the existing workbench drop targets. The
        // test-adapter injection (inject_external_file_drop) enters this SAME shared tail, so the
        // gate exercises the identical resolver + dispatch, only skipping the DOM->get_Path hop.
        (void) resolve_and_dispatch_external_drop(webview_, x, y, paths);
        return S_OK;
      }

    private:
      webview_t webview_;
      LONG ref_{1};
    };

    auto install_external_file_drop_capture(webview_t w, ICoreWebView2 *core) -> void
    {
      auto *handler = new ExternalFileDropCapture(w);
      EventRegistrationToken token{};
      (void) core->add_WebMessageReceived(handler, &token);
      handler->Release(); // add_WebMessageReceived holds its own reference on success
    }
  } // namespace

  auto set_external_drop_resolver(ExternalFileDropResolver resolver) -> void
  {
    g_external_file_drop_resolver = std::move(resolver);
  }

  auto resolve_and_dispatch_external_drop(webview_t w, unsigned x, unsigned y,
                                          const std::vector<std::wstring> &paths) -> std::string
  {
    if (paths.empty() || w == nullptr) { return {}; }
    if (!g_external_file_drop_resolver)
    {
      au::auxid::get_thread_logger().warn("[external-drop] no resolver registered; dropped {} path(s)",
                                          paths.size());
      return {};
    }
    char win_id[40];
    std::snprintf(win_id, sizeof(win_id), "win-%llx",
                  static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(w)));
    const std::string payload = g_external_file_drop_resolver(win_id, x, y, paths);
    if (payload.empty()) { return {}; } // resolver rejected / host-bug guard (already logged there)

    const String pct = win64_percent_encode(String(payload.c_str()));
    String js = String("try{window.dispatchEvent(new CustomEvent('lavista-external-drop',{detail:decodeURIComponent('");
    js += pct;
    js += "')}));}catch(e){}";
    (void) webview_eval(w, js.c_str());
    return payload;
  }

  // Catches an OS file drop on the page (capture phase, so before any page handler) and posts the
  // dropped File objects to the host, which reads their real paths (ExternalFileDropCapture above).
  // Only drags carrying files from outside count; drags within the page are left alone. dragover
  // has to be cancelled too, or WebView2 never fires drop and instead opens the file in the view.
  // WebView2 refuses File objects that are not on disk (a page can build one and fake a drop); those
  // are swallowed, as there is nothing for the host to resolve.
  static constexpr const char *EXTERNAL_DROP_CAPTURE_JS =
      "(()=>{const v=window.chrome&&window.chrome.webview;"
      "if(!v||typeof v.postMessageWithAdditionalObjects!=='function'||window.__lavistaDropCapture)return;"
      "window.__lavistaDropCapture=true;"
      "const files=(e)=>!!e.dataTransfer&&Array.prototype.indexOf.call(e.dataTransfer.types||[],'Files')>=0;"
      "window.addEventListener('dragover',(e)=>{if(files(e))e.preventDefault();},true);"
      "window.addEventListener('drop',(e)=>{if(!files(e))return;e.preventDefault();e.stopPropagation();"
      "const list=Array.from(e.dataTransfer.files||[]);if(!list.length)return;"
      "try{v.postMessageWithAdditionalObjects(JSON.stringify({type:'lavista.externalDrop',"
      "x:Math.max(0,Math.round(e.clientX)),y:Math.max(0,Math.round(e.clientY))}),list);}catch(_){}},true);})();";

  auto apply_webview2_native_app_settings(webview_t w) -> void
  {
    if (w == nullptr)
    {
      return;
    }
    void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return;
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2 *core = nullptr;
    if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
    {
      return;
    }
    ICoreWebView2Settings *settings = nullptr;
    if (SUCCEEDED(core->get_Settings(&settings)) && settings != nullptr)
    {
      (void) settings->put_AreDefaultContextMenusEnabled(FALSE);

      (void) settings->put_IsZoomControlEnabled(FALSE);

      ICoreWebView2Settings3 *settings3 = nullptr;
      if (SUCCEEDED(settings->QueryInterface(IID_ICoreWebView2Settings3, reinterpret_cast<void **>(&settings3))) &&
          settings3 != nullptr)
      {
        (void) settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        settings3->Release();
      }
      settings->Release();
    }

    install_external_file_drop_capture(w, core); // S4 3B: external file drop via WebMessage paths
    core->Release();
    // The page half of the capture: every document gets it, so an app's page needs no code of its
    // own for OS file drops to arrive as lavista-external-drop, the same as on macOS and Linux.
    (void) webview_init(w, EXTERNAL_DROP_CAPTURE_JS);
  }

  // ---- D2 renderer/webview death detection (WebView2 ProcessFailed) -----------------------------
  namespace
  {
    // Pure: map a WebView2 RENDER-process ProcessFailed (kind + optional reason) to a
    // RendererDeathReason underlying value (0=Crashed 1=KilledByOom 2=Unresponsive). The caller has
    // already established `kind` is a render-process failure.
    auto map_webview2_render_failure(COREWEBVIEW2_PROCESS_FAILED_KIND kind,
                                     COREWEBVIEW2_PROCESS_FAILED_REASON reason, bool have_reason) -> u8
    {
      if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE)
      {
        return 2; // RendererDeathReason::Unresponsive
      }
      if (have_reason && reason == COREWEBVIEW2_PROCESS_FAILED_REASON_OUT_OF_MEMORY)
      {
        return 1; // RendererDeathReason::KilledByOom
      }
      return 0; // RendererDeathReason::Crashed
    }

    // True only for the content renderer's OWN death: a main render-process exit or hang. Browser,
    // GPU, utility and plugin process failures are deliberately excluded -- a browser-process death
    // takes the whole app down (the host crash-watcher supervisor covers that), and the others are
    // recoverable and are not a renderer death.
    auto webview2_process_failed_is_render_death(COREWEBVIEW2_PROCESS_FAILED_KIND kind) -> bool
    {
      return kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
             kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE;
    }

    /* Drag-out must not look like a browser download.
     *
     * The win64 drag-out lane hands Chromium a DownloadURL pointing at the SPA's own
     * __lavista_drag__ route, and WebView2 materialises the dropped file by DOWNLOADING
     * it. That is the mechanism working -- but it also drags Edge's entire download
     * experience into a native app: the Downloads flyout appears, a "download finished"
     * notification pops, and SmartScreen asks whether to keep a file the user already
     * owns ("xmain.py could harm your device"). Dragging your own file out of your own
     * editor should never produce a malware prompt.
     *
     * Handling DownloadStarting and marking it Handled suppresses the default download
     * UI while the download itself still proceeds, which is exactly the split we want:
     * the file still lands where it was dropped, and none of the browser furniture shows.
     *
     * Deliberately ALL downloads, not just the drag route. This is a native editor; there
     * is no lane in which Edge's download chrome is the right UI, and a future feature
     * that downloads something should present its own progress rather than inherit the
     * browser's.
     */
    class DownloadUiSuppressor final : public ICoreWebView2DownloadStartingEventHandler
    {
    public:
      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (riid == __uuidof(IUnknown) || riid == IID_ICoreWebView2DownloadStartingEventHandler)
        {
          *ppv = static_cast<ICoreWebView2DownloadStartingEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) { delete this; }
        return static_cast<ULONG>(r);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2DownloadStartingEventArgs *args)
          -> HRESULT override
      {
        if (args != nullptr)
        {
          // Suppress the default UI only. The download is NOT cancelled: cancelling it
          // would break drag-out, because this download IS how the dropped file is
          // materialised at its destination.
          (void) args->put_Handled(TRUE);
        }
        return S_OK;
      }

    private:
      LONG ref_{1};
    };

    class RendererProcessFailedHandler final : public ICoreWebView2ProcessFailedEventHandler
    {
    public:
      explicit RendererProcessFailedHandler(Window window) : window_(window) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (riid == __uuidof(IUnknown) || riid == IID_ICoreWebView2ProcessFailedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2ProcessFailedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) { delete this; }
        return static_cast<ULONG>(r);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *args) -> HRESULT override
      {
        if (args == nullptr) { return S_OK; }
        COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
        if (FAILED(args->get_ProcessFailedKind(&kind)) || !webview2_process_failed_is_render_death(kind))
        {
          return S_OK; // not the content renderer's own death
        }
        // The failure REASON (OUT_OF_MEMORY et al.) rides the newer args2 interface; when the runtime
        // is too old to supply it, have_reason stays false and the death maps to a plain crash.
        COREWEBVIEW2_PROCESS_FAILED_REASON reason{};
        bool have_reason = false;
        ICoreWebView2ProcessFailedEventArgs2 *args2 = nullptr;
        if (SUCCEEDED(args->QueryInterface(IID_ICoreWebView2ProcessFailedEventArgs2,
                                           reinterpret_cast<void **>(&args2))) &&
            args2 != nullptr)
        {
          have_reason = SUCCEEDED(args2->get_Reason(&reason));
          args2->Release();
        }
        notify_renderer_death(window_, map_webview2_render_failure(kind, reason, have_reason));
        return S_OK;
      }

    private:
      Window window_{nullptr};
      LONG ref_{1};
    };
  } // namespace

  auto attach_webview2_process_failed(webview_t w, Window window) -> void
  {
    if (w == nullptr || window == nullptr)
    {
      return;
    }
    void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return;
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2 *core = nullptr;
    if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
    {
      return;
    }
    auto *handler = new RendererProcessFailedHandler(window);
    EventRegistrationToken token{};
    (void) core->add_ProcessFailed(handler, &token);
    handler->Release(); // add_ProcessFailed holds its own reference on success
    core->Release();
  }

  auto map_webview2_spa_virtual_host(webview_t w, const filesystem::Path &bundle_dir_abs) -> Result<void>
  {
    if (w == nullptr)
    {
      return fail("WebView is null");
    }
    void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return fail("WebView2 controller handle unavailable");
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2 *core = nullptr;
    if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
    {
      return fail("get_CoreWebView2 failed");
    }
    ICoreWebView2_3 *core3 = nullptr;
    if (FAILED(core->QueryInterface(IID_ICoreWebView2_3, reinterpret_cast<void **>(&core3))) || core3 == nullptr)
    {
      core->Release();
      return fail("ICoreWebView2_3 is not available; update the WebView2 runtime");
    }
    const std::wstring folder = bundle_dir_abs.lexically_normal().wstring();
    if (folder.size() >= static_cast<size_t>(MAX_PATH))
    {
      core3->Release();
      core->Release();
      return fail("SPA bundle path is too long (MAX_PATH)");
    }
    const HRESULT hr = core3->SetVirtualHostNameToFolderMapping(SPA_VIRTUAL_HOST_NAME_W, folder.c_str(),
                                                                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY);
    core3->Release();
    core->Release();
    if (FAILED(hr))
    {
      return fail("SetVirtualHostNameToFolderMapping failed (HRESULT 0x{:X})", static_cast<unsigned long>(hr));
    }
    g_spa_bundle_folder = folder; // popups map the same host (see open_webview2_popup)
    return {};
  }

  // ==========================================================================
  // SPA serving via WebResourceRequested (the embedded-bundle mechanism).
  //
  // Serves the SPA origin (https://lavista.bundle.invalid/*) from a COM
  // WebResourceRequested handler, registered with
  // AddWebResourceRequestedFilterWithRequestSourceKinds(SOURCE_KINDS_ALL) so
  // worker-initiated fetches are intercepted too (the historical gap that
  // SetVirtualHostNameToFolderMapping had; proven closed by the T2.1 gate,
  // 2026-07-16). The handler serves the active embedded pack (active_bundle_pack)
  // when one is set, else falls back to reading `root_` off disk — the dev path
  // behind LAVISTA_WEBRESOURCE_INTERCEPT. Same vhost URL either way, so page
  // origin and Trusted Types are unchanged from the folder-mapping default.
  // ==========================================================================
  namespace
  {
    auto spa_mime_for(const std::wstring &p) -> const wchar_t *
    {
      auto ends = [&](const wchar_t *s) {
        const size_t n = std::wcslen(s);
        return p.size() >= n && _wcsicmp(p.c_str() + (p.size() - n), s) == 0;
      };
      if (ends(L".html")) return L"text/html";
      if (ends(L".js") || ends(L".mjs")) return L"text/javascript";
      if (ends(L".css")) return L"text/css";
      if (ends(L".json") || ends(L".map")) return L"application/json";
      if (ends(L".wasm")) return L"application/wasm";
      if (ends(L".svg")) return L"image/svg+xml";
      if (ends(L".png")) return L"image/png";
      if (ends(L".jpg") || ends(L".jpeg")) return L"image/jpeg";
      if (ends(L".gif")) return L"image/gif";
      if (ends(L".ttf")) return L"font/ttf";
      if (ends(L".woff2")) return L"font/woff2";
      if (ends(L".woff")) return L"font/woff";
      return L"application/octet-stream";
    }

    // Percent-decode + strip query/fragment; returns the FORWARD-SLASH path
    // portion after the origin, no leading slash. Empty (bad-uri) on traversal.
    // Forward slashes are what the pack index is keyed by; the disk fallback
    // converts to backslashes at the read site.
    auto spa_request_relpath(const std::wstring &uri) -> std::wstring
    {
      // uri = https://lavista.bundle.invalid/<path>[?query][#frag]
      static const std::wstring origin = std::wstring(L"https://") + SPA_VIRTUAL_HOST_NAME_W + L"/";
      if (uri.rfind(origin, 0) != 0)
      {
        return L"";
      }
      std::wstring rest = uri.substr(origin.size());
      const size_t cut = rest.find_first_of(L"?#");
      if (cut != std::wstring::npos)
      {
        rest = rest.substr(0, cut);
      }
      // Percent-escapes decode to BYTES, which are then read as UTF-8 -- a
      // non-ASCII name arrives as multiple escapes for one character, so
      // widening each byte on its own would produce mojibake and, for the
      // drag-download route below, a basename that never matches the staged
      // file. Pure-ASCII paths (every SPA asset) decode identically either way.
      std::string bytes;
      bytes.reserve(rest.size());
      for (size_t i = 0; i < rest.size(); ++i)
      {
        if (rest[i] == L'%' && i + 2 < rest.size())
        {
          auto hex = [](wchar_t c) -> int {
            if (c >= L'0' && c <= L'9') return c - L'0';
            if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
            if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
            return -1;
          };
          const int hi = hex(rest[i + 1]), lo = hex(rest[i + 2]);
          if (hi >= 0 && lo >= 0)
          {
            bytes.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
            continue;
          }
        }
        if (rest[i] > 0x7F)
        {
          // Unescaped non-ASCII in the URI: re-encode this one character as
          // UTF-8 so the buffer stays a single encoding end to end.
          char utf8[8]{};
          const int n = WideCharToMultiByte(CP_UTF8, 0, &rest[i], 1, utf8, sizeof(utf8), nullptr, nullptr);
          bytes.append(utf8, static_cast<size_t>(n > 0 ? n : 0));
          continue;
        }
        bytes.push_back(static_cast<char>(rest[i]));
      }
      std::wstring out;
      if (!bytes.empty())
      {
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (wlen > 0)
        {
          out.resize(static_cast<size_t>(wlen));
          MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), wlen);
        }
      }
      if (out.empty())
      {
        out = L"index.html"; // origin root -> entry
      }
      if (out.find(L"..") != std::wstring::npos)
      {
        return L""; // traversal guard
      }
      return out;
    }

    // ------------------------------------------------------------------------
    // Native drag-out download route (__lavista_drag__).
    //
    // WebView2 promotes Chromium's DownloadURL DataTransfer type into a real
    // OLE file-drop source, but the drop-time fetch refuses a file:// URL from
    // the https SPA origin (proven on .41: file:// -> dragend dropEffect
    // "none", nothing lands; the same drag with an https vhost URL -> Explorer
    // copies, and the fetch goes through THIS handler). So the SPA's drag-start
    // points DownloadURL at
    //   https://lavista.bundle.invalid/__lavista_drag__/current/<basename>
    // and platform_stage_file_drag records the one real file that request may
    // serve. The URL never selects a path — it only has to MATCH the staged
    // basename — so this surface cannot read anything the user did not just
    // start dragging. Single file by Chromium's DownloadURL design (folders
    // and multi-selections cannot ride it; upstream VS Code has the same
    // limit).
    std::mutex g_drag_download_mutex;
    std::wstring g_drag_download_path;     // full path of the staged file; empty = nothing staged
    std::wstring g_drag_download_basename; // its basename, matched against the request URL

    constexpr const wchar_t DRAG_DOWNLOAD_PREFIX[] = L"__lavista_drag__/current/";

    // Zero-copy read-only IStream over resident bytes (the embedded pack image,
    // which lives for the module lifetime). WebView2 may read it after Invoke
    // returns, so it is refcounted; the bytes never move. Avoids copying the
    // multi-MB workbench chunk that SHCreateMemStream/HGLOBAL would incur.
    class ResidentByteStream : public IStream
    {
      LONG ref_{1};
      const BYTE *data_;
      ULONGLONG size_;
      ULONGLONG pos_{0};

    public:
      ResidentByteStream(const BYTE *data, ULONGLONG size) : data_(data), size_(size) {}

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream)
        {
          *ppv = static_cast<IStream *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return InterlockedIncrement(&ref_); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(r);
      }
      auto STDMETHODCALLTYPE Read(void *pv, ULONG cb, ULONG *read) -> HRESULT override
      {
        const ULONGLONG avail = size_ - pos_;
        const ULONG n = (cb < avail) ? cb : static_cast<ULONG>(avail);
        if (n != 0)
        {
          std::memcpy(pv, data_ + pos_, n);
          pos_ += n;
        }
        if (read != nullptr)
        {
          *read = n;
        }
        return (n == cb) ? S_OK : S_FALSE;
      }
      auto STDMETHODCALLTYPE Write(const void *, ULONG, ULONG *) -> HRESULT override { return STG_E_ACCESSDENIED; }
      auto STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *newpos) -> HRESULT override
      {
        long long base = 0;
        if (origin == STREAM_SEEK_CUR)
        {
          base = static_cast<long long>(pos_);
        }
        else if (origin == STREAM_SEEK_END)
        {
          base = static_cast<long long>(size_);
        }
        long long np = base + move.QuadPart;
        if (np < 0)
        {
          return STG_E_INVALIDFUNCTION;
        }
        if (static_cast<ULONGLONG>(np) > size_)
        {
          np = static_cast<long long>(size_);
        }
        pos_ = static_cast<ULONGLONG>(np);
        if (newpos != nullptr)
        {
          newpos->QuadPart = pos_;
        }
        return S_OK;
      }
      auto STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) -> HRESULT override { return STG_E_ACCESSDENIED; }
      auto STDMETHODCALLTYPE CopyTo(IStream *, ULARGE_INTEGER, ULARGE_INTEGER *, ULARGE_INTEGER *) -> HRESULT override
      {
        return E_NOTIMPL;
      }
      auto STDMETHODCALLTYPE Commit(DWORD) -> HRESULT override { return S_OK; }
      auto STDMETHODCALLTYPE Revert() -> HRESULT override { return S_OK; }
      auto STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) -> HRESULT override
      {
        return STG_E_INVALIDFUNCTION;
      }
      auto STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) -> HRESULT override
      {
        return STG_E_INVALIDFUNCTION;
      }
      auto STDMETHODCALLTYPE Stat(STATSTG *stat, DWORD) -> HRESULT override
      {
        if (stat == nullptr)
        {
          return STG_E_INVALIDPOINTER;
        }
        *stat = STATSTG{};
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = size_;
        return S_OK;
      }
      auto STDMETHODCALLTYPE Clone(IStream **ppstm) -> HRESULT override
      {
        if (ppstm == nullptr)
        {
          return E_POINTER;
        }
        auto *c = new ResidentByteStream(data_, size_);
        c->pos_ = pos_;
        *ppstm = c;
        return S_OK;
      }
    };

    // Build a WebView2 response from an already-constructed IStream + MIME.
    // Consumes neither (caller releases the stream). Returns true if attached.
    auto attach_response(ICoreWebView2 *sender, ICoreWebView2WebResourceRequestedEventArgs *args, IStream *stream,
                         const std::wstring &mime) -> bool
    {
      bool ok = false;
      ICoreWebView2_2 *core2 = nullptr;
      ICoreWebView2Environment *env = nullptr;
      if (SUCCEEDED(sender->QueryInterface(IID_ICoreWebView2_2, reinterpret_cast<void **>(&core2))) &&
          core2 != nullptr && SUCCEEDED(core2->get_Environment(&env)) && env != nullptr)
      {
        std::wstring headers = L"Content-Type: " + mime + L"\r\nCache-Control: no-cache\r\n";
        ICoreWebView2WebResourceResponse *resp = nullptr;
        if (SUCCEEDED(env->CreateWebResourceResponse(stream, 200, L"OK", headers.c_str(), &resp)) && resp != nullptr)
        {
          args->put_Response(resp);
          resp->Release();
          ok = true;
        }
      }
      if (env != nullptr)
      {
        env->Release();
      }
      if (core2 != nullptr)
      {
        core2->Release();
      }
      return ok;
    }

    // Serve the staged drag file if `rel` is a matching drag-download request.
    // Returns true when this WAS a drag route (matched prefix), regardless of
    // whether serving succeeded — the caller must not fall through to the pack.
    auto try_serve_drag_download(ICoreWebView2 *sender, ICoreWebView2WebResourceRequestedEventArgs *args,
                                 const std::wstring &rel, bool &served, long long &served_bytes) -> bool
    {
      constexpr size_t prefix_len = (sizeof(DRAG_DOWNLOAD_PREFIX) / sizeof(wchar_t)) - 1;
      if (rel.rfind(DRAG_DOWNLOAD_PREFIX, 0) != 0)
      {
        return false;
      }
      const std::wstring requested = rel.substr(prefix_len);
      std::wstring path;
      {
        const std::lock_guard<std::mutex> lock(g_drag_download_mutex);
        if (!g_drag_download_path.empty() && !requested.empty() &&
            _wcsicmp(requested.c_str(), g_drag_download_basename.c_str()) == 0)
        {
          path = g_drag_download_path;
        }
      }
      if (path.empty())
      {
        return true; // drag route, nothing (or something else) staged -> MISS log below
      }
      IStream *stream = nullptr;
      if (SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL,
                                           FALSE, nullptr, &stream)) &&
          stream != nullptr)
      {
        STATSTG stat{};
        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)))
        {
          served_bytes = static_cast<long long>(stat.cbSize.QuadPart);
        }
        served = attach_response(sender, args, stream, L"application/octet-stream");
        stream->Release();
      }
      return true;
    }

    class SpaResourceHandler : public ICoreWebView2WebResourceRequestedEventHandler
    {
      LONG ref_{1};
      std::wstring root_; // disk fallback bundle dir (trailing sep); empty => pack-only

    public:
      explicit SpaResourceHandler(std::wstring root) : root_(std::move(root))
      {
        if (!root_.empty() && root_.back() != L'\\')
        {
          root_.push_back(L'\\');
        }
      }

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2WebResourceRequestedEventHandler)
        {
          *ppv = static_cast<ICoreWebView2WebResourceRequestedEventHandler *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return InterlockedIncrement(&ref_); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(r);
      }

      auto STDMETHODCALLTYPE Invoke(ICoreWebView2 *sender,
                                    ICoreWebView2WebResourceRequestedEventArgs *args) -> HRESULT override
      {
        auto &logger = au::auxid::get_thread_logger();
        ICoreWebView2WebResourceRequest *req = nullptr;
        if (FAILED(args->get_Request(&req)) || req == nullptr)
        {
          return S_OK;
        }
        LPWSTR uri_raw = nullptr;
        req->get_Uri(&uri_raw);
        const std::wstring uri = (uri_raw != nullptr) ? uri_raw : L"";
        if (uri_raw != nullptr)
        {
          CoTaskMemFree(uri_raw);
        }

        COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS kind = COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_NONE;
        ICoreWebView2WebResourceRequestedEventArgs2 *args2 = nullptr;
        if (SUCCEEDED(args->QueryInterface(IID_ICoreWebView2WebResourceRequestedEventArgs2,
                                           reinterpret_cast<void **>(&args2))) &&
            args2 != nullptr)
        {
          args2->get_RequestedSourceKind(&kind);
          args2->Release();
        }

        const std::wstring rel = spa_request_relpath(uri);
        bool served = false;
        long long served_bytes = -1;

        if (!rel.empty() && try_serve_drag_download(sender, args, rel, served, served_bytes))
        {
          // Drag-download route handled (served or honestly missed) — the MISS
          // logging below still applies; never fall through to the pack.
        }
        else if (!rel.empty())
        {
          // Pack first (production), else disk (dev LAVISTA_WEBRESOURCE_INTERCEPT).
          if (BundlePack *pack = active_bundle_pack(); pack != nullptr)
          {
            const String key = win64_utf16_to_utf8(rel.c_str());
            if (const BundlePackEntry *e = pack->lookup(StringView(key.c_str(), key.size())); e != nullptr)
            {
              served_bytes = static_cast<long long>(e->len);
              auto *stream = new ResidentByteStream(e->data, e->len);
              std::wstring mime(e->mime, e->mime + e->mime_len); // MIME is ASCII
              served = attach_response(sender, args, stream, mime);
              stream->Release();
            }
          }
          else if (!root_.empty())
          {
            std::wstring disk = rel;
            for (wchar_t &c : disk)
            {
              if (c == L'/')
              {
                c = L'\\';
              }
            }
            std::ifstream f(root_ + disk, std::ios::binary);
            if (f)
            {
              std::vector<char> body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
              served_bytes = static_cast<long long>(body.size());
              IStream *stream = nullptr;
              HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, body.empty() ? 1 : body.size());
              if (hg != nullptr)
              {
                void *dst = GlobalLock(hg);
                if (dst != nullptr && !body.empty())
                {
                  std::memcpy(dst, body.data(), body.size());
                }
                if (dst != nullptr)
                {
                  GlobalUnlock(hg);
                }
                if (FAILED(CreateStreamOnHGlobal(hg, TRUE, &stream)))
                {
                  GlobalFree(hg);
                  stream = nullptr;
                }
              }
              if (stream != nullptr)
              {
                served = attach_response(sender, args, stream, spa_mime_for(rel));
                stream->Release();
              }
            }
          }
        }

        // A non-favicon miss is a real serving hole (pack/disk gap). Worker-
        // sourced requests are surfaced too (they proved the interception path).
        const bool worker = kind != COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_NONE &&
                            kind != COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_DOCUMENT;
        if (!served && rel != L"favicon.ico")
        {
          logger.warn("[spa-serve] MISS kind={} {}", static_cast<int>(kind),
                      rel.empty() ? std::string("<bad-uri>") : std::string(rel.begin(), rel.end()));
        }
        else if (worker)
        {
          logger.info("[spa-serve] worker kind={} {} ({} bytes)", static_cast<int>(kind),
                      std::string(rel.begin(), rel.end()), served_bytes);
        }

        req->Release();
        return S_OK;
      }
    };

    // Shared registration: install the source-kinds-aware filter + a handler
    // with the given disk fallback root ("" for pack-only serving).
    // Install the source-kinds-aware filter + a SPA handler on a borrowed core
    // (the caller keeps its reference). Used for both the main webview and popup
    // (floating-editor) content cores.
    auto register_spa_handler_on_core(ICoreWebView2 *core, std::wstring disk_root) -> Result<void>
    {
      if (core == nullptr)
      {
        return fail("core webview is null");
      }
      // ICoreWebView2_22 carries the source-kinds-aware filter. Without it the
      // runtime is too old to intercept worker fetches — fail loudly.
      ICoreWebView2_22 *core22 = nullptr;
      if (FAILED(core->QueryInterface(IID_ICoreWebView2_22, reinterpret_cast<void **>(&core22))) ||
          core22 == nullptr)
      {
        return fail("ICoreWebView2_22 unavailable; runtime too old for worker-aware "
                    "WebResourceRequested (need Edge WebView2 >= 118)");
      }
      const std::wstring filter = std::wstring(L"https://") + SPA_VIRTUAL_HOST_NAME_W + L"/*";
      const HRESULT hr = core22->AddWebResourceRequestedFilterWithRequestSourceKinds(
          filter.c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
          COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
      core22->Release();
      if (FAILED(hr))
      {
        return fail("AddWebResourceRequestedFilterWithRequestSourceKinds failed (0x{:X})",
                    static_cast<unsigned long>(hr));
      }
      auto *handler = new SpaResourceHandler(std::move(disk_root));
      EventRegistrationToken token{};
      const HRESULT hr2 = core->add_WebResourceRequested(handler, &token);
      handler->Release(); // core holds its own ref
      if (FAILED(hr2))
      {
        return fail("add_WebResourceRequested failed (0x{:X})", static_cast<unsigned long>(hr2));
      }

      /* Same webview, one more thing to silence: the download UI. The drag-out lane
       * materialises its dropped file through a download on this very route, so without
       * this the user gets the Downloads flyout and a SmartScreen prompt for their own
       * file. Best-effort: an older runtime without ICoreWebView2_4 keeps the browser UI
       * rather than failing the window over chrome. */
      ICoreWebView2_4 *core4 = nullptr;
      if (SUCCEEDED(core->QueryInterface(IID_ICoreWebView2_4, reinterpret_cast<void **>(&core4))) &&
          core4 != nullptr)
      {
        auto *const downloads = new DownloadUiSuppressor();
        EventRegistrationToken download_token{};
        (void) core4->add_DownloadStarting(downloads, &download_token);
        downloads->Release(); // core holds its own ref
        core4->Release();
      }
      return {};
    }

    auto register_spa_handler(webview_t w, std::wstring disk_root) -> Result<void>
    {
      if (w == nullptr)
      {
        return fail("WebView is null");
      }
      void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
      if (raw == nullptr)
      {
        return fail("WebView2 controller handle unavailable");
      }
      auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
      ICoreWebView2 *core = nullptr;
      if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
      {
        return fail("get_CoreWebView2 failed");
      }
      auto r = register_spa_handler_on_core(core, std::move(disk_root));
      core->Release();
      return r;
    }
  } // namespace

  auto setup_webresource_interception(webview_t w, const filesystem::Path &bundle_dir_abs) -> Result<void>
  {
    auto r = register_spa_handler(w, bundle_dir_abs.lexically_normal().wstring());
    if (r.is_ok())
    {
      au::auxid::get_thread_logger().info("[spa-serve] handler installed (disk fallback: {})",
                                          bundle_dir_abs.generic_string());
    }
    return r;
  }

  auto serve_webresource_from_pack(webview_t w) -> Result<void>
  {
    auto r = register_spa_handler(w, std::wstring());
    if (r.is_ok())
    {
      au::auxid::get_thread_logger().info("[spa-serve] handler installed (embedded pack, {} entries)",
                                          active_bundle_pack() != nullptr ? active_bundle_pack()->size() : 0);
    }
    return r;
  }

  // Record which file the __lavista_drag__ download route may serve (see the
  // route comment above try_serve_drag_download). The SPA calls this from its
  // drag-start handler with every dragged path; DownloadURL is single-file by
  // Chromium design, so only the FIRST regular file is staged — the same file
  // the SPA points its DownloadURL basename at. Folders never stage (they
  // cannot ride DownloadURL). An empty or folder-only payload clears the slot.
  auto platform_stage_file_drag(Window, StringView paths_utf8) -> Result<String>
  {
    std::wstring staged_path;
    std::wstring staged_basename;

    size_t start = 0;
    while (start < paths_utf8.size())
    {
      size_t end = start;
      while (end < paths_utf8.size() && paths_utf8[end] != '\n')
      {
        ++end;
      }
      const size_t len = end - start;
      if (len > 0)
      {
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, paths_utf8.data() + start, static_cast<int>(len), nullptr, 0);
        if (wlen > 0)
        {
          std::wstring candidate(static_cast<size_t>(wlen), L'\0');
          MultiByteToWideChar(CP_UTF8, 0, paths_utf8.data() + start, static_cast<int>(len), candidate.data(), wlen);
          while (!candidate.empty() && (candidate.back() == L'\r' || candidate.back() == L'\0'))
          {
            candidate.pop_back();
          }
          const DWORD attrs = candidate.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(candidate.c_str());
          if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
          {
            const size_t sep = candidate.find_last_of(L"\\/");
            staged_basename = (sep == std::wstring::npos) ? candidate : candidate.substr(sep + 1);
            staged_path = std::move(candidate);
            break;
          }
        }
      }
      start = end + 1;
    }

    {
      const std::lock_guard<std::mutex> lock(g_drag_download_mutex);
      g_drag_download_path = std::move(staged_path);
      g_drag_download_basename = std::move(staged_basename);
    }
    // win64 stages into the drag WebView2 already started (the __lavista_drag__ served
    // route), so there is no temp lane to report -- honour the Result<String> contract by
    // echoing the caller's input unchanged (contract Phase 4a: only linux's return differs
    // from its input).
    return String(paths_utf8.data(), paths_utf8.size());
  }

  // Drag-out temp staging is a linux-only lane (the page's own drag reaches the desktop only
  // through text/uri-list, so the SPA needs a disposable file:// path). win64 hands the whole
  // gesture to WebView2's served route and never stages into a temp dir, so it has no
  // SPA-visible base directory -- fail loudly, matching honest absence (docs/CONTRACT.md 2.7).
  auto platform_drag_stage_dir() -> Result<String>
  {
    return fail("drag stage dir is a linux-only lane (win64 stages into the WebView2 drag route)");
  }

  auto platform_load_embedded_bundle() -> Result<BundlePackView>
  {
    // The bundle is embedded as an RCDATA resource named "LAVISTA_BUNDLE" by the
    // lavista_embed_bundle CMake helper. Resources live for the module lifetime,
    // so the returned view is always valid once found.
    const HMODULE mod = GetModuleHandleW(nullptr);
    // MAKEINTRESOURCEW(10) is RT_RCDATA as an unambiguous wide resource type
    // (the RT_RCDATA macro can resolve to the ANSI form and mismatch FindResourceW).
    const HRSRC res = FindResourceW(mod, L"LAVISTA_BUNDLE", MAKEINTRESOURCEW(10));
    if (res == nullptr)
    {
      return fail("no embedded LAVISTA_BUNDLE resource (dev build serves the SPA from disk)");
    }
    const DWORD size = SizeofResource(mod, res);
    const HGLOBAL loaded = LoadResource(mod, res);
    if (loaded == nullptr || size == 0)
    {
      return fail("LAVISTA_BUNDLE resource is empty or failed to load");
    }
    const void *const ptr = LockResource(loaded);
    if (ptr == nullptr)
    {
      return fail("LockResource(LAVISTA_BUNDLE) failed");
    }
    return BundlePackView{static_cast<const u8 *>(ptr), static_cast<usize>(size)};
  }

  auto platform_install_new_window_handler(Window window) -> void
  {
    if (window == nullptr || window_ptr(window)->webview == nullptr)
    {
      return;
    }
    void *const raw =
        webview_get_native_handle(window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return;
    }
    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2 *core = nullptr;
    if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
    {
      return;
    }
    auto *const handler = new NewWindowRequestedHandler(window);
    EventRegistrationToken token{};
    (void) core->add_NewWindowRequested(handler, &token); // WebView2 keeps its own ref until teardown
    handler->Release();

    // Top-level navigation policy (contract Phase 2b): the second half of this platform's
    // navigation hook. NavigationStarting fires for the main frame only, so this governs
    // exactly the top-level navigations nav_policy::decide expects (iframe navigations fire
    // FrameNavigationStarting and are left to the engine).
    auto *const nav_handler = new NavigationStartingHandler();
    EventRegistrationToken nav_token{};
    (void) core->add_NavigationStarting(nav_handler, &nav_token); // WebView2 keeps its own ref until teardown
    nav_handler->Release();

    core->Release();
  }

  // The SPA's stable origin: the WebView2 virtual host the bundle is served from. The
  // shared navigation policy prefix-matches every "https://lavista.bundle.invalid/..." URL
  // (boot, splash, Open Folder / Open Workspace re-navigations). (Contract Phase 2b.)
  auto platform_spa_origin_prefix() -> String
  {
    return String("https://") + SPA_VIRTUAL_HOST_NAME;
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

    // Recolour every open popup's title bar live — the same script set_titlebar_theme evals
    // on the main window's bar, run against each popup's title-bar webview.
    if (g_popups.empty())
    {
      return;
    }
    const String bg = win64_json_escape(background);
    const String fg = win64_json_escape(foreground);
    const String bd = win64_json_escape(border);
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
    for (PopupState *const st : g_popups)
    {
      if (st != nullptr && st->titlebar_webview != nullptr)
      {
        (void) webview_eval(st->titlebar_webview, js.c_str());
      }
    }
  }

  // Installed WebView2 runtime version (e.g. "119.0.2151.44"), for the host
  // bootstrap's renderer.engineVersion. Static query — needs no webview instance.
  // Empty on failure; the renderer runtime service supersedes this as the
  // authoritative engine-facts source in a later sprint (doc 03 s4).
  //
  // Resolved through GetProcAddress rather than the import lib: LaVista reaches
  // WebView2 via webview.h, which runtime-loads WebView2Loader.dll — the loader
  // is never statically linked, so a direct call would not resolve at link time.
  auto platform_webview_runtime_version() -> String
  {
    using GetVersionFn = HRESULT(__stdcall *)(PCWSTR, LPWSTR *);
    HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
    if (loader == nullptr)
    {
      return {};
    }
    String out;
    auto fn = reinterpret_cast<GetVersionFn>(
        reinterpret_cast<void *>(GetProcAddress(loader, "GetAvailableCoreWebView2BrowserVersionString")));
    if (fn != nullptr)
    {
      LPWSTR version = nullptr;
      if (SUCCEEDED(fn(nullptr, &version)) && version != nullptr)
      {
        out = win64_utf16_to_utf8(version);
        CoTaskMemFree(version);
      }
    }
    FreeLibrary(loader);
    return out;
  }
} // namespace LaVista::_internal
