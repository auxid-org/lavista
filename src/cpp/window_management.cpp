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
 * @file window_management.cpp
 * @brief Window lifecycle, title bar, event bindings, and SPA integration implementations.
 */

module;

#include <auxid/macros.hpp>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <navigation_policy.hpp> // shared navigation policy; QA verdict binding (contract Phase 2b)

// Scripted automation affordances (eval_window_script, inject_external_file_drop).
// Declared unconditionally in the module interface; their implementations are
// compiled only when the consumer asks for them. See the LaVista CMakeLists.
#ifndef LAVISTA_TEST_AFFORDANCES
#  define LAVISTA_TEST_AFFORDANCES 1
#endif
#if LAVISTA_TEST_AFFORDANCES != 0 && LAVISTA_TEST_AFFORDANCES != 1
#  error "LAVISTA_TEST_AFFORDANCES must be 0 or 1"
#endif

module lavista;

import lavista.internal;

namespace LaVista
{
  namespace
  {
    // Owns the parsed embedded-bundle index for the app's lifetime; the process-
    // global active_bundle_pack points into it. One SPA pack per process.
    Box<_internal::BundlePack> g_owned_bundle_pack{nullptr};

    auto tag_name_case_insensitive(StringView s, usize i, const char *tag_lower) -> bool
    {
      for (usize k = 0; tag_lower[k] != '\0'; ++k)
      {
        if (i + k >= s.size())
        {
          return false;
        }
        const char c = s[i + k];
        const char e = tag_lower[k];
        const char cl = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        if (cl != e)
        {
          return false;
        }
      }
      return true;
    }

    auto looks_like_full_html_document(StringView s) -> bool
    {
      usize i = 0;
      while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
      {
        ++i;
      }
      if (i >= s.size() || s[i] != '<')
      {
        return false;
      }
      if (tag_name_case_insensitive(s, i + 1, "html"))
      {
        return true;
      }
      if (i + 9 <= s.size() && tag_name_case_insensitive(s, i + 1, "!doctype"))
      {
        return true;
      }
      return false;
    }

    auto wrap_titlebar_html_body(const String &html) -> String
    {
      if (looks_like_full_html_document(StringView(html.c_str())))
      {
        return html.clone();
      }
      return String("<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
                    "<style>html,body{margin:0;padding:0;width:100%;height:100%;overflow:hidden;}"
                    "</style></head><body>") +
             html + "</body></html>";
    }

    auto unbind_if_present(webview_t w, const char *name) -> Result<void>
    {
      if (w == nullptr)
      {
        return {};
      }
      const webview_error_t result = webview_unbind(w, name);
      if (result == WEBVIEW_ERROR_OK || result == WEBVIEW_ERROR_NOT_FOUND)
      {
        return {};
      }
      return fail("webview_unbind({}) failed with webview error code {}", name, static_cast<int>(result));
    }

    auto unbind_start_drag_checked(webview_t w) -> Result<void>
    {
      return unbind_if_present(w, "startWindowDrag");
    }

    auto unbind_chrome_checked(webview_t w) -> Result<void>
    {
      static constexpr const char *CHROME_BINDINGS[] = {
          "LaVista_Minimize", "LaVista_Menu", "LaVista_Maximize", "LaVista_QueryMaximized", "LaVista_Close"};
      for (const char *name : CHROME_BINDINGS)
      {
        auto result = unbind_if_present(w, name);
        if (result.is_err())
        {
          return fail(std::move(result.unwrap_err()));
        }
      }
      return {};
    }

    auto unbind_start_drag(webview_t w) -> void
    {
      (void) unbind_start_drag_checked(w);
    }

    auto unbind_chrome(webview_t w) -> void
    {
      (void) unbind_chrome_checked(w);
    }
  } // namespace

  using BindingCallbackScope = _internal::BindingCallbackScope;

  [[nodiscard]] static auto window_owns_webview(const Window_T *state, webview_t sender) -> bool
  {
    return state != nullptr && sender != nullptr &&
           (state->webview == sender || state->titlebar_webview == sender);
  }

  static auto retire_drag_binding_context(Window_T &state, Box<_internal::DragBindCtx> &context) -> void
  {
    if (context)
    {
      state.retired_drag_bind_contexts.push_back(std::move(context));
    }
  }

  static auto retire_chrome_binding_context(Window_T &state) -> void
  {
    if (state.chrome_bind_ctx)
    {
      state.retired_chrome_bind_contexts.push_back(std::move(state.chrome_bind_ctx));
    }
  }

  static auto return_window_binding_reply(Window_T *state, webview_t sender, const char *id, int status,
                                          const char *result) -> void
  {
    if (!window_owns_webview(state, sender) || id == nullptr)
    {
      return;
    }

    const webview_error_t reply_result = webview_return(sender, id, status, result);
    if (WEBVIEW_FAILED(reply_result))
    {
      return;
    }

    // webview_return() queued a dispatch that captures the webview engine.
    // Account it with a second dispatch behind the reply. Teardown also crosses
    // a two-phase global barrier, but this counter makes an individual dispatch
    // failure fail closed instead of silently weakening that lifetime proof.
    //
    // Count the fence before submitting it. If submission unexpectedly fails,
    // leaving the count raised deliberately makes destroy_window fail closed:
    // the already-queued reply may still capture the engine, so temporal
    // teardown would only recreate the use-after-free this fence prevents.
    state->binding_reply_dispatches_pending++;
    const webview_error_t dispatch_result = webview_dispatch(
        sender,
        +[](webview_t dispatched_sender, void *arg) {
          auto *const dispatched_state = static_cast<Window_T *>(arg);
          if (!window_owns_webview(dispatched_state, dispatched_sender) ||
              dispatched_state->binding_reply_dispatches_pending == 0)
          {
            return;
          }
          dispatched_state->binding_reply_dispatches_pending--;
          if (dispatched_state->binding_reply_dispatches_pending == 0 &&
              dispatched_state->binding_quiescence_stage == 3 && dispatched_state->close_teardown_requested)
          {
            dispatched_state->running = false;
          }
        },
        state);
    if (WEBVIEW_FAILED(dispatch_result))
    {
      return; // Keep the protection count raised; destroy_window will fail closed.
    }
  }

  static auto unbind_window_binding_producers(Window_T &state) -> Result<void>
  {
    if (state.bindings_unbound_for_teardown)
    {
      return {};
    }

    if (state.webview != nullptr)
    {
      for (const auto &binding : state.binding_contexts)
      {
        AU_TRY_DISCARD(unbind_if_present(state.webview, binding.first.c_str()));
      }
      for (const auto &binding : state.json_binding_contexts)
      {
        AU_TRY_DISCARD(unbind_if_present(state.webview, binding.first.c_str()));
      }
      AU_TRY_DISCARD(unbind_if_present(state.webview, "__lavista_console_sink"));
      AU_TRY_DISCARD(unbind_start_drag_checked(state.webview));
      AU_TRY_DISCARD(unbind_chrome_checked(state.webview));
    }

    if (state.titlebar_webview != nullptr)
    {
      AU_TRY_DISCARD(unbind_start_drag_checked(state.titlebar_webview));
      AU_TRY_DISCARD(unbind_chrome_checked(state.titlebar_webview));
    }
    state.bindings_unbound_for_teardown = true;
    return {};
  }

  static auto binding_quiescence_phase_two(webview_t sender, void *arg) -> void
  {
    auto *const state = static_cast<Window_T *>(arg);
    if (state == nullptr || state->webview != sender || state->binding_quiescence_stage != 2)
    {
      return;
    }

    state->binding_quiescence_stage = 3;
    if (state->close_teardown_requested && state->binding_reply_dispatches_pending == 0)
    {
      state->running = false;
    }
  }

  static auto binding_quiescence_phase_one(webview_t sender, void *arg) -> void
  {
    auto *const state = static_cast<Window_T *>(arg);
    if (state == nullptr || state->webview != sender || state->binding_quiescence_stage != 1)
    {
      return;
    }

    // Binding invocations already queued when their producers were unbound ran
    // ahead of phase one. They can enqueue webview_return() work of their own,
    // so phase two is submitted here and therefore sits behind those replies.
    state->binding_quiescence_stage = 2;
    if (WEBVIEW_FAILED(webview_dispatch(sender, binding_quiescence_phase_two, state)))
    {
      state->binding_quiescence_stage = 0;
    }
  }

  static auto begin_binding_quiescence(Window_T &state) -> Result<void>
  {
    if (state.binding_quiescence_stage == 3)
    {
      return {};
    }
    if (state.binding_quiescence_stage != 0)
    {
      return {};
    }
    if (state.binding_callback_active)
    {
      return fail("Cannot quiesce a window from inside one of its binding callbacks");
    }
    if (state.webview == nullptr)
    {
      return fail("Cannot quiesce a window without a content webview");
    }

    // Keep every context allocation alive, but stop all engines from producing
    // new invocations before placing the first barrier on the shared UI queue.
    AU_TRY_DISCARD(unbind_window_binding_producers(state));
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__)
    // The unsupported-platform fallback has no event source capable of
    // executing webview_dispatch callbacks. No queued callback can run before
    // engine destruction there, so teardown relies on the engine destructor to
    // cancel its private queue instead of spinning on an impossible barrier.
    state.binding_reply_dispatches_pending = 0;
    state.binding_quiescence_stage = 3;
    if (state.close_teardown_requested)
    {
      state.running = false;
    }
    return {};
#endif
    state.binding_quiescence_stage = 1;
    const webview_error_t dispatch_result =
        webview_dispatch(state.webview, binding_quiescence_phase_one, std::addressof(state));
    if (WEBVIEW_FAILED(dispatch_result))
    {
      state.binding_quiescence_stage = 0;
      return fail("Failed to dispatch the first binding teardown barrier");
    }
    return {};
  }

  struct SynchronousWebviewBarrier
  {
    webview_t sender = nullptr;
    u8 stage = 0;
    webview_error_t phase_two_dispatch_result = WEBVIEW_ERROR_OK;
  };

  static auto synchronous_webview_barrier_phase_two(webview_t sender, void *arg) -> void
  {
    auto *const barrier = static_cast<SynchronousWebviewBarrier *>(arg);
    if (barrier != nullptr && barrier->sender == sender && barrier->stage == 2)
    {
      barrier->stage = 3;
    }
  }

  static auto synchronous_webview_barrier_phase_one(webview_t sender, void *arg) -> void
  {
    auto *const barrier = static_cast<SynchronousWebviewBarrier *>(arg);
    if (barrier == nullptr || barrier->sender != sender || barrier->stage != 1)
    {
      return;
    }
    barrier->stage = 2;
    barrier->phase_two_dispatch_result = webview_dispatch(sender, synchronous_webview_barrier_phase_two, barrier);
  }

  static auto drain_unbound_webview_bindings(Window window, webview_t sender) -> Result<void>
  {
    if (window == nullptr || sender == nullptr)
    {
      return fail("Cannot drain bindings for a null webview");
    }

    auto barrier = make_box<SynchronousWebviewBarrier>();
    barrier->sender = sender;
    barrier->stage = 1;
    const webview_error_t phase_one_result =
        webview_dispatch(sender, synchronous_webview_barrier_phase_one, barrier.get());
    if (WEBVIEW_FAILED(phase_one_result))
    {
      return fail("Failed to dispatch the first webview binding barrier");
    }

    constexpr u32 MAX_WEBVIEW_BARRIER_DRAIN_PUMPS = 1024;
    u32 pumps = 0;
    while (barrier->stage != 3 && pumps < MAX_WEBVIEW_BARRIER_DRAIN_PUMPS)
    {
      if (!_internal::platform_pump_events(window))
      {
        break;
      }
      ++pumps;
    }
    if (barrier->stage != 3)
    {
      if (WEBVIEW_FAILED(barrier->phase_two_dispatch_result))
      {
        return fail("Failed to dispatch the second webview binding barrier");
      }
      // A successful dispatch may still own this callback argument. Keep the
      // tiny barrier allocation alive along with the undestroyed webview rather
      // than returning a dangling stack/heap pointer on this fail-closed path.
      (void) barrier.release();
      return fail("Webview binding barrier did not complete");
    }
    if (window_ptr(window)->binding_reply_dispatches_pending > 0)
    {
      return fail("Webview binding replies remained after its teardown barrier");
    }
    return {};
  }

  static auto binding_thunk(const char *id, const char *req, void *arg) -> void
  {
    auto *ctx = static_cast<BindingContext_T *>(arg);
    if (ctx == nullptr || ctx->window == nullptr)
    {
      return;
    }

    auto *const state = window_ptr(ctx->window);
    const auto *const stored_callback = state->callbacks.find(ctx->event);
    if (stored_callback)
    {
      // unbind_window_event is valid inside the callback. Invoke a copy so
      // erasing the map entry cannot destroy the active std::function.
      const std::function<void(const String &)> callback = *stored_callback;
      const BindingCallbackScope callback_scope(*state);
      callback(String(req == nullptr ? "" : req));
    }

    return_window_binding_reply(state, state->webview, id, 0, "null");
  }

  static auto json_binding_thunk(const char *id, const char *req, void *arg) -> void
  {
    auto *ctx = static_cast<JsonBindingContext_T *>(arg);
    if (ctx == nullptr || ctx->window == nullptr)
    {
      return;
    }

    auto *const state = window_ptr(ctx->window);
    const auto *const stored_handler = state->json_binding_handlers.find(ctx->name);
    if (stored_handler == nullptr)
    {
      return_window_binding_reply(state, state->webview, id, 0, "null");
      return;
    }

    String out;
    {
      // The handler can unbind or replace itself. Keep the active callable
      // independent of its map entry until its invocation returns.
      const std::function<String(const String &)> handler = *stored_handler;
      const BindingCallbackScope callback_scope(*state);
      out = handler(String(req == nullptr ? "" : req));
    }

    return_window_binding_reply(state, state->webview, id, 0, out.c_str());
  }

  static auto drag_strip_region_valid(const WindowDragStripOptions &o) -> bool
  {
    const bool valid_pct = o.end_x_percentage > o.start_x_percentage && o.end_y_percentage > o.start_y_percentage;
    const bool valid_px = o.end_x_px > o.start_x_px && o.end_y_px > o.start_y_px;
    return valid_pct || valid_px || o.end_x_px >= 0 || o.end_y_px >= 0;
  }

  static auto format_drag_strip_eval_assign(const WindowDragStripOptions &o) -> String
  {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "if(!window.__lavistaDragStrip)window.__lavistaDragStrip={};"
                  "window.__lavistaDragStrip.sx=%.9g;"
                  "window.__lavistaDragStrip.sy=%.9g;"
                  "window.__lavistaDragStrip.ex=%.9g;"
                  "window.__lavistaDragStrip.ey=%.9g;"
                  "window.__lavistaDragStrip.spx=%d;"
                  "window.__lavistaDragStrip.spy=%d;"
                  "window.__lavistaDragStrip.epx=%d;"
                  "window.__lavistaDragStrip.epy=%d;",
                  static_cast<double>(o.start_x_percentage), static_cast<double>(o.start_y_percentage),
                  static_cast<double>(o.end_x_percentage), static_cast<double>(o.end_y_percentage), o.start_x_px,
                  o.start_y_px, o.end_x_px, o.end_y_px);
    return String(buf);
  }

  static auto configure_movable_drag_strip(Window window, webview_t target, const WindowDragStripOptions &opts,
                                           bool *installed_flag, Box<_internal::DragBindCtx> &ctx_storage)
      -> Result<void>
  {
    if (window == nullptr || target == nullptr)
    {
      return fail("Window is null");
    }

    auto previous_unbind = unbind_start_drag_checked(target);
    if (previous_unbind.is_err())
    {
      return fail(std::move(previous_unbind.unwrap_err()));
    }
    if (installed_flag != nullptr)
    {
      *installed_flag = false;
    }
    retire_drag_binding_context(*window_ptr(window), ctx_storage);
    ctx_storage = make_box<_internal::DragBindCtx>();
    ctx_storage->window = window;
    ctx_storage->sender = target;

    auto drag_bind_result = _internal::webview_error_to_result(webview_bind(
                                                                   target, "startWindowDrag",
                                                                   +[](const char *id, const char *req, void *arg) {
                                                                     (void) req;
                                                                     auto *ctx =
                                                                         static_cast<_internal::DragBindCtx *>(arg);
                                                                     if (ctx == nullptr || ctx->window == nullptr)
                                                                     {
                                                                       return;
                                                                     }
                                                                     {
                                                                       BindingCallbackScope callback_scope(
                                                                           *window_ptr(ctx->window));
                                                                       _internal::platform_start_window_drag(ctx->window);
                                                                     }
                                                                     return_window_binding_reply(
                                                                         window_ptr(ctx->window), ctx->sender, id, 0,
                                                                         "null");
                                                                   },
                                                                   ctx_storage.get()),
                                                               "webview_bind(startWindowDrag)");
    if (drag_bind_result.is_err())
    {
      auto binding_error = std::move(drag_bind_result.unwrap_err());
      auto cleanup = unbind_start_drag_checked(target);
      if (cleanup.is_err())
      {
        return fail("Failed to install the drag binding ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_drag_binding_context(*window_ptr(window), ctx_storage);
      return fail(std::move(binding_error));
    }

    char init_buf[1152];
    std::snprintf(init_buf, sizeof(init_buf),
                  "(function(){"
                  "window.__lavistaDragStrip={sx:%.9g,sy:%.9g,ex:%.9g,ey:%.9g,spx:%d,spy:%d,epx:%d,epy:%d};"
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
                  "})();",
                  static_cast<double>(opts.start_x_percentage), static_cast<double>(opts.start_y_percentage),
                  static_cast<double>(opts.end_x_percentage), static_cast<double>(opts.end_y_percentage),
                  opts.start_x_px, opts.start_y_px, opts.end_x_px, opts.end_y_px);

    /* webview_init only registers scripts via AddScriptToExecuteOnDocumentCreated (WebView2) /
     * WebKitUserScript (GTK) for *future* navigations. The titlebar/content page is already loaded by the time we
     * get here, so without also evaluating the script on the current page the mousedown listener is never
     * installed — leaving `window.startWindowDrag()` reachable but never called. The script is idempotent
     * (guarded by `__lavistaDragMouseDownInstalled`), so it is safe to run via both channels. */
    auto init_result = _internal::webview_error_to_result(webview_init(target, init_buf), "webview_init(drag-strip)");
    if (init_result.is_err())
    {
      auto init_error = std::move(init_result.unwrap_err());
      auto cleanup = unbind_start_drag_checked(target);
      if (cleanup.is_err())
      {
        return fail("Failed to initialize the drag binding ({}), then failed to unbind it ({})", init_error,
                    cleanup.unwrap_err());
      }
      retire_drag_binding_context(*window_ptr(window), ctx_storage);
      return fail(std::move(init_error));
    }

    auto eval_result = _internal::webview_error_to_result(webview_eval(target, init_buf), "webview_eval(drag-strip)");
    if (eval_result.is_err())
    {
      auto eval_error = std::move(eval_result.unwrap_err());
      auto cleanup = unbind_start_drag_checked(target);
      if (cleanup.is_err())
      {
        return fail("Failed to evaluate the drag binding ({}), then failed to unbind it ({})", eval_error,
                    cleanup.unwrap_err());
      }
      retire_drag_binding_context(*window_ptr(window), ctx_storage);
      return fail(std::move(eval_error));
    }

    if (installed_flag != nullptr)
    {
      *installed_flag = true;
    }
    return {};
  }

  static auto update_drag_strip_eval(Window window, const WindowDragStripOptions &opts) -> Result<void>
  {
    const String js = format_drag_strip_eval_assign(opts);
    return _internal::webview_error_to_result(webview_eval(window_ptr(window)->webview, js.c_str()),
                                              "webview_eval(drag-strip)");
  }

  /**
   * Runs after each title-bar HTML load. Always uses webview_init for valid regions so drag handlers survive
   * navigations.
   */
  static auto apply_titlebar_drag_strip_after_load(Window window, const WindowDragStripOptions &opts) -> Result<void>
  {
    if (window == nullptr || window_ptr(window)->titlebar_webview == nullptr)
    {
      return fail("Title bar is not active");
    }

    if (!drag_strip_region_valid(opts))
    {
      if (window_ptr(window)->titlebar_drag_strip_js_installed)
      {
        return _internal::webview_error_to_result(
            webview_eval(window_ptr(window)->titlebar_webview,
                         "if(window.__lavistaDragStrip){"
                         "window.__lavistaDragStrip.sx=0;window.__lavistaDragStrip.sy=0;"
                         "window.__lavistaDragStrip.ex=0;window.__lavistaDragStrip.ey=0;}"),
            "webview_eval(titlebar drag-strip-disable)");
      }
      return {};
    }

    return configure_movable_drag_strip(window, window_ptr(window)->titlebar_webview, opts,
                                        &window_ptr(window)->titlebar_drag_strip_js_installed,
                                        window_ptr(window)->titlebar_drag_bind_ctx);
  }

  static auto apply_window_drag_strip(Window window, const WindowDragStripOptions &opts) -> Result<void>
  {
    if (window == nullptr || window_ptr(window)->webview == nullptr)
    {
      return fail("Window is null");
    }

    window_ptr(window)->drag_strip = opts;

    if (!drag_strip_region_valid(opts))
    {
      if (window_ptr(window)->content_drag_strip_js_installed)
      {
        return _internal::webview_error_to_result(
            webview_eval(window_ptr(window)->webview,
                         "if(window.__lavistaDragStrip){"
                         "window.__lavistaDragStrip.sx=0;window.__lavistaDragStrip.sy=0;"
                         "window.__lavistaDragStrip.ex=0;window.__lavistaDragStrip.ey=0;}"),
            "webview_eval(drag-strip-disable)");
      }
      return {};
    }

    if (!window_ptr(window)->content_drag_strip_js_installed)
    {
      return configure_movable_drag_strip(window, window_ptr(window)->webview, opts,
                                          &window_ptr(window)->content_drag_strip_js_installed,
                                          window_ptr(window)->content_drag_bind_ctx);
    }

    return update_drag_strip_eval(window, opts);
  }

  static auto install_window_chrome_bindings(Window window, webview_t sender) -> Result<void>
  {
    if (window == nullptr || sender == nullptr)
    {
      return fail("Window is null");
    }

    auto *const state = window_ptr(window);
    if (state->chrome_bind_ctx)
    {
      if (state->chrome_bind_ctx->sender != nullptr)
      {
        auto previous_unbind = unbind_chrome_checked(state->chrome_bind_ctx->sender);
        if (previous_unbind.is_err())
        {
          return fail(std::move(previous_unbind.unwrap_err()));
        }
      }
      retire_chrome_binding_context(*state);
    }

    state->chrome_bind_ctx = make_box<_internal::ChromeBindCtx>();
    state->chrome_bind_ctx->window = window;
    state->chrome_bind_ctx->sender = sender;

    _internal::ChromeBindCtx *ctx = state->chrome_bind_ctx.get();

    auto minimize_bind =
        _internal::webview_error_to_result(webview_bind(
                                               sender, "LaVista_Minimize",
                                               +[](const char *id, const char *req, void *arg) {
                                                 (void) req;
                                                 auto *c = static_cast<_internal::ChromeBindCtx *>(arg);
                                                 if (c == nullptr || c->window == nullptr)
                                                 {
                                                   return;
                                                 }
                                                 {
                                                   BindingCallbackScope callback_scope(*window_ptr(c->window));
                                                   _internal::platform_minimize_window(c->window);
                                                 }
                                                 return_window_binding_reply(window_ptr(c->window), c->sender, id, 0,
                                                                             "null");
                                               },
                                               ctx),
                                           "webview_bind(LaVista_Minimize)");
    if (minimize_bind.is_err())
    {
      auto binding_error = std::move(minimize_bind.unwrap_err());
      auto cleanup = unbind_chrome_checked(sender);
      if (cleanup.is_err())
      {
        return fail("Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    auto menu_bind = _internal::webview_error_to_result(webview_bind(
                                                            sender, "LaVista_Menu",
                                                            +[](const char *id, const char *req, void *arg) {
                                                              (void) req;
                                                              auto *c = static_cast<_internal::ChromeBindCtx *>(arg);
                                                              if (c == nullptr || c->window == nullptr)
                                                              {
                                                                return;
                                                              }
                                                              {
                                                                BindingCallbackScope callback_scope(
                                                                    *window_ptr(c->window));
                                                                if (window_ptr(c->window)->menu_button_callback_bound)
                                                                {
                                                                  const std::function<void()> callback =
                                                                      window_ptr(c->window)->menu_button_callback;
                                                                  if (callback)
                                                                  {
                                                                    callback();
                                                                  }
                                                                }
                                                              }
                                                              return_window_binding_reply(window_ptr(c->window),
                                                                                          c->sender, id, 0, "null");
                                                            },
                                                            ctx),
                                                        "webview_bind(LaVista_Menu)");
    if (menu_bind.is_err())
    {
      auto binding_error = std::move(menu_bind.unwrap_err());
      auto cleanup = unbind_chrome_checked(sender);
      if (cleanup.is_err())
      {
        return fail("Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    auto maximize_bind =
        _internal::webview_error_to_result(webview_bind(
                                               sender, "LaVista_Maximize",
                                               +[](const char *id, const char *req, void *arg) {
                                                 (void) req;
                                                 auto *c = static_cast<_internal::ChromeBindCtx *>(arg);
                                                 if (c == nullptr || c->window == nullptr)
                                                 {
                                                   return;
                                                 }
                                                 {
                                                   BindingCallbackScope callback_scope(*window_ptr(c->window));
                                                   _internal::platform_toggle_maximize_window(c->window);
                                                 }
                                                 return_window_binding_reply(window_ptr(c->window), c->sender, id, 0,
                                                                             "null");
                                               },
                                               ctx),
                                           "webview_bind(LaVista_Maximize)");
    if (maximize_bind.is_err())
    {
      auto binding_error = std::move(maximize_bind.unwrap_err());
      auto cleanup = unbind_chrome_checked(sender);
      if (cleanup.is_err())
      {
        return fail("Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    auto query_max_bind = _internal::webview_error_to_result(
        webview_bind(
            sender, "LaVista_QueryMaximized",
            +[](const char *id, const char *req, void *arg) {
              (void) req;
              auto *c = static_cast<_internal::ChromeBindCtx *>(arg);
              if (c == nullptr || c->window == nullptr)
              {
                return;
              }
              bool maximized = false;
              {
                BindingCallbackScope callback_scope(*window_ptr(c->window));
                maximized = _internal::platform_window_is_maximized(c->window);
              }
              return_window_binding_reply(window_ptr(c->window), c->sender, id, 0,
                                          maximized ? "true" : "false");
            },
            ctx),
        "webview_bind(LaVista_QueryMaximized)");
    if (query_max_bind.is_err())
    {
      auto binding_error = std::move(query_max_bind.unwrap_err());
      auto cleanup = unbind_chrome_checked(sender);
      if (cleanup.is_err())
      {
        return fail("Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    auto close_bind =
        _internal::webview_error_to_result(webview_bind(
                                               sender, "LaVista_Close",
                                               +[](const char *id, const char *req, void *arg) {
                                                 (void) req;
                                                 auto *c = static_cast<_internal::ChromeBindCtx *>(arg);
                                                 if (c == nullptr || c->window == nullptr)
                                                 {
                                                   return;
                                                 }
                                                 {
                                                   BindingCallbackScope callback_scope(*window_ptr(c->window));
                                                   _internal::platform_close_window(c->window);
                                                 }
                                                 return_window_binding_reply(window_ptr(c->window), c->sender, id, 0,
                                                                             "null");
                                               },
                                               ctx),
                                           "webview_bind(LaVista_Close)");
    if (close_bind.is_err())
    {
      auto binding_error = std::move(close_bind.unwrap_err());
      auto cleanup = unbind_chrome_checked(sender);
      if (cleanup.is_err())
      {
        return fail("Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    return {};
  }

  static auto detach_titlebar_bindings_and_drain(Window window) -> Result<void>
  {
    if (window == nullptr || window_ptr(window)->titlebar_webview == nullptr)
    {
      return {};
    }

    auto *const state = window_ptr(window);
    const webview_t titlebar = state->titlebar_webview;
    auto chrome_unbind = unbind_chrome_checked(titlebar);
    if (chrome_unbind.is_err())
    {
      return fail(std::move(chrome_unbind.unwrap_err()));
    }
    if (state->chrome_bind_ctx && state->chrome_bind_ctx->sender == titlebar)
    {
      retire_chrome_binding_context(*state);
    }

    auto drag_unbind = unbind_start_drag_checked(titlebar);
    if (drag_unbind.is_err())
    {
      return fail(std::move(drag_unbind.unwrap_err()));
    }
    if (state->titlebar_drag_bind_ctx && state->titlebar_drag_bind_ctx->sender == titlebar)
    {
      retire_drag_binding_context(*state, state->titlebar_drag_bind_ctx);
    }
    state->titlebar_drag_strip_js_installed = false;

    // webview_unbind removes future producers synchronously, but invocations
    // that already copied a raw context can still be queued. Phase one sits
    // behind those callbacks; phase two sits behind the replies they enqueue.
    return drain_unbound_webview_bindings(window, titlebar);
  }

  auto set_window_titlebar(Window window, const String &html, i32 height_px) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    auto *const state = window_ptr(window);
    if (state->binding_callback_active || state->binding_reply_dispatches_pending > 0)
    {
      return fail("Cannot replace a window titlebar while one of its binding callbacks is active");
    }
    if (state->bindings_unbound_for_teardown)
    {
      return fail("Cannot replace a window titlebar after binding teardown has started");
    }

    window_ptr(window)->titlebar_html = html;

    if (html.empty())
    {
      if (window_ptr(window)->titlebar_webview != nullptr)
      {
        auto drained = detach_titlebar_bindings_and_drain(window);
        if (drained.is_err())
        {
          return fail(std::move(drained.unwrap_err()));
        }
        auto tb = _internal::platform_destroy_titlebar_webview(window);
        if (tb.is_err())
        {
          return fail(std::move(tb.unwrap_err()));
        }
      }
      window_ptr(window)->titlebar_height_px = 0;
      window_ptr(window)->titlebar_html.clear();
      auto chrome_on_main = install_window_chrome_bindings(window, window_ptr(window)->webview);
      if (chrome_on_main.is_err())
      {
        return fail(std::move(chrome_on_main.unwrap_err()));
      }
      if (window_ptr(window)->drag_strip_backup_valid)
      {
        auto strip_restore = apply_window_drag_strip(window, window_ptr(window)->drag_strip_backup);
        window_ptr(window)->drag_strip_backup_valid = false;
        if (strip_restore.is_err())
        {
          return fail(std::move(strip_restore.unwrap_err()));
        }
      }
      _internal::platform_layout_webviews(window);
      return {};
    }

    const bool drag_strip_enabled = height_px > 0;
    const i32 layout_px = drag_strip_enabled ? height_px : 40;
    window_ptr(window)->titlebar_height_px = layout_px;

    const bool created_now = window_ptr(window)->titlebar_webview == nullptr;
    if (created_now)
    {
      auto mk = _internal::platform_create_titlebar_webview(window);
      if (mk.is_err())
      {
        return fail(std::move(mk.unwrap_err()));
      }
      auto chrome_move = install_window_chrome_bindings(window, window_ptr(window)->titlebar_webview);
      if (chrome_move.is_err())
      {
        auto chrome_error = std::move(chrome_move.unwrap_err());
        auto drained = detach_titlebar_bindings_and_drain(window);
        if (drained.is_err())
        {
          return fail("Failed to install titlebar bindings ({}), then failed to quiesce them ({})", chrome_error,
                      drained.unwrap_err());
        }
        auto destroyed = _internal::platform_destroy_titlebar_webview(window);
        if (destroyed.is_err())
        {
          return fail("Failed to install titlebar bindings ({}), then failed to destroy the titlebar ({})",
                      chrome_error, destroyed.unwrap_err());
        }
        (void) install_window_chrome_bindings(window, window_ptr(window)->webview);
        return fail(std::move(chrome_error));
      }
    }

    const String doc = wrap_titlebar_html_body(html);
    // Pass out_temp_path explicitly: Clang's C++20 modules do not honor a
    // default argument declared in an imported module interface at the call
    // site, so omitting it emits a 3-arg call that fails to link against the
    // 4-arg definition. (Pre-existing latent break, surfaced by a clean build.)
    auto nav =
        _internal::load_inline_html_into_webview(window, window_ptr(window)->titlebar_webview, doc, nullptr);
    if (nav.is_err())
    {
      if (created_now)
      {
        auto nav_error = std::move(nav.unwrap_err());
        auto drained = detach_titlebar_bindings_and_drain(window);
        if (drained.is_err())
        {
          return fail("Failed to load titlebar HTML ({}), then failed to quiesce its bindings ({})", nav_error,
                      drained.unwrap_err());
        }
        auto destroyed = _internal::platform_destroy_titlebar_webview(window);
        if (destroyed.is_err())
        {
          return fail("Failed to load titlebar HTML ({}), then failed to destroy the titlebar ({})", nav_error,
                      destroyed.unwrap_err());
        }
        (void) install_window_chrome_bindings(window, window_ptr(window)->webview);
        return fail(std::move(nav_error));
      }
      return fail(std::move(nav.unwrap_err()));
    }

    WindowDragStripOptions tb{};
    if (drag_strip_enabled)
    {
      tb.start_x_percentage = 0.f;
      tb.start_y_percentage = 0.f;
      tb.end_x_percentage = 100.f;
      const f32 layout_f = static_cast<f32>(layout_px <= 0 ? 1 : layout_px);
      const f32 ey = static_cast<f32>(height_px) * 100.f / layout_f;
      tb.end_y_percentage = ey > 100.f ? 100.f : (ey < 0.f ? 0.f : ey);
    }
    else
    {
      tb.start_x_percentage = 0.f;
      tb.end_x_percentage = 0.f;
      tb.start_y_percentage = 0.f;
      tb.end_y_percentage = 0.f;
    }

    auto tdrag = apply_titlebar_drag_strip_after_load(window, tb);
    if (tdrag.is_err())
    {
      return fail(std::move(tdrag.unwrap_err()));
    }

    _internal::platform_layout_webviews(window);

    /* First time we attach a host title bar: park SPA drag-strip settings and disable strip on the content webview so
       only the title bar moves the window (updates that only change HTML skip this). */
    if (created_now)
    {
      window_ptr(window)->drag_strip_backup = window_ptr(window)->drag_strip;
      window_ptr(window)->drag_strip_backup_valid = true;
      WindowDragStripOptions off{};
      off.start_x_percentage = 0.f;
      off.end_x_percentage = 0.f;
      off.start_y_percentage = 0.f;
      off.end_y_percentage = 0.f;
      auto strip_off = apply_window_drag_strip(window, off);
      if (strip_off.is_err())
      {
        return fail(std::move(strip_off.unwrap_err()));
      }
    }

    return {};
  }

  namespace
  {
    // Parses a CSS colour string as pushed by the workbench theme — "#rgb", "#rrggbb",
    // "#rrggbbaa", or "rgb()/rgba()" — into 0xRRGGBB. Returns false if it cannot be parsed.
    auto parse_css_color_rgb(const String &in, u32 &out_rgb) -> bool
    {
      auto hex_digit = [](char c, int &v) -> bool {
        if (c >= '0' && c <= '9') { v = c - '0'; return true; }
        if (c >= 'a' && c <= 'f') { v = c - 'a' + 10; return true; }
        if (c >= 'A' && c <= 'F') { v = c - 'A' + 10; return true; }
        return false;
      };

      const char *const p = in.c_str();
      const usize n = in.size();
      usize i = 0;
      while (i < n && (p[i] == ' ' || p[i] == '\t')) { ++i; }
      if (i >= n) { return false; }

      if (p[i] == '#')
      {
        ++i;
        int d[8] = {0};
        usize count = 0;
        while (i < n && count < 8 && hex_digit(p[i], d[count])) { ++i; ++count; }
        if (count >= 6)
        {
          const u32 r = static_cast<u32>(d[0] * 16 + d[1]);
          const u32 g = static_cast<u32>(d[2] * 16 + d[3]);
          const u32 b = static_cast<u32>(d[4] * 16 + d[5]);
          out_rgb = (r << 16) | (g << 8) | b;
          return true;
        }
        if (count >= 3) // shorthand #rgb -> #rrggbb
        {
          const u32 r = static_cast<u32>(d[0] * 16 + d[0]);
          const u32 g = static_cast<u32>(d[1] * 16 + d[1]);
          const u32 b = static_cast<u32>(d[2] * 16 + d[2]);
          out_rgb = (r << 16) | (g << 8) | b;
          return true;
        }
        return false;
      }

      // rgb(...) / rgba(...): read the first three integer components.
      while (i < n && p[i] != '(') { ++i; }
      if (i >= n) { return false; }
      ++i;
      u32 comps[3] = {0, 0, 0};
      for (int c = 0; c < 3; ++c)
      {
        while (i < n && (p[i] == ' ' || p[i] == ',')) { ++i; }
        bool any = false;
        int val = 0;
        while (i < n && p[i] >= '0' && p[i] <= '9') { val = val * 10 + (p[i] - '0'); any = true; ++i; }
        if (!any) { return false; }
        comps[c] = static_cast<u32>(val > 255 ? 255 : val);
      }
      out_rgb = (comps[0] << 16) | (comps[1] << 8) | comps[2];
      return true;
    }

    // Rec. 601 luma; the frame is "dark" when the colour sits closer to black than white.
    auto color_is_dark(u32 rgb) -> bool
    {
      const u32 r = (rgb >> 16) & 0xFFu;
      const u32 g = (rgb >> 8) & 0xFFu;
      const u32 b = rgb & 0xFFu;
      return (r * 299u + g * 587u + b * 114u) / 1000u < 128u;
    }
  } // namespace

  auto set_titlebar_theme(Window window, const String &background, const String &foreground, const String &border)
      -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    // Record these colours for popup (floating-editor) title bars created later AND recolour
    // every already-open popup's bar live. Theme colours are app-wide, so sync unconditionally.
    _internal::platform_sync_popup_titlebar_theme(background, foreground, border);

    // Tint the native window frame/border to match the theme's title-bar background, so the OS
    // border follows the workbench instead of staying its default (white) colour.
    u32 frame_rgb = 0;
    if (parse_css_color_rgb(background, frame_rgb))
    {
      _internal::platform_apply_window_frame_theme(window, color_is_dark(frame_rgb), frame_rgb);
    }

    // No host title bar attached (e.g. it was cleared via set_window_titlebar): nothing to recolour.
    if (window_ptr(window)->titlebar_webview == nullptr)
    {
      return {};
    }

    // Each colour is embedded as a JSON string literal (already quoted + escaped) and assigned via setProperty,
    // so the value can only ever land as a CSS custom-property value — it cannot break out of the assignment.
    // Empty colours stringify to "" which is falsy, so `set` skips them and leaves the current value intact.
    const String bg = json_escape_for_string_literal(StringView(background.c_str(), background.size()));
    const String fg = json_escape_for_string_literal(StringView(foreground.c_str(), foreground.size()));
    const String bd = json_escape_for_string_literal(StringView(border.c_str(), border.size()));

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

    return _internal::webview_error_to_result(webview_eval(window_ptr(window)->titlebar_webview, js.c_str()),
                                              "webview_eval(titlebar theme)");
  }

  static auto percent_decode(const String &in) -> String
  {
    auto hex = [](char ch) -> int {
      if (ch >= '0' && ch <= '9')
      {
        return ch - '0';
      }
      if (ch >= 'a' && ch <= 'f')
      {
        return ch - 'a' + 10;
      }
      if (ch >= 'A' && ch <= 'F')
      {
        return ch - 'A' + 10;
      }
      return -1;
    };
    String out;
    const char *p = in.c_str();
    const usize n = in.size();
    for (usize i = 0; i < n; ++i)
    {
      if (p[i] == '%' && i + 2 < n)
      {
        const int hi = hex(p[i + 1]);
        const int lo = hex(p[i + 2]);
        if (hi >= 0 && lo >= 0)
        {
          out.push_back(static_cast<char>((hi << 4) | lo));
          i += 2;
          continue;
        }
      }
      out.push_back(p[i]);
    }
    return out;
  }

  // Extract the first JSON string element from a webview bind request array like `["..."]`.
  // The SPA side percent-encodes the payload before passing it, so the content between the
  // first pair of double quotes is plain ASCII with no quotes/backslashes to unescape — we
  // just slice it out and percent-decode it (same trick as the console-forwarding sink).
  static auto first_bridge_string_arg(const String &req) -> String
  {
    const char *p = req.c_str();
    while (*p != '\0' && *p != '"')
    {
      ++p;
    }
    if (*p != '"')
    {
      return {};
    }
    ++p;
    const char *const start = p;
    while (*p != '\0' && *p != '"')
    {
      ++p;
    }
    return String(StringView(start, static_cast<usize>(p - start)));
  }

  // The webview console is a trust boundary: extensions and page scripts can
  // log arbitrary objects which are persisted by the native logger. Keep this
  // final sink bounded and redact common credential-bearing key/value forms
  // even when a renderer-side redactor is bypassed or regresses.
  static auto redact_webview_log(const char *message) -> std::string
  {
    constexpr usize MAX_LOG_BYTES = 64U * 1024U;
    constexpr const char *REDACTED = "<REDACTED>";

    if (message == nullptr)
    {
      return {};
    }

    usize length = 0;
    while (length < MAX_LOG_BYTES && message[length] != '\0')
    {
      ++length;
    }
    const bool truncated = length == MAX_LOG_BYTES && message[length] != '\0';
    std::string output(message, length);

    const auto key_char = [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
             c == '.' || c == '-';
    };
    const auto sensitive_key = [](std::string_view key) {
      std::string upper;
      upper.reserve(key.size());
      for (const char c : key)
      {
        upper.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
      }
      constexpr std::string_view MARKERS[] = {"API_KEY",       "APIKEY",       "TOKEN",      "SECRET",
                                               "PASSWORD",      "PASSWD",       "CREDENTIAL", "PRIVATE_KEY",
                                               "PRIVATEKEY",    "ACCESS_KEY",   "ACCESSKEY",  "CLIENT_SECRET",
                                               "CLIENTSECRET",  "AUTHORIZATION"};
      for (const auto marker : MARKERS)
      {
        if (upper.find(marker) != std::string::npos)
        {
          return true;
        }
      }
      return false;
    };
    const auto equals_ascii_case_insensitive = [](std::string_view value, std::string_view expected) {
      if (value.size() != expected.size())
      {
        return false;
      }
      for (usize i = 0; i < value.size(); ++i)
      {
        const char a = value[i] >= 'a' && value[i] <= 'z' ? static_cast<char>(value[i] - 'a' + 'A') : value[i];
        const char b = expected[i] >= 'a' && expected[i] <= 'z'
                           ? static_cast<char>(expected[i] - 'a' + 'A')
                           : expected[i];
        if (a != b)
        {
          return false;
        }
      }
      return true;
    };

    usize i = 0;
    while (i < output.size())
    {
      if (!key_char(output[i]))
      {
        ++i;
        continue;
      }

      const usize key_start = i;
      while (i < output.size() && key_char(output[i]))
      {
        ++i;
      }
      const usize key_end = i;
      if (!sensitive_key(std::string_view(output).substr(key_start, key_end - key_start)))
      {
        continue;
      }

      usize cursor = key_end;
      if (cursor < output.size() && (output[cursor] == '"' || output[cursor] == '\''))
      {
        ++cursor; // closing quote around a JSON-style key
      }
      while (cursor < output.size() && std::isspace(static_cast<unsigned char>(output[cursor])))
      {
        ++cursor;
      }
      if (cursor >= output.size() || (output[cursor] != ':' && output[cursor] != '='))
      {
        continue;
      }
      ++cursor;
      while (cursor < output.size() && std::isspace(static_cast<unsigned char>(output[cursor])))
      {
        ++cursor;
      }

      usize value_start = cursor;
      char quote = '\0';
      if (value_start < output.size() && (output[value_start] == '"' || output[value_start] == '\''))
      {
        quote = output[value_start++];
      }

      // Authorization: Bearer/Basic credentials include a scheme followed by
      // whitespace. Redact both pieces as one value.
      usize value_end = value_start;
      if (equals_ascii_case_insensitive(std::string_view(output).substr(value_start, 6), "Bearer") ||
          equals_ascii_case_insensitive(std::string_view(output).substr(value_start, 5), "Basic"))
      {
        while (value_end < output.size() && !std::isspace(static_cast<unsigned char>(output[value_end])))
        {
          ++value_end;
        }
        while (value_end < output.size() && std::isspace(static_cast<unsigned char>(output[value_end])))
        {
          ++value_end;
        }
      }
      while (value_end < output.size() &&
             (quote != '\0' ? output[value_end] != quote
                            : !std::isspace(static_cast<unsigned char>(output[value_end])) && output[value_end] != ',' &&
                                  output[value_end] != ';' && output[value_end] != '&' && output[value_end] != '}'))
      {
        if (quote != '\0' && output[value_end] == '\\' && value_end + 1 < output.size())
        {
          value_end += 2;
        }
        else
        {
          ++value_end;
        }
      }

      output.replace(value_start, value_end - value_start, REDACTED);
      i = value_start + std::char_traits<char>::length(REDACTED);
    }

    if (truncated)
    {
      output.append(" <TRUNCATED>");
    }
    return output;
  }

  static const char *const LAVISTA_CONSOLE_FORWARD_JS = R"JS((function(){
  if (window.__lavistaConsoleForwarded) { return; }
  window.__lavistaConsoleForwarded = true;
  var fmt = function(a){
    if (typeof a === 'string') { return a; }
    if (a instanceof Error) { return (a.stack || a.message || String(a)); }
    try { return JSON.stringify(a); } catch (e) { return String(a); }
  };
  var send = function(level, args){
    try {
      var parts = [];
      var start = 0;
      // Apply console format directives (%c/%s/%d/%i/%f/%o/%O/%j/%%) the way
      // DevTools would, instead of dumping them verbatim into the host log.
      // %c consumes its CSS argument and contributes nothing to the text.
      if (args.length > 0 && typeof args[0] === 'string' && /%[csdifoOj%]/.test(args[0])) {
        var next = 1;
        var text = args[0].replace(/%([csdifoOj%])/g, function(m, d){
          if (d === '%') { return '%'; }
          if (next >= args.length) { return m; }
          var v = args[next++];
          if (d === 'c') { return ''; }
          if (d === 'd' || d === 'i') { return String(parseInt(v, 10)); }
          if (d === 'f') { return String(parseFloat(v)); }
          return fmt(v);
        });
        parts.push(text.replace(/^\s+/, ''));
        start = next;
      }
      for (var i = start; i < args.length; i++) { parts.push(fmt(args[i])); }
      var line = level + '\t' + parts.join(' ');
      if (window.__lavista_console_sink) { window.__lavista_console_sink(encodeURIComponent(line)); }
    } catch (e) {}
  };
  ['log','info','warn','error','debug'].forEach(function(level){
    var orig = (typeof console[level] === 'function') ? console[level].bind(console) : function(){};
    console[level] = function(){ send(level, arguments); return orig.apply(console, arguments); };
  });
  window.addEventListener('error', function(e){
    // Say WHERE, not just what. Two error families reach here with nothing useful
    // in `message`, and both used to log a single anonymous line:
    //   * a script error the platform MUTED because it considers the script
    //     cross-origin to the document -- WebKit reports the literal string
    //     "Script error." with a null `error` and an empty filename;
    //   * a RESOURCE load failure (script/img/link), which is an ErrorEvent on the
    //     element with no message at all -- previously logged as bare 'window error'.
    // Appending the filename/line, the failing element and the document URL is what
    // makes either one findable; a muted error at least names the document it
    // happened in, which is how a floating window's flood was traced.
    try {
      var detail = (e && e.error && e.error.stack) || (e && e.message) || 'window error';
      var where = [];
      if (e && e.filename) { where.push(e.filename + ':' + (e.lineno || 0) + ':' + (e.colno || 0)); }
      var target = e && e.target;
      if (target && target !== window && target.tagName) {
        where.push('<' + String(target.tagName).toLowerCase() + '>' +
                   (target.src || target.href ? ' ' + String(target.src || target.href) : ''));
      }
      try { where.push('in ' + document.location.href); } catch (_) {}
      // A cross-origin script error the engine MUTED arrives with message
      // "Script error.", no filename/line/col and a null `error` -- the document URL
      // above says WHICH document, but not which script. A muted error can only come
      // from a script the document loaded from a FOREIGN origin, so listing exactly
      // those collapses the search to that set (usually one). Runs only on the muted
      // shape, never for a resource-load error (those carry a tagged target above).
      var isMuted = (target === window || !target) && !(e && e.filename) && !(e && e.error);
      if (isMuted) {
        try {
          var here = document.location.origin;
          var foreign = [];
          var scripts = document.getElementsByTagName('script');
          for (var si = 0; si < scripts.length && foreign.length < 12; si++) {
            var src = scripts[si].src;
            if (!src) { continue; }
            var o = '';
            try { o = new URL(src, document.location.href).origin; } catch (_) {}
            if (o && o !== here) { foreign.push(src); }
          }
          where.push(foreign.length
            ? 'cross-origin scripts: ' + foreign.join(', ')
            : 'no cross-origin <script> in document (origin ' + here + ')');
        } catch (_) {}
      }
      if (where.length) { detail += ' [' + where.join(' | ') + ']'; }
      send('error', [ detail ]);
    } catch (_) {}
  }, true);
  // A worker that dies reports almost nothing to the page. Its ErrorEvent reaches
  // the parent with the message stripped whenever the engine considers the worker
  // script cross-origin -- the same muting that turns a page error into the bare
  // "Script error." -- and if nobody listens, the failure is silent altogether.
  // Wrapping the constructor is the only place that sees every worker, including
  // the ones created before any of our code could attach a listener to them.
  //
  // A Proxy construct trap rather than a wrapper function on purpose: it forwards
  // new.target, so `class X extends Worker` keeps working and the prototype chain
  // is untouched. Attaching a listener never cancels the event, so a worker that
  // already handles its own errors behaves exactly as before.
  try {
    var NativeWorker = window.Worker;
    if (typeof NativeWorker === 'function' && typeof Proxy === 'function') {
      window.Worker = new Proxy(NativeWorker, {
        construct: function(target, args, newTarget){
          var worker = Reflect.construct(target, args, newTarget || target);
          try {
            var url = '';
            try { url = String(args && args[0] || ''); } catch (_) {}
            worker.addEventListener('error', function(ev){
              try {
                var what = (ev && ev.message) || 'worker error';
                var at = ev && ev.filename
                  ? ev.filename + ':' + (ev.lineno || 0) + ':' + (ev.colno || 0) : url;
                send('error', [ 'worker error: ' + what + ' [' + at + ']' ]);
              } catch (_) {}
            });
            worker.addEventListener('messageerror', function(){
              try { send('error', [ 'worker message could not be deserialised [' + url + ']' ]); }
              catch (_) {}
            });
          } catch (_) {}
          return worker;
        }
      });
    }
  } catch (_) {}
  var isCancellation = function(r){
    // VS Code signals cancellation by rejecting with a "Canceled" sentinel
    // (name/message 'Canceled', or a CancellationError). These fire in bulk
    // during workbench shutdown and are expected control flow, not faults —
    // the workbench itself swallows them via onUnexpectedError. Don't forward
    // them as errors or the host log drowns in 'unhandledrejection: Canceled'.
    return !!r && (r.name === 'Canceled' || r.name === 'CancellationError' || r.message === 'Canceled');
  };
  window.addEventListener('unhandledrejection', function(e){
    try {
      var reason = e && e.reason;
      if (isCancellation(reason)) { return; }
      send('error', [ 'unhandledrejection: ' + ((reason && (reason.stack || reason.message)) || String(reason)) ]);
    } catch (_) {}
  });
})();)JS";

  static auto install_console_forwarding(Window window, webview_t target) -> Result<void>
  {
    if (window == nullptr || target == nullptr)
    {
      return fail("Console forwarding target webview is null");
    }

    AU_TRY_DISCARD(_internal::webview_error_to_result(webview_bind(
                                                          target, "__lavista_console_sink",
                                                          +[](const char *id, const char *req, void *arg) {
                                                            const Window window = static_cast<Window>(arg);
                                                            if (window == nullptr)
                                                            {
                                                              return;
                                                            }
                                                            auto *const state = window_ptr(window);
                                                            const webview_t sender = state->webview;

                                                            {
                                                              BindingCallbackScope callback_scope(*state);
                                                              String encoded;
                                                              if (req != nullptr)
                                                              {
                                                                const char *p = req;
                                                                while (*p != '\0' && *p != '"')
                                                                {
                                                                  ++p;
                                                                }
                                                                if (*p == '"')
                                                                {
                                                                  ++p;
                                                                  const char *start = p;
                                                                  while (*p != '\0' && *p != '"')
                                                                  {
                                                                    ++p;
                                                                  }
                                                                  encoded.assign(
                                                                      StringView(start,
                                                                                 static_cast<usize>(p - start)));
                                                                }
                                                              }

                                                              const String line = percent_decode(encoded);

                                                              const char *c = line.c_str();
                                                              char level = 'i';
                                                              const char *msg = c;
                                                              for (const char *q = c; *q != '\0'; ++q)
                                                              {
                                                                if (*q == '\t')
                                                                {
                                                                  level = (q == c) ? 'i' : *c;
                                                                  msg = q + 1;
                                                                  break;
                                                                }
                                                              }

                                                              const std::string redacted = redact_webview_log(msg);
                                                              auto &logger = au::auxid::get_thread_logger();
                                                              if (level == 'e')
                                                              {
                                                                logger.error("[webview] {}", redacted);
                                                              }
                                                              else if (level == 'w')
                                                              {
                                                                logger.warn("[webview] {}", redacted);
                                                              }
                                                              else
                                                              {
                                                                logger.info("[webview] {}", redacted);
                                                              }
                                                            }
                                                            return_window_binding_reply(state, sender, id, 0, "null");
                                                          },
                                                          window),
                                                      "webview_bind(__lavista_console_sink)"));

    AU_TRY_DISCARD(_internal::webview_error_to_result(webview_init(target, LAVISTA_CONSOLE_FORWARD_JS),
                                                      "webview_init(console-forward)"));
    (void) webview_eval(target, LAVISTA_CONSOLE_FORWARD_JS);
    return {};
  }

  auto load_embedded_bundle() -> Result<BundlePackView> { return _internal::platform_load_embedded_bundle(); }

  static auto failed_window_cleanup_quarantine() -> Vec<Window> &
  {
    // Deliberately process-lifetime storage: a failed destroy means an engine
    // may still own raw Window_T/context pointers. Retaining that allocation is
    // the only safe fallback when create_window cannot return the handle.
    static auto *const quarantined = new Vec<Window>();
    return *quarantined;
  }

  static auto destroy_or_quarantine_failed_window(Window window) -> void
  {
    if (window == nullptr)
    {
      return;
    }
    auto destroyed = destroy_window(window);
    if (destroyed.is_ok())
    {
      return;
    }

    auto &quarantined = failed_window_cleanup_quarantine();
    for (const Window retained : quarantined)
    {
      if (retained == window)
      {
        return;
      }
    }
    au::auxid::get_thread_logger().error("LaVista: retaining window after failed cleanup: {}",
                                         destroyed.unwrap_err());
    quarantined.push_back(window);
  }

  class WindowCreationCleanupScope
  {
  public:
    explicit WindowCreationCleanupScope(Window window) : window_(window) {}
    ~WindowCreationCleanupScope()
    {
      if (window_ != nullptr)
      {
        destroy_or_quarantine_failed_window(window_);
      }
    }

    WindowCreationCleanupScope(const WindowCreationCleanupScope &) = delete;
    auto operator=(const WindowCreationCleanupScope &) -> WindowCreationCleanupScope & = delete;

    auto release() -> void { window_ = nullptr; }

  private:
    Window window_ = nullptr;
  };

  auto create_window(const WindowCreateOptions &options) -> Result<Window>
  {
    const i32 width = options.width;
    const i32 height = options.height;
    const i32 x = options.x;
    const i32 y = options.y;
    const String &title = options.title;
    const String &spa_bundle_path = options.spa_bundle_path;

    if (width <= 0 || height <= 0)
    {
      return fail("Window size must be positive");
    }

    if (options.icon_path.empty())
    {
      return fail("WindowCreateOptions.icon_path is required (PNG, JPEG, or other format supported by stb_image)");
    }

    i32 window_x = x;
    i32 window_y = y;
    {
      auto disp_res = get_displays();
      if (disp_res.is_ok())
      {
        Vec<DisplayInfo> displays = std::move(disp_res).unwrap();
        if (displays.empty())
        {
          panic("No displays detected");
        }
        i32 eff_display = options.display_index;
        if (eff_display < 0 || eff_display >= static_cast<i32>(displays.size()))
        {
          eff_display = 0;
        }
        const DisplayInfo &target_display = displays[static_cast<usize>(eff_display)];
        if (window_x < 0 || window_y < 0)
        {
          window_x = target_display.x + (target_display.width - width) / 2;
          window_y = target_display.y + (target_display.height - height) / 2;
        }
      }
    }

    auto state = make_box<Window_T>();
    state->title = title;
    state->width = width;
    state->height = height;
    state->x = window_x;
    state->y = window_y;
    state->show_maximized_on_present = options.start_maximized && options.start_hidden;

    {
      auto native_result = _internal::platform_create_window(*state, width, height, window_x, window_y,
                                                             options.start_maximized, options.start_hidden, title,
                                                             options.icon_path);
      if (native_result.is_err())
      {
        auto native_error = std::move(native_result.unwrap_err());
        if (state->webview != nullptr)
        {
          Window partial = static_cast<Window>(state.release());
          destroy_or_quarantine_failed_window(partial);
        }
        return fail(std::move(native_error));
      }
    }

    auto set_title_result =
        _internal::webview_error_to_result(webview_set_title(state->webview, title.c_str()), "webview_set_title");
    if (set_title_result.is_err())
    {
      auto title_error = std::move(set_title_result.unwrap_err());
      Window partial = static_cast<Window>(state.release());
      destroy_or_quarantine_failed_window(partial);
      return fail(std::move(title_error));
    }

    {
      auto post_result = _internal::platform_apply_post_webview_setup(*state, width, height);
      if (post_result.is_err())
      {
        Window w = static_cast<Window>(state.release());
        destroy_or_quarantine_failed_window(w);
        return fail(std::move(post_result.unwrap_err()));
      }
    }

    Window window = static_cast<Window>(state.release());
    WindowCreationCleanupScope failed_creation_cleanup(window);

    // Restore maximized state now that the window and webview are set up. Done here
    // rather than via WS_MAXIMIZE at creation (which the custom frame ignores); the
    // window was created at its normal/restore bounds, so a toggle from that known
    // non-maximized state maximizes and fires a WM_SIZE that re-lays out the content.
    if (options.start_maximized && !options.start_hidden)
    {
      _internal::platform_toggle_maximize_window(window);
    }

    // Embedded pack wins over spa_bundle_path: parse the image into a process-
    // global index (served by the WebResourceRequested handler), validate the
    // entry exists in the pack, and skip the on-disk bundle checks entirely.
    filesystem::Path index_html;
    filesystem::Path bundle_dir_abs;
    if (options.spa_bundle_pack.valid())
    {
      auto parsed = _internal::BundlePack::parse(options.spa_bundle_pack.data, options.spa_bundle_pack.size);
      if (parsed.is_err())
      {
        return fail(std::move(parsed.unwrap_err()));
      }
      g_owned_bundle_pack = au::make_box<_internal::BundlePack>(std::move(parsed).unwrap());
      if (g_owned_bundle_pack->lookup(StringView("index.html", 10)) == nullptr)
      {
        return fail("embedded SPA bundle has no index.html entry");
      }
      _internal::set_active_bundle_pack(g_owned_bundle_pack.get());
      index_html = filesystem::Path("index.html"); // name only; the handler serves it from the pack
    }
    else
    {
      _internal::set_active_bundle_pack(nullptr);
      const filesystem::Path bundle_path(spa_bundle_path.c_str());
      index_html = bundle_path;
      filesystem::Path bundle_dir;

      AU_TRY_VAR(is_dir, filesystem::is_directory(bundle_path));
      if (is_dir)
      {
        index_html /= "index.html";
        AU_TRY_VAR(abs_bundle, filesystem::absolute(bundle_path));
        bundle_dir = std::move(abs_bundle);
      }
      else
      {
        AU_TRY_VAR(abs_parent, filesystem::absolute(bundle_path.parent_path()));
        bundle_dir = std::move(abs_parent);
      }

      AU_TRY_VAR(entry_exists, filesystem::exists(index_html));
      if (!entry_exists)
      {
        return fail("SPA entry file does not exist: {}", index_html.string());
      }

      AU_TRY_VAR(abs, filesystem::absolute(bundle_dir));
      bundle_dir_abs = std::move(abs);
    }

    if (auto console_result = install_console_forwarding(window, window_ptr(window)->webview);
        console_result.is_err())
    {
      au::auxid::get_thread_logger().warn("LaVista: console forwarding unavailable: {}", console_result.unwrap_err());
    }

    // Route window.open / target=_blank through the OS browser or the workbench opener instead
    // of letting WebView2 spawn a bare popup webview (see platform_install_new_window_handler).
    _internal::platform_install_new_window_handler(window);

    {
      auto chrome = install_window_chrome_bindings(window, window_ptr(window)->webview);
      if (chrome.is_err())
      {
        return fail(std::move(chrome.unwrap_err()));
      }
    }

    {
      // The handshake IS the bootstrap delivery (doc 03 / Axiom S2): it returns the
      // host-assembled, host-validated bootstrap JSON, string-escaped so the SPA
      // receives it as a string and runs the exact validator proven in conformance.
      // An empty bootstrap (host misconfiguration) yields an empty string, which the
      // SPA treats as a fatal bootstrap error — never a silent boot.
      const String bootstrap_payload = options.bootstrap_json;
      auto handshake_bind = bind_window_function(
          window, "LaVista_Handshake", [bootstrap_payload](const String &) -> String {
            if (bootstrap_payload.empty())
            {
              return String("\"\"");
            }
            return json_escape_for_string_literal(
                StringView(bootstrap_payload.c_str(), bootstrap_payload.size()));
          });
      if (handshake_bind.is_err())
      {
        return fail(std::move(handshake_bind.unwrap_err()));
      }
    }

    // OS clipboard bridge. The SPA calls `window.LaVista_WriteClipboard(encodeURIComponent(text))`
    // and `window.LaVista_ReadClipboard()` (a Promise resolving to the clipboard text). Routing
    // through the native clipboard avoids the WebView2 async-Clipboard-API permission gate.
    {
      auto write_clipboard_bind = bind_window_function(
          window, "LaVista_WriteClipboard", [window](const String &req) -> String {
            const String text = percent_decode(first_bridge_string_arg(req));
            auto r = _internal::platform_write_clipboard_text(window, StringView(text.c_str(), text.size()));
            return String(r.is_ok() ? "true" : "false");
          });
      if (write_clipboard_bind.is_err())
      {
        return fail(std::move(write_clipboard_bind.unwrap_err()));
      }

      auto read_clipboard_bind =
          bind_window_function(window, "LaVista_ReadClipboard", [window](const String &) -> String {
            String text;
            if (_internal::platform_read_clipboard_text(window, text).is_err())
            {
              return String("null"); // distinguish a bridge failure from a valid empty clipboard
            }
            return json_escape_for_string_literal(StringView(text.c_str(), text.size()));
          });
      if (read_clipboard_bind.is_err())
      {
        return fail(std::move(read_clipboard_bind.unwrap_err()));
      }
    }

    // Native drag-out bridge. The SPA's drag-start handler calls
    // `window.LaVista_StageFileDrag(encodeURIComponent(payload))` with the absolute paths of
    // the on-disk files being dragged, so the next native dragging session carries real file
    // references instead of a text promise (which Finder turns into a .textClipping holding
    // the path). macOS rewrites the WebKit pasteboard; win64 records the file for its served
    // route; linux (contract Phase 4a) copies into a per-drag temp dir named by the payload's
    // leading nonce (`nonce\n<path>...`) and RETURNS the staged temp paths so the SPA's
    // text/uri-list points at a disposable copy, not the user's file. The binding resolves to
    // the op's string payload on success (linux: newline-joined staged paths, the contract
    // gate's source of truth; win64/mac: the input echoed) and to an empty string on failure.
    {
      auto stage_file_drag_bind = bind_window_function(
          window, "LaVista_StageFileDrag", [window](const String &req) -> String {
            const String paths = percent_decode(first_bridge_string_arg(req));
            auto r = _internal::platform_stage_file_drag(window, StringView(paths.c_str(), paths.size()));
            const String out = r.is_ok() ? std::move(r).unwrap() : String();
            return json_escape_for_string_literal(StringView(out.c_str(), out.size()));
          });
      if (stage_file_drag_bind.is_err())
      {
        return fail(std::move(stage_file_drag_bind.unwrap_err()));
      }

      // Drag-out temp base directory (contract Phase 4a). The SPA queries this ONCE at startup
      // and caches it, so during a later dragstart it can synchronously name the same file://
      // URIs that `LaVista_StageFileDrag` will populate under `<base>/lavista-dragout-<nonce>/...`
      // (there is no synchronous JS->host bridge on WebKitGTK to return them at drag time).
      // Resolves to the base path on linux (and reaps stale temp dirs from prior sessions while
      // there) and to an empty string on win64/mac, which have no SPA-visible temp lane.
      auto drag_stage_dir_bind = bind_window_function(
          window, "LaVista_DragStageBaseDir", [](const String &) -> String {
            auto r = _internal::platform_drag_stage_dir();
            const String out = r.is_ok() ? std::move(r).unwrap() : String();
            return json_escape_for_string_literal(StringView(out.c_str(), out.size()));
          });
      if (drag_stage_dir_bind.is_err())
      {
        return fail(std::move(drag_stage_dir_bind.unwrap_err()));
      }

      // The staging bridge above rides the drag the PAGE starts, which on Windows can only
      // ever carry one regular file (Chromium's `DownloadURL` names a single filename and
      // url). For a folder or a multi-selection the SPA cancels its own dragstart and calls
      // `window.LaVista_BeginFileDrag(encodeURIComponent(paths.join('\n')))` instead, and
      // the host runs the OS drag itself. Answers `false` where there is no host drag
      // source, so the SPA can leave Chromium's drag alone.
      auto begin_file_drag_bind = bind_window_function(
          window, "LaVista_BeginFileDrag", [window](const String &req) -> String {
            const String paths = percent_decode(first_bridge_string_arg(req));
            auto r = _internal::platform_begin_file_drag(window, StringView(paths.c_str(), paths.size()));
            return String(r.is_ok() ? "true" : "false");
          });
      if (begin_file_drag_bind.is_err())
      {
        return fail(std::move(begin_file_drag_bind.unwrap_err()));
      }
    }

#if LAVISTA_TEST_AFFORDANCES
    // QA-only: expose the shared navigation policy (contract Phase 2b) for the contract
    // gate's DIRECT verdict assertions (contract.nav-policy). The full navigation stack
    // (WebView2 NavigationStarting / WKNavigationDelegate / WebKitGTK decide-policy) cannot
    // be driven synthetically, so the gate asserts against nav_policy::decide itself --
    // through the SAME Context (this platform's SPA origin) the real hooks build, so the
    // verdicts it checks are the verdicts the engine hooks act on. The real-gesture capture
    // side stays a manual check ([contract:nav-policy]).
    //
    // Input: `LaVista_EvaluateNavPolicy(encodeURIComponent("<kind>\n<url>"))` where kind is
    // "top" (top-level navigation) or "new" (window.open / new-window). Output: the verdict
    // token (allow-in-place | open-native-popup | open-os-browser | dispatch-open-uri | deny).
    {
      auto nav_policy_bind = bind_window_function(window, "LaVista_EvaluateNavPolicy", [](const String &req) -> String {
        const String arg = percent_decode(first_bridge_string_arg(req));
        const std::string_view whole(arg.c_str(), arg.size());
        const auto nl = whole.find('\n');
        const std::string_view kind_s = nl == std::string_view::npos ? std::string_view() : whole.substr(0, nl);
        const std::string_view url = nl == std::string_view::npos ? whole : whole.substr(nl + 1);
        const nav_policy::NavKind kind =
            kind_s == std::string_view("new") ? nav_policy::NavKind::NewWindow : nav_policy::NavKind::TopLevel;
        const String origin = _internal::platform_spa_origin_prefix();
        const nav_policy::Context ctx{std::string_view(origin.c_str(), origin.size())};
        const char *const token = nav_policy::verdict_token(nav_policy::decide(ctx, kind, url));
        return json_escape_for_string_literal(StringView(token));
      });
      if (nav_policy_bind.is_err())
      {
        return fail(std::move(nav_policy_bind.unwrap_err()));
      }
    }

    // QA-only: expose the portable colour-scheme query (contract Phase 3b) for the contract
    // gate's driven checks (contract.color-scheme-query and the flip test). This is the SAME
    // op the host's ColorSchemeChanged listener calls to build the event payload, reading the
    // same OS source the raise site watches, so a gate that flips the OS scheme can assert the
    // query agrees with the event it just observed. Output: JSON `{"dark":bool,"highContrast":bool}`.
    {
      auto color_scheme_bind = bind_window_function(window, "LaVista_QueryColorScheme", [](const String &) -> String {
        const ColorScheme scheme = _internal::platform_query_color_scheme();
        String out = "{\"dark\":";
        out += scheme.dark ? "true" : "false";
        out += ",\"highContrast\":";
        out += scheme.high_contrast ? "true" : "false";
        out += "}";
        return out;
      });
      if (color_scheme_bind.is_err())
      {
        return fail(std::move(color_scheme_bind.unwrap_err()));
      }
    }
#endif

    auto spa_result = _internal::load_spa_bundle_into_webview(window, window_ptr(window)->webview, index_html,
                                                              bundle_dir_abs, options.spa_query);
    if (spa_result.is_err())
    {
      return fail(std::move(spa_result.unwrap_err()));
    }

    {
      auto html_res = _internal::build_default_titlebar_html(title, options.icon_path, options.titlebar_theme);
      if (html_res.is_err())
      {
        return fail(std::move(html_res.unwrap_err()));
      }
      String default_titlebar = std::move(html_res).unwrap();
      auto tb_res = set_window_titlebar(window, default_titlebar, 40);
      if (tb_res.is_err())
      {
        return fail(std::move(tb_res.unwrap_err()));
      }
      // Record what a popup (floating-editor) window needs to build an identical host
      // title bar (see platform_set_popup_titlebar_defaults / open_webview2_popup).
      _internal::platform_set_popup_titlebar_defaults(options.titlebar_theme, options.icon_path);
    }

    // Some embedded browser implementations present their native parent while a
    // controller is being attached. Re-apply the requested hidden state only
    // after the content and title-bar controllers are both fully constructed.
    if (options.start_hidden)
    {
      auto hidden = _internal::platform_hide_window(window);
      if (hidden.is_err())
      {
        return fail(std::move(hidden.unwrap_err()));
      }
    }

    failed_creation_cleanup.release();
    return window;
  }

  auto show_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_show_window(window);
  }

  auto hide_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_hide_window(window);
  }

  auto request_window_close(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    _internal::platform_close_window(window);
    return {};
  }

  auto destroy_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    auto *const state = window_ptr(window);
    if (state->binding_callback_active)
    {
      return fail("Cannot destroy a window from inside one of its binding callbacks");
    }

    // webview's queued binding records and reply dispatches retain raw LaVista
    // pointers. Stop every producer and cross both teardown barriers before
    // freeing contexts or engines. This is operation-bounded rather than
    // time-bounded: failure leaves the window alive, which is safer than
    // guessing that an asynchronous callback has completed.
    auto quiescence_result = begin_binding_quiescence(*state);
    if (quiescence_result.is_err())
    {
      return fail(std::move(quiescence_result.unwrap_err()));
    }

    constexpr u32 MAX_BINDING_QUIESCENCE_DRAIN_PUMPS = 1024;
    u32 pumps = 0;
    while ((state->binding_quiescence_stage != 3 || state->binding_reply_dispatches_pending > 0) &&
           pumps < MAX_BINDING_QUIESCENCE_DRAIN_PUMPS)
    {
      if (!_internal::platform_pump_events(window))
      {
        break;
      }
      ++pumps;
    }
    if (state->binding_quiescence_stage != 3 || state->binding_reply_dispatches_pending > 0)
    {
      return fail("Cannot destroy a window before its binding dispatches are quiescent");
    }

    for (const auto &binding : window_ptr(window)->binding_contexts)
    {
      webview_unbind(window_ptr(window)->webview, binding.first.c_str());
    }
    window_ptr(window)->binding_contexts.clear();
    window_ptr(window)->callbacks.clear();

    for (const auto &binding : window_ptr(window)->json_binding_contexts)
    {
      webview_unbind(window_ptr(window)->webview, binding.first.c_str());
    }
    window_ptr(window)->json_binding_contexts.clear();
    window_ptr(window)->json_binding_handlers.clear();

    if (window_ptr(window)->chrome_bind_ctx && window_ptr(window)->chrome_bind_ctx->sender != nullptr)
    {
      unbind_chrome(window_ptr(window)->chrome_bind_ctx->sender);
    }
    window_ptr(window)->chrome_bind_ctx.reset();

    unbind_start_drag(window_ptr(window)->webview);
    if (window_ptr(window)->titlebar_webview != nullptr)
    {
      unbind_start_drag(window_ptr(window)->titlebar_webview);
    }

    if (window_ptr(window)->titlebar_webview != nullptr)
    {
      auto tb_destroy = _internal::platform_destroy_titlebar_webview(window);
      if (tb_destroy.is_err())
      {
        // The platform retained the failed titlebar handle. Retain the content
        // engine and Window_T as well so a caller can retry without any queued
        // dispatch observing freed state.
        return fail(std::move(tb_destroy.unwrap_err()));
      }
    }

    _internal::platform_prepare_content_webview_destroy(window);
    auto destroy_result =
        _internal::webview_error_to_result(webview_destroy(window_ptr(window)->webview), "webview_destroy");
    if (destroy_result.is_err())
    {
      // All binding producers are quiescent, but the engine itself did not
      // report successful destruction. Keep its handle/state rather than
      // guessing whether a partial teardown made deletion safe.
      _internal::platform_restore_content_webview_after_failed_destroy(window);
      return fail(std::move(destroy_result.unwrap_err()));
    }
    window_ptr(window)->webview = nullptr;
    window_ptr(window)->running = false;

    _internal::platform_destroy_native(window);

    for (const auto &temp_file : window_ptr(window)->temp_files)
    {
      std::error_code ec;
      filesystem::fs::remove(temp_file, ec);
    }

    // create_window allocates Window_T through Auxid's HeapAllocator-backed
    // Box. Re-adopt the released pointer with the matching deleter; plain
    // `delete` is an allocator mismatch (and is diagnosed by ASan).
    Box<Window_T> owned_state(window_ptr(window));
    return {};
  }

  // Starts the SPA load that create_window left for the event loop (Windows only; see
  // Window_T::pending_spa_url). A failed navigate is logged: the window stays up, blank.
  static auto navigate_pending_spa(Window window) -> void
  {
    auto *const state = window_ptr(window);
    if (state->pending_spa_url.empty())
    {
      return;
    }
    const String url = std::move(state->pending_spa_url);
    state->pending_spa_url = String();
    if (webview_navigate(state->webview, url.c_str()) != WEBVIEW_ERROR_OK)
    {
      au::auxid::get_thread_logger().error("webview_navigate(spa bundle) failed");
    }
  }

  auto update_window(Window window) -> bool
  {
    if (window == nullptr || !window_ptr(window)->running || window_ptr(window)->webview == nullptr)
    {
      return false;
    }

    navigate_pending_spa(window);

    if (!_internal::platform_pump_events(window))
    {
      return false;
    }

    _internal::platform_sync_window_frame_from_native(window);

    // Vetoable-close watchdog: if a close request was deferred for the SPA shutdown
    // handshake but never confirmed in time, force the close so a hung or unresponsive
    // renderer can't keep the window alive forever. The SPA extends the deadline with
    // extend_window_close keep-alives while the handshake is legitimately in flight
    // (S5) -- a save prompt can sit on the user for minutes -- so the timeout measures
    // SILENCE, not total handshake duration: it fires only when the renderer's event
    // loop has stopped answering. A confirm/cancel from the SPA ends it sooner.
    {
      constexpr auto CLOSE_HANDSHAKE_TIMEOUT = std::chrono::seconds(10);
      auto *const st = window_ptr(window);
      if (st->close_requested && !st->close_confirmed)
      {
        const auto last_sign_of_life =
            st->close_extended_at > st->close_requested_at ? st->close_extended_at : st->close_requested_at;
        if ((std::chrono::steady_clock::now() - last_sign_of_life) >= CLOSE_HANDSHAKE_TIMEOUT)
        {
          au::auxid::get_thread_logger().warn(
              "Close handshake watchdog: no keep-alive from the renderer within the timeout; forcing the close");
          // Detach the renderer engine(s) before any teardown step runs: the renderer
          // has already proven unresponsive, and the binding-quiescence unbind path
          // below must fail fast rather than wait on it (on win64 it otherwise pumps a
          // nested message loop for a WebView2 completion a wedged renderer never
          // delivers, parking the host loop and making the hung window immortal).
          _internal::platform_detach_renderer_for_forced_teardown(window);
          st->close_confirmed = true;
          st->close_teardown_requested = true;
        }
      }
    }

    auto *const state = window_ptr(window);
    if (state->close_teardown_requested && state->binding_quiescence_stage == 0)
    {
      // A close transition never frees engine-owned callbacks directly. Unbind
      // their producers and let the two-phase UI-queue barrier make update_window
      // return false only after every pre-existing invocation and reply is done.
      (void) begin_binding_quiescence(*state);
    }

    return window_ptr(window)->running;
  }

  auto wait_for_events(Window window, u32 timeout_ms) -> void
  {
    if (window == nullptr || !window_ptr(window)->running || window_ptr(window)->webview == nullptr)
    {
      return;
    }
    navigate_pending_spa(window);
    _internal::platform_wait_events(window, timeout_ms);
  }

  auto get_window_size(Window window) -> Result<Pair<i32, i32>>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    _internal::platform_sync_window_frame_from_native(window);
    return Pair<i32, i32>{window_ptr(window)->width, window_ptr(window)->height};
  }

  auto get_window_position(Window window) -> Result<Pair<i32, i32>>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    _internal::platform_sync_window_frame_from_native(window);
    return Pair<i32, i32>(window_ptr(window)->x, window_ptr(window)->y);
  }

  auto get_window_placement(Window window) -> Result<WindowPlacement>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_get_window_placement(window);
  }

  auto get_window_title(Window window) -> Result<String>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return window_ptr(window)->title;
  }

  auto eval_window_script(Window window, const String &javascript) -> Result<void>
  {
#if LAVISTA_TEST_AFFORDANCES
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (window_ptr(window)->webview == nullptr)
    {
      return fail("Window has no content webview");
    }
    return _internal::webview_error_to_result(webview_eval(window_ptr(window)->webview, javascript.c_str()),
                                              "webview_eval");
#else
    // LAVISTA_TEST_AFFORDANCES=0: the declaration stays so every consumer and
    // example keeps compiling and linking, but no script-injection path is
    // compiled into this library.
    (void) window;
    (void) javascript;
    return fail("test affordances are not compiled into this build");
#endif
  }

  auto focus_window_content(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (window_ptr(window)->webview == nullptr)
    {
      return fail("Window has no content webview");
    }
    return _internal::platform_focus_window_content(window);
  }

  auto get_window_native_handle(Window window) -> Result<u64>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    // Windows returns the HWND; X11 returns the XID -- both are stable integer
    // ids a caller outside LaVista can compare against the platform's notion of
    // the focused window, which is exactly what the test adapter's foreground
    // guard needs before it injects global input. Wayland and the headless
    // fallback have no such id and say so rather than inventing one.
    const u64 id = _internal::platform_native_window_id(window);
    if (id == 0)
    {
      return fail("this window has no stable native window id on this platform/backend");
    }
    return id;
  }

  auto window_has_input_focus(Window window) -> bool
  {
    if (window == nullptr)
    {
      return false;
    }
    return _internal::platform_window_has_input_focus(window);
  }

  auto set_window_title(Window window, const String &title) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    auto set_title_result = _internal::webview_error_to_result(
        webview_set_title(window_ptr(window)->webview, title.c_str()), "webview_set_title");
    if (set_title_result.is_err())
    {
      return fail(std::move(set_title_result.unwrap_err()));
    }
    window_ptr(window)->title = title;

    // The visible title bar is a separate webview whose text was baked into its HTML at
    // creation; webview_set_title above only reaches the Win32 caption (taskbar/alt-tab).
    // Push the new text into the title span too. Embedded as a JSON string literal and
    // assigned via textContent, so the value cannot inject markup or break the script.
    if (window_ptr(window)->titlebar_webview != nullptr)
    {
      const String text = json_escape_for_string_literal(StringView(title.c_str(), title.size()));
      String js;
      js.reserve(text.size() + 96);
      js += "(function(){var t=document.querySelector('.lavista-tb-title');if(!t)return;t.textContent=";
      js += text;
      js += ";})();";
      auto eval_result = _internal::webview_error_to_result(
          webview_eval(window_ptr(window)->titlebar_webview, js.c_str()), "webview_eval(titlebar title)");
      if (eval_result.is_err())
      {
        return fail(std::move(eval_result.unwrap_err()));
      }
    }
    return {};
  }

  auto set_window_size(Window window, i32 width, i32 height) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (width <= 0 || height <= 0)
    {
      return fail("Window size must be positive");
    }

    auto r = _internal::platform_set_window_size(window, width, height);
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(window)->width = width;
    window_ptr(window)->height = height;
    return {};
  }

  auto set_window_position(Window window, i32 x, i32 y) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    auto r = _internal::platform_set_window_position(window, x, y);
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(window)->x = x;
    window_ptr(window)->y = y;
    return {};
  }

  auto set_window_drag_strip(Window window, const WindowDragStripOptions &drag_strip_options) -> Result<void>
  {
    return apply_window_drag_strip(window, drag_strip_options);
  }

  // ---- S5 3C window-state ops (thin wrappers over the platform layer) ---------------------

  auto minimize_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    _internal::platform_minimize_window(window);
    return {};
  }

  auto maximize_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    _internal::platform_maximize_window(window);
    return {};
  }

  auto unmaximize_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    _internal::platform_unmaximize_window(window);
    return {};
  }

  auto is_window_maximized(Window window) -> Result<bool>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_window_is_maximized(window);
  }

  auto set_window_fullscreen(Window window, bool fullscreen) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_set_fullscreen(window, fullscreen);
  }

  auto is_window_fullscreen(Window window) -> Result<bool>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_window_is_fullscreen(window);
  }

  auto move_window_top(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    _internal::platform_move_window_top(window);
    return {};
  }

  auto focus_window(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    return _internal::platform_focus_window_content(window);
  }

  auto set_window_event_listener(std::function<void(Window, WindowStateEventKind)> listener) -> void
  {
    if (!listener)
    {
      _internal::set_window_event_listener_internal({});
      return;
    }
    _internal::set_window_event_listener_internal(
        [cb = std::move(listener)](Window window, u8 kind) { cb(window, static_cast<WindowStateEventKind>(kind)); });
  }

  auto set_renderer_death_listener(std::function<void(Window, RendererDeathReason)> listener) -> void
  {
    if (!listener)
    {
      _internal::set_renderer_death_listener_internal({});
      return;
    }
    _internal::set_renderer_death_listener_internal(
        [cb = std::move(listener)](Window window, u8 reason) { cb(window, static_cast<RendererDeathReason>(reason)); });
  }

  auto bind_window_event(Window window, const String &event, const std::function<void(const String &)> &callback)
      -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (event.empty())
    {
      return fail("Event name cannot be empty");
    }
    if (window_ptr(window)->bindings_unbound_for_teardown)
    {
      return fail("Cannot bind a window event after binding teardown has started");
    }

    const String event_key(event.c_str());
    if (window_ptr(window)->json_binding_handlers.find(event_key) != nullptr)
    {
      return fail("Name is already bound as a window function; unbind it first");
    }

    window_ptr(window)->callbacks[event_key] = callback;

    auto binding_ctx = make_box<BindingContext_T>();
    binding_ctx->window = window;
    binding_ctx->event = event_key;

    auto bind_result = _internal::webview_error_to_result(
        webview_bind(window_ptr(window)->webview, event.c_str(), binding_thunk, binding_ctx.get()), "webview_bind");
    if (bind_result.is_err())
    {
      return fail(std::move(bind_result.unwrap_err()));
    }

    window_ptr(window)->binding_contexts.insert(event_key, std::move(binding_ctx));
    return {};
  }

  auto unbind_window_event(Window window, const String &event) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (event.empty())
    {
      return fail("Event name cannot be empty");
    }

    auto unbind_result = _internal::webview_error_to_result(webview_unbind(window_ptr(window)->webview, event.c_str()),
                                                            "webview_unbind");
    if (unbind_result.is_err())
    {
      return fail(std::move(unbind_result.unwrap_err()));
    }
    window_ptr(window)->callbacks.erase(event);
    if (auto *const context = window_ptr(window)->binding_contexts.find(event); context != nullptr)
    {
      window_ptr(window)->retired_binding_contexts.push_back(std::move(*context));
    }
    window_ptr(window)->binding_contexts.erase(event);
    return {};
  }

  auto bind_window_function(Window window, const String &name, const std::function<String(const String &)> &handler)
      -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (name.empty())
    {
      return fail("Function name cannot be empty");
    }
    if (window_ptr(window)->bindings_unbound_for_teardown)
    {
      return fail("Cannot bind a window function after binding teardown has started");
    }

    const String name_key(name.c_str());
    if (window_ptr(window)->callbacks.find(name_key) != nullptr)
    {
      return fail("Name is already bound as a window event; unbind it first");
    }

    window_ptr(window)->json_binding_handlers[name_key] = handler;

    if (window_ptr(window)->json_binding_contexts.find(name_key) != nullptr)
    {
      return {};
    }

    auto binding_ctx = make_box<JsonBindingContext_T>();
    binding_ctx->window = window;
    binding_ctx->name = name_key;

    auto bind_result = _internal::webview_error_to_result(
        webview_bind(window_ptr(window)->webview, name.c_str(), json_binding_thunk, binding_ctx.get()),
        "webview_bind(window function)");
    if (bind_result.is_err())
    {
      window_ptr(window)->json_binding_handlers.erase(name_key);
      return fail(std::move(bind_result.unwrap_err()));
    }

    window_ptr(window)->json_binding_contexts.insert(name_key, std::move(binding_ctx));
    return {};
  }

  auto unbind_window_function(Window window, const String &name) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (name.empty())
    {
      return fail("Function name cannot be empty");
    }

    const String name_key(name.c_str());
    if (window_ptr(window)->json_binding_contexts.find(name_key) == nullptr)
    {
      return fail("Function is not bound");
    }

    auto unbind_result =
        _internal::webview_error_to_result(webview_unbind(window_ptr(window)->webview, name.c_str()), "webview_unbind");
    if (unbind_result.is_err())
    {
      return fail(std::move(unbind_result.unwrap_err()));
    }
    window_ptr(window)->json_binding_handlers.erase(name_key);
    if (auto *const context = window_ptr(window)->json_binding_contexts.find(name_key); context != nullptr)
    {
      window_ptr(window)->retired_json_binding_contexts.push_back(std::move(*context));
    }
    window_ptr(window)->json_binding_contexts.erase(name_key);
    return {};
  }

  auto bind_window_menu_button(Window window, const std::function<void()> &callback) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    window_ptr(window)->menu_button_callback = callback;
    window_ptr(window)->menu_button_callback_bound = true;
    return {};
  }

  auto unbind_window_menu_button(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    window_ptr(window)->menu_button_callback_bound = false;
    return {};
  }

  auto bind_window_before_close(Window window, const std::function<void()> &callback) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    window_ptr(window)->before_close_callback = callback;
    window_ptr(window)->before_close_callback_bound = true;
    return {};
  }

  auto unbind_window_before_close(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    window_ptr(window)->before_close_callback_bound = false;
    return {};
  }

  auto confirm_window_close(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    auto *const state = window_ptr(window);
    // Only act on a close that was actually deferred; otherwise this is a no-op
    // so callers can confirm unconditionally. Every caller, native or bound,
    // crosses the same unbind + two-phase dispatch barrier before update_window
    // reports the window stopped.
    if (state->close_requested)
    {
      state->close_confirmed = true;
      state->close_teardown_requested = true;
    }
    return {};
  }

  auto cancel_window_close(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    // Clear the deferred-close state so the watchdog stops and a future close request
    // re-runs the before-close callback. The window keeps running.
    auto *const state = window_ptr(window);
    if (state->binding_quiescence_stage != 0)
    {
      return fail("Cannot cancel a window close after binding teardown has started");
    }
    state->close_requested = false;
    state->close_confirmed = false;
    state->close_teardown_requested = false;
    return {};
  }

  auto extend_window_close(Window window) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }

    // S5 keep-alive for a deferred close: proof the renderer's event loop is still
    // turning while the shutdown handshake waits (async joins, or a save prompt
    // waiting on the user). Only meaningful between the close request and its
    // confirm/cancel; otherwise a no-op so callers can extend unconditionally.
    auto *const state = window_ptr(window);
    if (state->close_requested && !state->close_confirmed)
    {
      state->close_extended_at = std::chrono::steady_clock::now();
    }
    return {};
  }

  auto dispatch_window_event(Window window, const String &event_name, const String &detail_json) -> Result<void>
  {
    if (window == nullptr)
    {
      return fail("Window is null");
    }
    if (event_name.empty())
    {
      return fail("Event name cannot be empty");
    }

    const String safe_event_name = json_escape_for_string_literal(StringView(event_name.c_str(), event_name.size()));
    const String safe_detail_json = detail_json.empty() ? String("null") : detail_json;

    String js;
    js.reserve(safe_event_name.size() + safe_detail_json.size() + 256);
    js += "(function(){"
          "var __lvName=";
    js += safe_event_name;
    js += ";var __lvDetail=";
    js += safe_detail_json;
    js += ";window.dispatchEvent(new CustomEvent(__lvName,{detail:__lvDetail}));"
          "})();";

    return _internal::webview_error_to_result(webview_eval(window_ptr(window)->webview, js.c_str()),
                                              "webview_eval(dispatch event)");
  }

  auto dispatch_window_event_text(Window window, const String &event_name, const String &detail_text) -> Result<void>
  {
    const String detail_json = json_escape_for_string_literal(StringView(detail_text.c_str(), detail_text.size()));
    return dispatch_window_event(window, event_name, detail_json);
  }

  auto set_external_file_drop_resolver(
      std::function<std::string(const std::string &window_id, unsigned x, unsigned y,
                                const std::vector<std::wstring> &paths)>
          resolver) -> void
  {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    // The platform TU owns the storage + dispatch; forward there. win64 captures the drop
    // through the WebView2 WebMessage round-trip, Linux through a GtkDropTarget on the content
    // WebKitWebView, macOS through NSDraggingDestination on the content WKWebView -- all three
    // funnel into the same resolve_and_dispatch_external_drop tail.
    _internal::set_external_drop_resolver(std::move(resolver));
#else
    (void) resolver; // no external-drop capture arm on this platform (S4 / DR-1)
#endif
  }

  auto inject_external_file_drop(Window window, unsigned x, unsigned y,
                                 const std::vector<std::wstring> &paths) -> Result<String>
  {
#if !LAVISTA_TEST_AFFORDANCES
    // LAVISTA_TEST_AFFORDANCES=0: declaration retained, synthesis excluded. Real
    // OS drops are unaffected -- they enter resolve_and_dispatch_external_drop
    // from the platform WebMessage capture, not from here.
    (void) window;
    (void) x;
    (void) y;
    (void) paths;
    return fail("test affordances are not compiled into this build");
#else
    if (window == nullptr)
    {
      return fail("Window is null");
    }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    // Enter the SAME resolve + dispatch tail the real drop capture uses (registered resolver ->
    // resolve_external_drop -> real renderer dispatch); only the OS->path hop is skipped
    // (WebView2's DOM->get_Path round-trip on win64, the GtkDropTarget's GdkFileList on Linux,
    // the dragging pasteboard's file URLs on macOS).
    const std::string payload =
        _internal::resolve_and_dispatch_external_drop(window_ptr(window)->webview, x, y, paths);
    return String(payload.c_str());
#else
    (void) x;
    (void) y;
    (void) paths;
    return fail("external file drop is not implemented on this platform");
#endif // _WIN32 || __APPLE__ || __linux__
#endif // LAVISTA_TEST_AFFORDANCES
  }

  auto post_binary_data(Window window, const Span<const u8> &buffer) -> Result<void>
  {
    AU_TRY_VAR(tag, _internal::platform_post_binary_data(window, buffer));
    if (!tag.empty())
    {
      return dispatch_window_event_text(window, "lavista-bin-ready", tag);
    }
    return {};
  }

} // namespace LaVista
