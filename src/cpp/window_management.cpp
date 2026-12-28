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

#include <chrono>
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

#include <navigation_policy.hpp> // shared navigation policy; QA verdict binding

// Scripted automation affordances (eval_window_script, inject_external_file_drop).
// Declared unconditionally in the module interface; their implementations are
// compiled only when the consumer asks for them. See the LaVista CMakeLists.
#ifndef LAVISTA_TEST_AFFORDANCES
#  define LAVISTA_TEST_AFFORDANCES 1
#endif
#if LAVISTA_TEST_AFFORDANCES != 0 && LAVISTA_TEST_AFFORDANCES != 1
#  error "LAVISTA_TEST_AFFORDANCES must be 0 or 1"
#endif

module lavista.definitions;

import lavista;
import lavista.internal;

AU_PROFILE(trusted, "drives the webview, a C library, through raw handles, and takes a window apart in steps that "
                    "callbacks of the webview confirm. The text it sends and reads is in page_scripts.cpp");

namespace lavista
{
  namespace
  {
    // Owns the parsed embedded-bundle index for the app's lifetime; the process-
    // global active_bundle_pack points into it. One SPA pack per process.
    Box<_internal::BundlePack> g_owned_bundle_pack{nullptr};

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
      return fail(Status::Failed, "webview_unbind({}) failed with webview error code {}", name, static_cast<int>(result));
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
      return fail(Status::InvalidState, "Cannot quiesce a window from inside one of its binding callbacks");
    }
    if (state.webview == nullptr)
    {
      return fail(Status::InvalidState, "Cannot quiesce a window without a content webview");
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
      return fail(Status::Failed, "Failed to dispatch the first binding teardown barrier");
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
    if (!is_open(window) || sender == nullptr)
    {
      return fail(Status::InvalidState, "Cannot drain bindings for a null webview");
    }

    auto barrier = make_box<SynchronousWebviewBarrier>();
    barrier->sender = sender;
    barrier->stage = 1;
    const webview_error_t phase_one_result =
        webview_dispatch(sender, synchronous_webview_barrier_phase_one, barrier.get());
    if (WEBVIEW_FAILED(phase_one_result))
    {
      return fail(Status::Failed, "Failed to dispatch the first webview binding barrier");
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
        return fail(Status::Failed, "Failed to dispatch the second webview binding barrier");
      }
      // A successful dispatch may still own this callback argument. Keep the
      // tiny barrier allocation alive along with the undestroyed webview rather
      // than returning a dangling stack/heap pointer on this fail-closed path.
      (void) barrier.release();
      return fail(Status::Failed, "Webview binding barrier did not complete");
    }
    if (window_ptr(window)->binding_reply_dispatches_pending > 0)
    {
      return fail(Status::Failed, "Webview binding replies remained after its teardown barrier");
    }
    return {};
  }

  static auto binding_thunk(const char *id, const char *req, void *arg) -> void
  {
    auto *ctx = static_cast<BindingContext_T *>(arg);
    if (ctx == nullptr || !is_open(ctx->window))
    {
      return;
    }

    auto *const state = window_ptr(ctx->window);
    const auto *const stored_callback = state->callbacks.find(ctx->event);
    if (stored_callback)
    {
      // unbind_window_event is valid inside the callback. Invoke a copy so
      // erasing the map entry cannot destroy the active function.
      const SharedCallback<auto(StringView)->void> callback = *stored_callback;
      const BindingCallbackScope callback_scope(*state);
      callback(String(req == nullptr ? "" : req));
    }

    return_window_binding_reply(state, state->webview, id, 0, "null");
  }

  static auto json_binding_thunk(const char *id, const char *req, void *arg) -> void
  {
    auto *ctx = static_cast<JsonBindingContext_T *>(arg);
    if (ctx == nullptr || !is_open(ctx->window))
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
      const SharedCallback<auto(StringView)->String> handler = *stored_handler;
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

  static auto configure_movable_drag_strip(Window window, webview_t target, const WindowDragStripOptions &opts,
                                           bool *installed_flag, Box<_internal::DragBindCtx> &ctx_storage)
      -> Result<void>
  {
    if (!is_open(window) || target == nullptr)
    {
      return fail(Status::NotFound, "the window does not exist anymore");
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
                                                                     if (ctx == nullptr || !is_open(ctx->window))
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
        return fail(Status::Failed, "Failed to install the drag binding ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_drag_binding_context(*window_ptr(window), ctx_storage);
      return fail(std::move(binding_error));
    }

    const String script = _internal::drag_script(opts);

    /* webview_init only registers scripts via AddScriptToExecuteOnDocumentCreated (WebView2) /
     * WebKitUserScript (GTK) for *future* navigations. The titlebar/content page is already loaded by the time we
     * get here, so without also evaluating the script on the current page the mousedown listener is never
     * installed — leaving `window.startWindowDrag()` reachable but never called. The script is idempotent
     * (guarded by `__lavistaDragMouseDownInstalled`), so it is safe to run via both channels. */
    auto init_result = _internal::webview_error_to_result(webview_init(target, script.c_str()), "webview_init(drag-strip)");
    if (init_result.is_err())
    {
      auto init_error = std::move(init_result.unwrap_err());
      auto cleanup = unbind_start_drag_checked(target);
      if (cleanup.is_err())
      {
        return fail(Status::Failed, "Failed to initialize the drag binding ({}), then failed to unbind it ({})", init_error,
                    cleanup.unwrap_err());
      }
      retire_drag_binding_context(*window_ptr(window), ctx_storage);
      return fail(std::move(init_error));
    }

    auto eval_result = _internal::webview_error_to_result(webview_eval(target, script.c_str()), "webview_eval(drag-strip)");
    if (eval_result.is_err())
    {
      auto eval_error = std::move(eval_result.unwrap_err());
      auto cleanup = unbind_start_drag_checked(target);
      if (cleanup.is_err())
      {
        return fail(Status::Failed, "Failed to evaluate the drag binding ({}), then failed to unbind it ({})", eval_error,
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
    // The page that is open now, and every page after it: those run the script of the first strip again.
    const String js = _internal::drag_region_script(opts);
    AU_TRY_DISCARD(_internal::webview_error_to_result(webview_init(window_ptr(window)->webview, js.c_str()),
                                                      "webview_init(drag-strip)"));
    return _internal::webview_error_to_result(webview_eval(window_ptr(window)->webview, js.c_str()),
                                              "webview_eval(drag-strip)");
  }

  /**
   * Runs after each title-bar HTML load. Always uses webview_init for valid regions so drag handlers survive
   * navigations.
   */
  static auto apply_titlebar_drag_strip_after_load(Window window, const WindowDragStripOptions &opts) -> Result<void>
  {
    if (!is_open(window) || window_ptr(window)->titlebar_webview == nullptr)
    {
      return fail(Status::InvalidState, "Title bar is not active");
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
    if (!is_open(window) || window_ptr(window)->webview == nullptr)
    {
      return fail(Status::NotFound, "the window does not exist anymore");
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
    if (!is_open(window) || sender == nullptr)
    {
      return fail(Status::NotFound, "the window does not exist anymore");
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
                                                 if (c == nullptr || !is_open(c->window))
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
        return fail(Status::Failed, "Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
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
                                                              if (c == nullptr || !is_open(c->window))
                                                              {
                                                                return;
                                                              }
                                                              {
                                                                BindingCallbackScope callback_scope(
                                                                    *window_ptr(c->window));
                                                                if (window_ptr(c->window)->menu_button_callback_bound)
                                                                {
                                                                  const SharedCallback<auto()->void> callback =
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
        return fail(Status::Failed, "Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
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
                                                 if (c == nullptr || !is_open(c->window))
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
        return fail(Status::Failed, "Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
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
              if (c == nullptr || !is_open(c->window))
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
        return fail(Status::Failed, "Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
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
                                                 if (c == nullptr || !is_open(c->window))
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
        return fail(Status::Failed, "Failed to install window chrome ({}), then failed to unbind it ({})", binding_error,
                    cleanup.unwrap_err());
      }
      retire_chrome_binding_context(*state);
      return fail(std::move(binding_error));
    }

    return {};
  }

  static auto detach_titlebar_bindings_and_drain(Window window) -> Result<void>
  {
    if (!is_open(window) || window_ptr(window)->titlebar_webview == nullptr)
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

  auto Window::set_titlebar(StringView html, i32 height_px) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    auto *const state = window_ptr(*this);
    if (state->binding_callback_active || state->binding_reply_dispatches_pending > 0)
    {
      return fail(Status::InvalidState, "Cannot replace a window titlebar while one of its binding callbacks is active");
    }
    if (state->bindings_unbound_for_teardown)
    {
      return fail(Status::InvalidState, "Cannot replace a window titlebar after binding teardown has started");
    }

    window_ptr(*this)->titlebar_html = html;

    if (html.empty())
    {
      if (window_ptr(*this)->titlebar_webview != nullptr)
      {
        auto drained = detach_titlebar_bindings_and_drain(*this);
        if (drained.is_err())
        {
          return fail(std::move(drained.unwrap_err()));
        }
        auto tb = _internal::platform_destroy_titlebar_webview(*this);
        if (tb.is_err())
        {
          return fail(std::move(tb.unwrap_err()));
        }
      }
      window_ptr(*this)->titlebar_height_px = 0;
      window_ptr(*this)->titlebar_html.clear();
      auto chrome_on_main = install_window_chrome_bindings(*this, window_ptr(*this)->webview);
      if (chrome_on_main.is_err())
      {
        return fail(std::move(chrome_on_main.unwrap_err()));
      }
      if (window_ptr(*this)->drag_strip_backup_valid)
      {
        auto strip_restore = apply_window_drag_strip(*this, window_ptr(*this)->drag_strip_backup);
        window_ptr(*this)->drag_strip_backup_valid = false;
        if (strip_restore.is_err())
        {
          return fail(std::move(strip_restore.unwrap_err()));
        }
      }
      _internal::platform_layout_webviews(*this);
      return {};
    }

    const bool drag_strip_enabled = height_px > 0;
    const i32 layout_px = drag_strip_enabled ? height_px : 40;
    window_ptr(*this)->titlebar_height_px = layout_px;

    const bool created_now = window_ptr(*this)->titlebar_webview == nullptr;
    if (created_now)
    {
      auto mk = _internal::platform_create_titlebar_webview(*this);
      if (mk.is_err())
      {
        return fail(std::move(mk.unwrap_err()));
      }
      auto chrome_move = install_window_chrome_bindings(*this, window_ptr(*this)->titlebar_webview);
      if (chrome_move.is_err())
      {
        auto chrome_error = std::move(chrome_move.unwrap_err());
        auto drained = detach_titlebar_bindings_and_drain(*this);
        if (drained.is_err())
        {
          return fail(Status::Failed, "Failed to install titlebar bindings ({}), then failed to quiesce them ({})", chrome_error,
                      drained.unwrap_err());
        }
        auto destroyed = _internal::platform_destroy_titlebar_webview(*this);
        if (destroyed.is_err())
        {
          return fail(Status::Failed, "Failed to install titlebar bindings ({}), then failed to destroy the titlebar ({})",
                      chrome_error, destroyed.unwrap_err());
        }
        (void) install_window_chrome_bindings(*this, window_ptr(*this)->webview);
        return fail(std::move(chrome_error));
      }
    }

    const String doc = _internal::titlebar_page(html);
    // Pass out_temp_path explicitly: Clang's C++20 modules do not honor a
    // default argument declared in an imported module interface at the call
    // site, so omitting it emits a 3-arg call that fails to link against the
    // 4-arg definition. (Pre-existing latent break, surfaced by a clean build.)
    auto nav =
        _internal::load_inline_html_into_webview(*this, window_ptr(*this)->titlebar_webview, doc, nullptr);
    if (nav.is_err())
    {
      if (created_now)
      {
        auto nav_error = std::move(nav.unwrap_err());
        auto drained = detach_titlebar_bindings_and_drain(*this);
        if (drained.is_err())
        {
          return fail(Status::Failed, "Failed to load titlebar HTML ({}), then failed to quiesce its bindings ({})", nav_error,
                      drained.unwrap_err());
        }
        auto destroyed = _internal::platform_destroy_titlebar_webview(*this);
        if (destroyed.is_err())
        {
          return fail(Status::Failed, "Failed to load titlebar HTML ({}), then failed to destroy the titlebar ({})", nav_error,
                      destroyed.unwrap_err());
        }
        (void) install_window_chrome_bindings(*this, window_ptr(*this)->webview);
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

    auto tdrag = apply_titlebar_drag_strip_after_load(*this, tb);
    if (tdrag.is_err())
    {
      return fail(std::move(tdrag.unwrap_err()));
    }

    _internal::platform_layout_webviews(*this);

    /* First time we attach a host title bar: park SPA drag-strip settings and disable strip on the content webview so
       only the title bar moves the *this (updates that only change HTML skip this). */
    if (created_now)
    {
      window_ptr(*this)->drag_strip_backup = window_ptr(*this)->drag_strip;
      window_ptr(*this)->drag_strip_backup_valid = true;
      WindowDragStripOptions off{};
      off.start_x_percentage = 0.f;
      off.end_x_percentage = 0.f;
      off.start_y_percentage = 0.f;
      off.end_y_percentage = 0.f;
      auto strip_off = apply_window_drag_strip(*this, off);
      if (strip_off.is_err())
      {
        return fail(std::move(strip_off.unwrap_err()));
      }
    }

    return {};
  }

  auto Window::set_titlebar_theme(StringView background, StringView foreground, StringView border) const
      -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    // Record these colours for popup title bars created later AND recolour
    // every already-open popup's bar live. Theme colours are app-wide, so sync unconditionally.
    _internal::platform_sync_popup_titlebar_theme(background, foreground, border);

    // Tint the native window frame/border to match the theme's title-bar background, so the OS
    // border follows the page instead of staying its default (white) colour.
    if (const Option<u32> rgb = _internal::parse_css_color(background); rgb.has_value())
    {
      _internal::platform_apply_window_frame_theme(*this, _internal::is_dark_color(*rgb), *rgb);
    }

    // No host title bar attached (e.g. it was cleared via set_window_titlebar): nothing to recolour.
    if (window_ptr(*this)->titlebar_webview == nullptr)
    {
      return {};
    }

    const String js = _internal::titlebar_theme_script(background, foreground, border);
    return _internal::webview_error_to_result(webview_eval(window_ptr(*this)->titlebar_webview, js.c_str()),
                                              "webview_eval(titlebar theme)");
  }

  static auto install_console_forwarding(Window window, webview_t target) -> Result<void>
  {
    if (!is_open(window) || target == nullptr)
    {
      return fail(Status::InvalidState, "Console forwarding target webview is null");
    }

    const auto sink = +[](const char *id, const char *req, void *arg) {
      const auto window = window_from_argument(arg);
      if (!is_open(window))
      {
        return;
      }
      auto *const state = window_ptr(window);
      const webview_t sender = state->webview;
      {
        const BindingCallbackScope callback_scope(*state);
        const _internal::ConsoleLine line = _internal::parse_console_line(req != nullptr ? req : "");
        auto &logger = au::auxid::get_thread_logger();
        switch (line.level)
        {
        case _internal::ConsoleLevel::Error:
          logger.error("[webview] {}", line.text);
          break;
        case _internal::ConsoleLevel::Warning:
          logger.warn("[webview] {}", line.text);
          break;
        case _internal::ConsoleLevel::Info:
          logger.info("[webview] {}", line.text);
          break;
        }
      }
      return_window_binding_reply(state, sender, id, 0, "null");
    };
    AU_TRY_DISCARD(_internal::webview_error_to_result(webview_bind(target, "__lavista_console_sink", sink, window_to_argument(window)),
                                                      "webview_bind(__lavista_console_sink)"));

    const String script = _internal::console_forward_script();
    AU_TRY_DISCARD(
        _internal::webview_error_to_result(webview_init(target, script.c_str()), "webview_init(console-forward)"));
    (void) webview_eval(target, script.c_str());
    return {};
  }

  auto load_embedded_bundle() -> Result<BundlePackView> { return _internal::platform_load_embedded_bundle(); }

  static auto failed_window_cleanup_quarantine() -> Vec<Window> &
  {
    // Deliberately process-lifetime storage: a failed destroy means an engine
    // may still own raw Window_T/context pointers. Retaining that allocation is
    // the only safe fallback when create_window cannot return the handle.
    static auto *const quarantined = make_box<Vec<Window>>().release();
    return *quarantined;
  }

  static auto destroy_or_quarantine_failed_window(Window window) -> void
  {
    if (!is_open(window))
    {
      return;
    }
    auto destroyed = window.destroy();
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
      if (is_open(window_))
      {
        destroy_or_quarantine_failed_window(window_);
      }
    }

    WindowCreationCleanupScope(const WindowCreationCleanupScope &) = delete;
    auto operator=(const WindowCreationCleanupScope &) -> WindowCreationCleanupScope & = delete;

    auto release() -> void { window_ = {}; }

  private:
    Window window_;
  };

  auto Window::create(const WindowOptions &options) -> Result<Window>
  {
    const i32 width = options.width;
    const i32 height = options.height;
    const i32 x = options.x;
    const i32 y = options.y;
    const String &title = options.title;
    const String &spa_bundle_path = options.spa_bundle_path;

    if (width <= 0 || height <= 0)
    {
      return fail(Status::InvalidArgument, "Window size must be positive");
    }

    if (options.icon_path.empty())
    {
      return fail(Status::InvalidArgument, "WindowOptions.icon_path is required (PNG, JPEG, or other format supported by stb_image)");
    }

    i32 window_x = x;
    i32 window_y = y;
    {
      auto disp_res = list_displays();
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
          Window partial = state.release()->handle;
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
      Window partial = state.release()->handle;
      destroy_or_quarantine_failed_window(partial);
      return fail(std::move(title_error));
    }

    {
      auto post_result = _internal::platform_apply_post_webview_setup(*state, width, height);
      if (post_result.is_err())
      {
        Window w = state.release()->handle;
        destroy_or_quarantine_failed_window(w);
        return fail(std::move(post_result.unwrap_err()));
      }
    }

    Window window = state.release()->handle;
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
      auto parsed = _internal::BundlePack::parse(options.spa_bundle_pack.bytes);
      if (parsed.is_err())
      {
        return fail(std::move(parsed.unwrap_err()));
      }
      g_owned_bundle_pack = au::make_box<_internal::BundlePack>(std::move(parsed).unwrap());
      if (g_owned_bundle_pack->lookup(StringView("index.html", 10)) == nullptr)
      {
        return fail(Status::NotFound, "embedded SPA bundle has no index.html entry");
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
        return fail(Status::NotFound, "SPA entry file does not exist: {}", index_html.string());
      }

      AU_TRY_VAR(abs, filesystem::absolute(bundle_dir));
      bundle_dir_abs = std::move(abs);
    }

    if (auto console_result = install_console_forwarding(window, window_ptr(window)->webview);
        console_result.is_err())
    {
      au::auxid::get_thread_logger().warn("LaVista: console forwarding unavailable: {}", console_result.unwrap_err());
    }

    // Route window.open / target=_blank through the OS browser or a lavista-open-uri event instead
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
      // The handshake delivers WindowOptions.bootstrap_json to the page,
      // string-escaped so the page receives it as a string and can validate it.
      // An empty bootstrap yields an empty string.
      const String bootstrap_payload = options.bootstrap_json;
      auto handshake_bind = window.bind_function("LaVista_Handshake", [bootstrap_payload](StringView) -> String {
            if (bootstrap_payload.empty())
            {
              return String("\"\"");
            }
            return json_escape_for_string_literal(
                bootstrap_payload);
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
      auto write_clipboard_bind = window.bind_function("LaVista_WriteClipboard", [window](StringView req) -> String {
            const String text = _internal::first_string_argument(req);
            auto r = _internal::platform_write_clipboard_text(window, text);
            return String(r.is_ok() ? "true" : "false");
          });
      if (write_clipboard_bind.is_err())
      {
        return fail(std::move(write_clipboard_bind.unwrap_err()));
      }

      auto read_clipboard_bind =
          window.bind_function("LaVista_ReadClipboard", [window](StringView) -> String {
            String text;
            if (_internal::platform_read_clipboard_text(window, text).is_err())
            {
              return String("null"); // distinguish a bridge failure from a valid empty clipboard
            }
            return json_escape_for_string_literal(text);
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
    // route; linux copies into a per-drag temp dir named by the payload's
    // leading nonce (`nonce\n<path>...`) and RETURNS the staged temp paths so the SPA's
    // text/uri-list points at a disposable copy, not the user's file. The binding resolves to
    // the op's string payload on success (linux: newline-joined staged paths;
    // win64/mac: the input echoed) and to an empty string on failure.
    {
      auto stage_file_drag_bind = window.bind_function("LaVista_StageFileDrag", [window](StringView req) -> String {
            const String paths = _internal::first_string_argument(req);
            auto r = _internal::platform_stage_file_drag(window, paths);
            const String out = r.is_ok() ? std::move(r).unwrap() : String();
            return json_escape_for_string_literal(out);
          });
      if (stage_file_drag_bind.is_err())
      {
        return fail(std::move(stage_file_drag_bind.unwrap_err()));
      }

      // Drag-out temp base directory. The SPA queries this ONCE at startup
      // and caches it, so during a later dragstart it can synchronously name the same file://
      // URIs that `LaVista_StageFileDrag` will populate under `<base>/lavista-dragout-<nonce>/...`
      // (there is no synchronous JS->host bridge on WebKitGTK to return them at drag time).
      // Resolves to the base path on linux (and reaps stale temp dirs from prior sessions while
      // there) and to an empty string on win64/mac, which have no SPA-visible temp lane.
      auto drag_stage_dir_bind = window.bind_function("LaVista_DragStageBaseDir", [](StringView) -> String {
            auto r = _internal::platform_drag_stage_dir();
            const String out = r.is_ok() ? std::move(r).unwrap() : String();
            return json_escape_for_string_literal(out);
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
      auto begin_file_drag_bind = window.bind_function("LaVista_BeginFileDrag", [window](StringView req) -> String {
            const String paths = _internal::first_string_argument(req);
            auto r = _internal::platform_begin_file_drag(window, paths);
            return String(r.is_ok() ? "true" : "false");
          });
      if (begin_file_drag_bind.is_err())
      {
        return fail(std::move(begin_file_drag_bind.unwrap_err()));
      }
    }

#if LAVISTA_TEST_AFFORDANCES
    // Test-only: expose the shared navigation policy so tests can check verdicts directly.
    // The full navigation stack (WebView2 NavigationStarting / WKNavigationDelegate /
    // WebKitGTK decide-policy) cannot be driven synthetically, so this asks
    // nav_policy::decide itself, through the SAME Context (this platform's SPA origin) the
    // real hooks build.
    //
    // Input: `LaVista_EvaluateNavPolicy(encodeURIComponent("<kind>\n<url>"))` where kind is
    // "top" (top-level navigation) or "new" (window.open / new-window). Output: the verdict
    // token (allow-in-place | open-native-popup | open-os-browser | dispatch-open-uri | deny).
    {
      auto nav_policy_bind = window.bind_function("LaVista_EvaluateNavPolicy", [](StringView req) -> String {
        const String arg = _internal::first_string_argument(req);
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

    // Test-only: expose the portable colour-scheme query. It reads the same OS source the
    // ColorSchemeChanged raise site watches, so a test that flips the OS scheme can check
    // the query agrees with the event it just observed. Output: JSON `{"dark":bool,"highContrast":bool}`.
    {
      auto color_scheme_bind = window.bind_function("LaVista_QueryColorScheme", [](StringView) -> String {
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
      auto html_res = _internal::build_default_titlebar_html(
          _internal::TitlebarLook{.title = title, .theme = options.titlebar_theme}, options.icon_path);
      if (html_res.is_err())
      {
        return fail(std::move(html_res.unwrap_err()));
      }
      String default_titlebar = std::move(html_res).unwrap();
      auto tb_res = window.set_titlebar(default_titlebar, 40);
      if (tb_res.is_err())
      {
        return fail(std::move(tb_res.unwrap_err()));
      }
      // Record what a popup window needs to build an identical host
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

  auto Window::show() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_show_window(*this);
  }

  auto Window::hide() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_hide_window(*this);
  }

  auto Window::request_close() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    _internal::platform_close_window(*this);
    return {};
  }

  auto Window::destroy() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    auto *const state = window_ptr(*this);
    if (state->binding_callback_active)
    {
      return fail(Status::InvalidState, "Cannot destroy a window from inside one of its binding callbacks");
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
      if (!_internal::platform_pump_events(*this))
      {
        break;
      }
      ++pumps;
    }
    if (state->binding_quiescence_stage != 3 || state->binding_reply_dispatches_pending > 0)
    {
      return fail(Status::InvalidState, "Cannot destroy a window before its binding dispatches are quiescent");
    }

    for (const auto &binding : window_ptr(*this)->binding_contexts)
    {
      webview_unbind(window_ptr(*this)->webview, binding.first.c_str());
    }
    window_ptr(*this)->binding_contexts.clear();
    window_ptr(*this)->callbacks.clear();

    for (const auto &binding : window_ptr(*this)->json_binding_contexts)
    {
      webview_unbind(window_ptr(*this)->webview, binding.first.c_str());
    }
    window_ptr(*this)->json_binding_contexts.clear();
    window_ptr(*this)->json_binding_handlers.clear();

    if (window_ptr(*this)->chrome_bind_ctx && window_ptr(*this)->chrome_bind_ctx->sender != nullptr)
    {
      unbind_chrome(window_ptr(*this)->chrome_bind_ctx->sender);
    }
    window_ptr(*this)->chrome_bind_ctx.reset();

    unbind_start_drag(window_ptr(*this)->webview);
    if (window_ptr(*this)->titlebar_webview != nullptr)
    {
      unbind_start_drag(window_ptr(*this)->titlebar_webview);
    }

    if (window_ptr(*this)->titlebar_webview != nullptr)
    {
      auto tb_destroy = _internal::platform_destroy_titlebar_webview(*this);
      if (tb_destroy.is_err())
      {
        // The platform retained the failed titlebar handle. Retain the content
        // engine and Window_T as well so a caller can retry without any queued
        // dispatch observing freed state.
        return fail(std::move(tb_destroy.unwrap_err()));
      }
    }

    _internal::platform_prepare_content_webview_destroy(*this);
    auto destroy_result =
        _internal::webview_error_to_result(webview_destroy(window_ptr(*this)->webview), "webview_destroy");
    if (destroy_result.is_err())
    {
      // All binding producers are quiescent, but the engine itself did not
      // report successful destruction. Keep its handle/state rather than
      // guessing whether a partial teardown made deletion safe.
      _internal::platform_restore_content_webview_after_failed_destroy(*this);
      return fail(std::move(destroy_result.unwrap_err()));
    }
    window_ptr(*this)->webview = nullptr;
    window_ptr(*this)->running = false;

    _internal::platform_destroy_native(*this);

    for (const auto &temp_file : window_ptr(*this)->temp_files)
    {
      std::error_code ec;
      filesystem::fs::remove(temp_file, ec);
    }

    // create_window allocates Window_T through Auxid's HeapAllocator-backed
    // Box. Re-adopt the released pointer with the matching deleter; plain
    // `delete` is an allocator mismatch (and is diagnosed by ASan).
    Box<Window_T> owned_state(window_ptr(*this));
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

  auto Window::update() const -> bool
  {
    if (!is_open(*this) || !window_ptr(*this)->running || window_ptr(*this)->webview == nullptr)
    {
      return false;
    }

    navigate_pending_spa(*this);

    if (!_internal::platform_pump_events(*this))
    {
      return false;
    }

    _internal::platform_sync_window_frame_from_native(*this);

    // Vetoable-close watchdog: if a close request was deferred for the SPA shutdown
    // handshake but never confirmed in time, force the close so a hung or unresponsive
    // renderer can't keep the window alive forever. The SPA extends the deadline with
    // extend_window_close keep-alives while the handshake is legitimately in flight
    // (S5) -- a save prompt can sit on the user for minutes -- so the timeout measures
    // SILENCE, not total handshake duration: it fires only when the renderer's event
    // loop has stopped answering. A confirm/cancel from the SPA ends it sooner.
    {
      constexpr auto CLOSE_HANDSHAKE_TIMEOUT = std::chrono::seconds(10);
      auto *const st = window_ptr(*this);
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
          _internal::platform_detach_renderer_for_forced_teardown(*this);
          st->close_confirmed = true;
          st->close_teardown_requested = true;
        }
      }
    }

    auto *const state = window_ptr(*this);
    if (state->close_teardown_requested && state->binding_quiescence_stage == 0)
    {
      // A close transition never frees engine-owned callbacks directly. Unbind
      // their producers and let the two-phase UI-queue barrier make update_window
      // return false only after every pre-existing invocation and reply is done.
      (void) begin_binding_quiescence(*state);
    }

    return window_ptr(*this)->running;
  }

  auto Window::wait_for_events(u32 timeout_ms) const -> void
  {
    if (!is_open(*this) || !window_ptr(*this)->running || window_ptr(*this)->webview == nullptr)
    {
      return;
    }
    navigate_pending_spa(*this);
    _internal::platform_wait_events(*this, timeout_ms);
  }

  auto Window::size() const -> Result<WindowSize>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    _internal::platform_sync_window_frame_from_native(*this);
    return WindowSize{.width = window_ptr(*this)->width, .height = window_ptr(*this)->height};
  }

  auto Window::position() const -> Result<WindowPosition>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    _internal::platform_sync_window_frame_from_native(*this);
    return WindowPosition{.x = window_ptr(*this)->x, .y = window_ptr(*this)->y};
  }

  auto Window::placement() const -> Result<WindowPlacement>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_get_window_placement(*this);
  }

  auto Window::title() const -> Result<String>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return window_ptr(*this)->title;
  }

  auto Window::eval_script(StringView javascript) const -> Result<void>
  {
#if LAVISTA_TEST_AFFORDANCES
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (window_ptr(*this)->webview == nullptr)
    {
      return fail(Status::InvalidState, "Window has no content webview");
    }
    return _internal::webview_error_to_result(webview_eval(window_ptr(*this)->webview, String(javascript).c_str()),
                                              "webview_eval");
#else
    // LAVISTA_TEST_AFFORDANCES=0: the declaration stays so every consumer and
    // example keeps compiling and linking, but no script-injection path is
    // compiled into this library.
    (void) javascript;
    return fail(Status::Unsupported, "test affordances are not compiled into this build");
#endif
  }

  auto Window::focus_content() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (window_ptr(*this)->webview == nullptr)
    {
      return fail(Status::InvalidState, "Window has no content webview");
    }
    return _internal::platform_focus_window_content(*this);
  }

  auto Window::native_handle() const -> Result<u64>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    // Windows returns the HWND; X11 returns the XID -- both are stable integer
    // ids a caller outside LaVista can compare against the platform's notion of
    // the focused window, which is exactly what the test adapter's foreground
    // guard needs before it injects global input. Wayland and the headless
    // fallback have no such id and say so rather than inventing one.
    const u64 id = _internal::platform_native_window_id(*this);
    if (id == 0)
    {
      return fail(Status::Unsupported, "this window has no stable native window id on this platform/backend");
    }
    return id;
  }

  auto Window::has_input_focus() const -> bool
  {
    if (!is_open(*this))
    {
      return false;
    }
    return _internal::platform_window_has_input_focus(*this);
  }

  auto Window::set_title(StringView title) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    auto set_title_result = _internal::webview_error_to_result(
        webview_set_title(window_ptr(*this)->webview, String(title).c_str()), "webview_set_title");
    if (set_title_result.is_err())
    {
      return fail(std::move(set_title_result.unwrap_err()));
    }
    window_ptr(*this)->title = title;

    // The visible title bar is a separate webview whose text was baked into its HTML at
    // creation; webview_set_title above only reaches the Win32 caption (taskbar/alt-tab).
    // Push the new text into the title span too. Embedded as a JSON string literal and
    // assigned via textContent, so the value cannot inject markup or break the script.
    if (window_ptr(*this)->titlebar_webview != nullptr)
    {
      const String js = _internal::titlebar_title_script(title);
      auto eval_result = _internal::webview_error_to_result(
          webview_eval(window_ptr(*this)->titlebar_webview, js.c_str()), "webview_eval(titlebar title)");
      if (eval_result.is_err())
      {
        return fail(std::move(eval_result.unwrap_err()));
      }
    }
    return {};
  }

  auto Window::set_size(i32 width, i32 height) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (width <= 0 || height <= 0)
    {
      return fail(Status::InvalidArgument, "Window size must be positive");
    }

    auto r = _internal::platform_set_window_size(*this, width, height);
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(*this)->width = width;
    window_ptr(*this)->height = height;
    return {};
  }

  auto Window::set_position(i32 x, i32 y) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    auto r = _internal::platform_set_window_position(*this, x, y);
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(*this)->x = x;
    window_ptr(*this)->y = y;
    return {};
  }

  auto Window::set_drag_strip(const WindowDragStripOptions &drag_strip_options) const -> Result<void>
  {
    return apply_window_drag_strip(*this, drag_strip_options);
  }

  // ---- S5 3C window-state ops (thin wrappers over the platform layer) ---------------------

  auto Window::minimize() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    _internal::platform_minimize_window(*this);
    return {};
  }

  auto Window::maximize() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    _internal::platform_maximize_window(*this);
    return {};
  }

  auto Window::unmaximize() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    _internal::platform_unmaximize_window(*this);
    return {};
  }

  auto Window::is_maximized() const -> Result<bool>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_window_is_maximized(*this);
  }

  auto Window::set_fullscreen(bool fullscreen) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_set_fullscreen(*this, fullscreen);
  }

  auto Window::is_fullscreen() const -> Result<bool>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_window_is_fullscreen(*this);
  }

  auto Window::move_to_top() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    _internal::platform_move_window_top(*this);
    return {};
  }

  auto Window::focus() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    return _internal::platform_focus_window_content(*this);
  }

  auto clear_window_event_listener() -> void { _internal::set_window_event_listener_internal({}); }

  auto set_window_event_listener(Function<auto(Window, WindowStateEventKind)->void> listener) -> void
  {
    _internal::set_window_event_listener_internal(
        Function<auto(Window, u8)->void>([cb = std::move(listener)](Window window, u8 kind) mutable -> void
                                         { cb(window, static_cast<WindowStateEventKind>(kind)); }));
  }

  auto clear_renderer_death_listener() -> void { _internal::set_renderer_death_listener_internal({}); }

  auto set_renderer_death_listener(Function<auto(Window, RendererDeathReason)->void> listener) -> void
  {
    _internal::set_renderer_death_listener_internal(
        Function<auto(Window, u8)->void>([cb = std::move(listener)](Window window, u8 reason) mutable -> void
                                         { cb(window, static_cast<RendererDeathReason>(reason)); }));
  }

  auto Window::bind_event(StringView event, Function<auto(StringView)->void> callback) const
      -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (event.empty())
    {
      return fail(Status::InvalidArgument, "Event name cannot be empty");
    }
    if (window_ptr(*this)->bindings_unbound_for_teardown)
    {
      return fail(Status::InvalidState, "Cannot bind a window event after binding teardown has started");
    }

    const String event_key(event);
    if (window_ptr(*this)->json_binding_handlers.find(event_key) != nullptr)
    {
      return fail(Status::AlreadyExists, "Name is already bound as a window function; unbind it first");
    }

    window_ptr(*this)->callbacks.insert_or_assign(event_key, SharedCallback<auto(StringView)->void>::of(std::move(callback)));

    auto binding_ctx = make_box<BindingContext_T>();
    binding_ctx->window = *this;
    binding_ctx->event = event_key;

    auto bind_result = _internal::webview_error_to_result(
        webview_bind(window_ptr(*this)->webview, event_key.c_str(), binding_thunk, binding_ctx.get()), "webview_bind");
    if (bind_result.is_err())
    {
      return fail(std::move(bind_result.unwrap_err()));
    }

    window_ptr(*this)->binding_contexts.insert_or_assign(event_key, std::move(binding_ctx));
    return {};
  }

  auto Window::unbind_event(StringView event) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (event.empty())
    {
      return fail(Status::InvalidArgument, "Event name cannot be empty");
    }

    const String event_key(event);
    auto unbind_result = _internal::webview_error_to_result(webview_unbind(window_ptr(*this)->webview, event_key.c_str()),
                                                            "webview_unbind");
    if (unbind_result.is_err())
    {
      return fail(std::move(unbind_result.unwrap_err()));
    }
    window_ptr(*this)->callbacks.erase(event_key);
    if (auto *const context = window_ptr(*this)->binding_contexts.find(event_key); context != nullptr)
    {
      window_ptr(*this)->retired_binding_contexts.push_back(std::move(*context));
    }
    window_ptr(*this)->binding_contexts.erase(event_key);
    return {};
  }

  auto Window::bind_function(StringView name, Function<auto(StringView)->String> handler) const
      -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (name.empty())
    {
      return fail(Status::InvalidArgument, "Function name cannot be empty");
    }
    if (window_ptr(*this)->bindings_unbound_for_teardown)
    {
      return fail(Status::InvalidState, "Cannot bind a window function after binding teardown has started");
    }

    const String name_key(name);
    if (window_ptr(*this)->callbacks.find(name_key) != nullptr)
    {
      return fail(Status::AlreadyExists, "Name is already bound as a window event; unbind it first");
    }

    window_ptr(*this)->json_binding_handlers.insert_or_assign(name_key, SharedCallback<auto(StringView)->String>::of(std::move(handler)));

    if (window_ptr(*this)->json_binding_contexts.find(name_key) != nullptr)
    {
      return {};
    }

    auto binding_ctx = make_box<JsonBindingContext_T>();
    binding_ctx->window = *this;
    binding_ctx->name = name_key;

    auto bind_result = _internal::webview_error_to_result(
        webview_bind(window_ptr(*this)->webview, name_key.c_str(), json_binding_thunk, binding_ctx.get()),
        "webview_bind(window function)");
    if (bind_result.is_err())
    {
      window_ptr(*this)->json_binding_handlers.erase(name_key);
      return fail(std::move(bind_result.unwrap_err()));
    }

    window_ptr(*this)->json_binding_contexts.insert_or_assign(name_key, std::move(binding_ctx));
    return {};
  }

  auto Window::unbind_function(StringView name) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (name.empty())
    {
      return fail(Status::InvalidArgument, "Function name cannot be empty");
    }

    const String name_key(name);
    if (window_ptr(*this)->json_binding_contexts.find(name_key) == nullptr)
    {
      return fail(Status::NotFound, "Function is not bound");
    }

    auto unbind_result =
        _internal::webview_error_to_result(webview_unbind(window_ptr(*this)->webview, name_key.c_str()), "webview_unbind");
    if (unbind_result.is_err())
    {
      return fail(std::move(unbind_result.unwrap_err()));
    }
    window_ptr(*this)->json_binding_handlers.erase(name_key);
    if (auto *const context = window_ptr(*this)->json_binding_contexts.find(name_key); context != nullptr)
    {
      window_ptr(*this)->retired_json_binding_contexts.push_back(std::move(*context));
    }
    window_ptr(*this)->json_binding_contexts.erase(name_key);
    return {};
  }

  auto Window::bind_menu_button(Function<auto()->void> callback) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    window_ptr(*this)->menu_button_callback = SharedCallback<auto()->void>::of(std::move(callback));
    window_ptr(*this)->menu_button_callback_bound = true;
    return {};
  }

  auto Window::unbind_menu_button() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    window_ptr(*this)->menu_button_callback_bound = false;
    return {};
  }

  auto Window::bind_before_close(Function<auto()->void> callback) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    window_ptr(*this)->before_close_callback = SharedCallback<auto()->void>::of(std::move(callback));
    window_ptr(*this)->before_close_callback_bound = true;
    return {};
  }

  auto Window::unbind_before_close() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    window_ptr(*this)->before_close_callback_bound = false;
    return {};
  }

  auto Window::confirm_close() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    auto *const state = window_ptr(*this);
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

  auto Window::cancel_close() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    // Clear the deferred-close state so the watchdog stops and a future close request
    // re-runs the before-close callback. The window keeps running.
    auto *const state = window_ptr(*this);
    if (state->binding_quiescence_stage != 0)
    {
      return fail(Status::InvalidState, "Cannot cancel a window close after binding teardown has started");
    }
    state->close_requested = false;
    state->close_confirmed = false;
    state->close_teardown_requested = false;
    return {};
  }

  auto Window::extend_close() const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    // S5 keep-alive for a deferred close: proof the renderer's event loop is still
    // turning while the shutdown handshake waits (async joins, or a save prompt
    // waiting on the user). Only meaningful between the close request and its
    // confirm/cancel; otherwise a no-op so callers can extend unconditionally.
    auto *const state = window_ptr(*this);
    if (state->close_requested && !state->close_confirmed)
    {
      state->close_extended_at = std::chrono::steady_clock::now();
    }
    return {};
  }

  auto Window::dispatch_event(StringView event_name, StringView detail_json) const -> Result<void>
  {
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    if (event_name.empty())
    {
      return fail(Status::InvalidArgument, "Event name cannot be empty");
    }

    const String js = _internal::dispatch_event_script(event_name, detail_json);
    return _internal::webview_error_to_result(webview_eval(window_ptr(*this)->webview, js.c_str()),
                                              "webview_eval(dispatch event)");
  }

  auto Window::dispatch_event_text(StringView event_name, StringView detail_text) const -> Result<void>
  {
    const String detail_json = json_escape_for_string_literal(detail_text);
    return dispatch_event(event_name, detail_json);
  }

  auto set_file_drop_resolver(
      Function<auto(StringView window_id, u32 x, u32 y, Span<const String> paths)->String> resolver) -> void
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

  auto clear_file_drop_resolver() -> void
  {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    _internal::set_external_drop_resolver({});
#endif
  }

  auto Window::inject_file_drop(u32 x, u32 y, Span<const String> paths) const -> Result<String>
  {
#if !LAVISTA_TEST_AFFORDANCES
    // LAVISTA_TEST_AFFORDANCES=0: declaration retained, synthesis excluded. Real
    // OS drops are unaffected -- they enter resolve_and_dispatch_external_drop
    // from the platform WebMessage capture, not from here.
    (void) x;
    (void) y;
    (void) paths;
    return fail(Status::Unsupported, "test affordances are not compiled into this build");
#else
    if (!is_open(*this))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
    // Enter the SAME resolve + dispatch tail the real drop capture uses (registered resolver ->
    // resolve_external_drop -> real renderer dispatch); only the OS->path hop is skipped
    // (WebView2's DOM->get_Path round-trip on win64, the GtkDropTarget's GdkFileList on Linux,
    // the dragging pasteboard's file URLs on macOS).
    return _internal::resolve_and_dispatch_external_drop(window_ptr(*this)->webview, x, y, paths);
#else
    (void) x;
    (void) y;
    (void) paths;
    return fail(Status::Unsupported, "external file drop is not implemented on this platform");
#endif // _WIN32 || __APPLE__ || __linux__
#endif // LAVISTA_TEST_AFFORDANCES
  }

  auto Window::post_binary_data(Span<const u8> buffer) const -> Result<void>
  {
    AU_TRY_VAR(tag, _internal::platform_post_binary_data(*this, buffer));
    if (!tag.empty())
    {
      return dispatch_event_text("lavista-bin-ready", tag);
    }
    return {};
  }

} // namespace lavista
