// LaVista: A Modern Platform for C++ Desktop Apps.
//
// Copyright (C) 2026 I-A-S (ias@iasoft.dev)
// Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
//
// This source code is licensed under the Apache License, Version 2.0.
// A copy of this license is included in the LICENSE file at the root of this project,
// and is also available at <https://www.apache.org/licenses/LICENSE-2.0>.

#include <lavista/lavista.h>

#include <auxid/macros.hpp>

#include <utility>

import auxid;
import auxid.capi;
import lavista;

AU_PROFILE(trusted,
           "the border to C: it checks every pointer for null, and believes what lavista.h asks of the caller, "
           "such as that a list is as long as its count says");

namespace capi = au::capi;
using au::Status;

struct LavistaError
{
  Status status;
  au::String message;
};

struct LavistaString
{
  au::String value;
};

struct LavistaStringList
{
  au::Vec<au::String> value;
};

struct LavistaReply
{
  au::Option<au::String> json;
};

namespace
{
  static_assert(static_cast<au::i32>(Status::Ok) == LAVISTA_STATUS_OK);
  static_assert(static_cast<au::i32>(Status::InvalidArgument) == LAVISTA_STATUS_INVALID_ARGUMENT);
  static_assert(static_cast<au::i32>(Status::OutOfMemory) == LAVISTA_STATUS_OUT_OF_MEMORY);
  static_assert(static_cast<au::i32>(Status::IoError) == LAVISTA_STATUS_IO_ERROR);
  static_assert(static_cast<au::i32>(Status::Unsupported) == LAVISTA_STATUS_UNSUPPORTED);
  static_assert(static_cast<au::i32>(Status::ParseError) == LAVISTA_STATUS_PARSE_ERROR);
  static_assert(static_cast<au::i32>(Status::LimitExceeded) == LAVISTA_STATUS_LIMIT_EXCEEDED);
  static_assert(static_cast<au::i32>(Status::ValidationFailed) == LAVISTA_STATUS_VALIDATION_FAILED);
  static_assert(static_cast<au::i32>(Status::Cancelled) == LAVISTA_STATUS_CANCELLED);
  static_assert(static_cast<au::i32>(Status::Internal) == LAVISTA_STATUS_INTERNAL);
  static_assert(static_cast<au::i32>(Status::NotFound) == LAVISTA_STATUS_NOT_FOUND);
  static_assert(static_cast<au::i32>(Status::Timeout) == LAVISTA_STATUS_TIMEOUT);
  static_assert(static_cast<au::i32>(Status::Closed) == LAVISTA_STATUS_CLOSED);
  static_assert(static_cast<au::i32>(Status::PermissionDenied) == LAVISTA_STATUS_PERMISSION_DENIED);
  static_assert(static_cast<au::i32>(Status::AlreadyExists) == LAVISTA_STATUS_ALREADY_EXISTS);
  static_assert(static_cast<au::i32>(Status::InvalidState) == LAVISTA_STATUS_INVALID_STATE);
  static_assert(static_cast<au::i32>(Status::Failed) == LAVISTA_STATUS_FAILED);

  auto report(const au::Error &error, LavistaError **out_error) -> LavistaStatus
  {
    const Status status = error.status();
    if (out_error != nullptr)
      *out_error = capi::make_handle<LavistaError>(
          LavistaError{status, error.message.has_value() ? error.message->clone() : error.describe()});
    return static_cast<LavistaStatus>(status);
  }

  // Every function starts with this, so that nobody reads what was there before.
  template<typename T> auto clear(T *out) -> void
  {
    if (out != nullptr)
      *out = T{};
  }

  auto null_argument(au::StringView name, LavistaError **out_error) -> LavistaStatus
  {
    return report(au::Error::with_status(Status::InvalidArgument, au::String::format("{} is NULL", name)), out_error);
  }

  // Gives the value to the caller in a handle, or reports the error.
  template<typename Handle, typename Value>
  auto hand_over(au::Result<Value> &&result, Handle **out, LavistaError **out_error) -> LavistaStatus
  {
    if (result.is_err())
      return report(result.unwrap_err(), out_error);
    *out = capi::make_handle<Handle>(std::move(result).unwrap());
    return LAVISTA_STATUS_OK;
  }

  [[maybe_unused]] auto text_of(const char *text) -> au::StringView
  {
    return text == nullptr ? au::StringView() : au::StringView(text);
  }

  auto finish(const au::Result<void> &result, LavistaError **out_error) -> LavistaStatus
  {
    return result.is_err() ? report(result.unwrap_err(), out_error) : LAVISTA_STATUS_OK;
  }

  // Gives the text to the caller, or nothing if there is none.
  template<typename Handle, typename Value>
  auto hand_over_option(au::Result<au::Option<Value>> &&result, Handle **out, LavistaError **out_error) -> LavistaStatus
  {
    if (result.is_err())
      return report(result.unwrap_err(), out_error);
    auto value = std::move(result).unwrap();
    if (value.has_value())
      *out = capi::make_handle<Handle>(std::move(*value));
    return LAVISTA_STATUS_OK;
  }

  template<typename T> auto list(const T *items, au::usize count) -> au::Span<const T>
  {
    return items == nullptr ? au::Span<const T>() : au::Span<const T>(items, count);
  }

  auto views(const char *const *texts, uint32_t count) -> au::Vec<au::StringView>
  {
    au::Vec<au::StringView> out;
    for (const char *text : list(texts, count))
      out.push_back(text_of(text));
    return out;
  }

  auto strings(const char *const *texts, uint32_t count) -> au::Vec<au::String>
  {
    au::Vec<au::String> out;
    for (const char *text : list(texts, count))
      out.push_back(au::String(text_of(text)));
    return out;
  }

  auto to_string(au::String &&text) -> LavistaString *
  {
    return capi::make_handle<LavistaString>(std::move(text));
  }

  // What a C callback has besides its function. The last owner frees it.
  class UserData
  {
public:
    UserData(void *data, LavistaDestroyUserData destroy) : m_data(data), m_destroy(destroy)
    {
    }

    UserData(const UserData &) = delete;
    auto operator=(const UserData &) -> UserData & = delete;
    auto operator=(UserData &&) -> UserData & = delete;

    UserData(UserData &&other) noexcept
        : m_data(std::exchange(other.m_data, nullptr)), m_destroy(std::exchange(other.m_destroy, nullptr))
    {
    }

    ~UserData()
    {
      if (m_destroy != nullptr)
        m_destroy(m_data);
    }

    [[nodiscard]] auto get() const -> void *
    {
      return m_data;
    }

private:
    void *m_data;
    LavistaDestroyUserData m_destroy;
  };

  auto to_display(const lavista::DisplayInfo &in) -> LavistaDisplayInfo
  {
    return {in.index, in.width, in.height, in.x, in.y};
  }

  static_assert(static_cast<int>(lavista::Capability::FileDragOut) == LAVISTA_CAPABILITY_FILE_DRAG_OUT);
  static_assert(static_cast<int>(lavista::Capability::BinaryPostTransport) == LAVISTA_CAPABILITY_BINARY_POST_TRANSPORT);
  static_assert(static_cast<int>(lavista::Capability::PerWindowFrameTheme) ==
                LAVISTA_CAPABILITY_PER_WINDOW_FRAME_THEME);
  static_assert(static_cast<int>(lavista::Capability::OsColorSchemeEvents) ==
                LAVISTA_CAPABILITY_OS_COLOR_SCHEME_EVENTS);
  static_assert(static_cast<int>(lavista::Capability::OsResumeEvents) == LAVISTA_CAPABILITY_OS_RESUME_EVENTS);
  static_assert(static_cast<int>(lavista::Capability::WindowRaise) == LAVISTA_CAPABILITY_WINDOW_RAISE);
  static_assert(static_cast<int>(lavista::Capability::EmbeddedBundle) == LAVISTA_CAPABILITY_EMBEDDED_BUNDLE);
  static_assert(static_cast<int>(lavista::Capability::InputFocusQuery) == LAVISTA_CAPABILITY_INPUT_FOCUS_QUERY);
  static_assert(static_cast<int>(lavista::WindowStateEventKind::StateChanged) ==
                LAVISTA_WINDOW_STATE_EVENT_KIND_STATE_CHANGED);
  static_assert(static_cast<int>(lavista::WindowStateEventKind::DisplayChanged) ==
                LAVISTA_WINDOW_STATE_EVENT_KIND_DISPLAY_CHANGED);
  static_assert(static_cast<int>(lavista::WindowStateEventKind::Resumed) == LAVISTA_WINDOW_STATE_EVENT_KIND_RESUMED);
  static_assert(static_cast<int>(lavista::WindowStateEventKind::ColorSchemeChanged) ==
                LAVISTA_WINDOW_STATE_EVENT_KIND_COLOR_SCHEME_CHANGED);
  static_assert(static_cast<int>(lavista::RendererDeathReason::Crashed) == LAVISTA_RENDERER_DEATH_REASON_CRASHED);
  static_assert(static_cast<int>(lavista::RendererDeathReason::KilledByOom) ==
                LAVISTA_RENDERER_DEATH_REASON_KILLED_BY_OOM);
  static_assert(static_cast<int>(lavista::RendererDeathReason::Unresponsive) ==
                LAVISTA_RENDERER_DEATH_REASON_UNRESPONSIVE);

  // The library logs, and only threads that Auxid knows have a logger. The threads of a C program are set up here,
  // once.
  auto prepare_thread() -> void
  {
    thread_local bool is_ready = false;
    if (is_ready)
      return;
    is_ready = true;
    if (!au::auxid::is_thread_initialized())
      au::auxid::initialize_worker_thread();
  }
} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Version, status and errors

uint32_t lavista_version(void)
{
  return LAVISTA_HEADER_VERSION;
}

LavistaStatus lavista_check_version(uint32_t header_version)
{
  return capi::is_compatible(header_version, LAVISTA_HEADER_VERSION) ? LAVISTA_STATUS_OK : LAVISTA_STATUS_UNSUPPORTED;
}

const char *lavista_status_name(LavistaStatus status)
{
  return au::status_name(static_cast<Status>(status));
}

LavistaStatus lavista_error_get_status(const LavistaError *error)
{
  return error == nullptr ? LAVISTA_STATUS_OK : static_cast<LavistaStatus>(error->status);
}

LavistaText lavista_error_get_message(const LavistaError *error)
{
  return error == nullptr ? LavistaText{"", 0} : capi::to_c_text<LavistaText>(error->message);
}

AU_NEEDS_TRUSTED("the handle is null, or came from this library and is not used again")

void lavista_error_destroy(LavistaError *error)
{
  capi::destroy_handle(error);
}

void lavista_set_panic_hook(LavistaPanicHook hook)
{
  au::set_panic_hook(hook);
}

// ---------------------------------------------------------------------------------------------------------------------
// Text and lists

LavistaText lavista_string_get_text(const LavistaString *string)
{
  return string == nullptr ? LavistaText{"", 0} : capi::to_c_text<LavistaText>(string->value);
}

AU_NEEDS_TRUSTED("the handle is null, or came from this library and is not used again")

void lavista_string_destroy(LavistaString *string)
{
  capi::destroy_handle(string);
}

uint32_t lavista_string_list_get_count(const LavistaStringList *list)
{
  return list == nullptr ? 0 : capi::to_count(list->value.size());
}

LavistaText lavista_string_list_get_text(const LavistaStringList *list, uint32_t index)
{
  if (list == nullptr || index >= list->value.size())
    return {"", 0};
  return capi::to_c_text<LavistaText>(list->value[index]);
}

AU_NEEDS_TRUSTED("the handle is null, or came from this library and is not used again")

void lavista_string_list_destroy(LavistaStringList *list)
{
  capi::destroy_handle(list);
}

// ---------------------------------------------------------------------------------------------------------------------
// The system

bool lavista_supports(LavistaCapability capability)
{
  prepare_thread();
  return capability >= 0 && capability <= LAVISTA_CAPABILITY_INPUT_FOCUS_QUERY &&
         lavista::supports(static_cast<lavista::Capability>(capability));
}

LavistaStatus lavista_list_displays(LavistaDisplayInfo *out_displays, uint32_t capacity, uint32_t *out_count,
                                    LavistaError **out_error)
{
  prepare_thread();
  clear(out_count);
  clear(out_error);
  if (out_count == nullptr)
    return null_argument("out_count", out_error);
  const auto displays = lavista::list_displays();
  if (displays.is_err())
    return report(displays.unwrap_err(), out_error);
  const auto &found = displays.unwrap();
  *out_count = capi::to_count(found.size());
  if (out_displays != nullptr)
    for (uint32_t i = 0; i < capacity && i < found.size(); ++i)
      out_displays[i] = to_display(found[i]);
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_cursor_screen_point(LavistaCursorScreenPoint *out_point, LavistaError **out_error)
{
  prepare_thread();
  clear(out_point);
  clear(out_error);
  if (out_point == nullptr)
    return null_argument("out_point", out_error);
  const auto point = lavista::cursor_screen_point();
  if (point.is_err())
    return report(point.unwrap_err(), out_error);
  *out_point = {point.unwrap().x, point.unwrap().y, to_display(point.unwrap().display)};
  return LAVISTA_STATUS_OK;
}

LavistaColorScheme lavista_query_color_scheme(void)
{
  prepare_thread();
  const auto scheme = lavista::query_color_scheme();
  return {scheme.dark, scheme.high_contrast};
}

LavistaString *lavista_webview_version(void)
{
  prepare_thread();
  return to_string(lavista::webview_version());
}

LavistaStatus lavista_reveal_path_in_file_manager(const char *path, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::reveal_path_in_file_manager(text_of(path)), out_error);
}

LavistaStatus lavista_open_external_target(const char *target, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::open_external_target(text_of(target)), out_error);
}

LavistaStatus lavista_move_to_trash(const char *path, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::move_to_trash(text_of(path)), out_error);
}

// ---------------------------------------------------------------------------------------------------------------------
// Dialogs

LavistaStatus lavista_open_file_dialog(const char *const *filters, uint32_t filter_count, const char *default_path,
                                       LavistaString **out_path, LavistaError **out_error)
{
  prepare_thread();
  clear(out_path);
  clear(out_error);
  if (out_path == nullptr)
    return null_argument("out_path", out_error);
  return hand_over_option(lavista::open_file_dialog(views(filters, filter_count), text_of(default_path)), out_path,
                          out_error);
}

LavistaStatus lavista_open_files_dialog(const char *const *filters, uint32_t filter_count, const char *default_path,
                                        LavistaStringList **out_paths, LavistaError **out_error)
{
  prepare_thread();
  clear(out_paths);
  clear(out_error);
  if (out_paths == nullptr)
    return null_argument("out_paths", out_error);
  return hand_over_option(lavista::open_files_dialog(views(filters, filter_count), text_of(default_path)), out_paths,
                          out_error);
}

LavistaStatus lavista_save_file_dialog(const char *const *filters, uint32_t filter_count, const char *default_path,
                                       LavistaString **out_path, LavistaError **out_error)
{
  prepare_thread();
  clear(out_path);
  clear(out_error);
  if (out_path == nullptr)
    return null_argument("out_path", out_error);
  return hand_over_option(lavista::save_file_dialog(views(filters, filter_count), text_of(default_path)), out_path,
                          out_error);
}

LavistaStatus lavista_open_folder_dialog(const char *default_path, LavistaString **out_path, LavistaError **out_error)
{
  prepare_thread();
  clear(out_path);
  clear(out_error);
  if (out_path == nullptr)
    return null_argument("out_path", out_error);
  return hand_over_option(lavista::open_folder_dialog(text_of(default_path)), out_path, out_error);
}

// ---------------------------------------------------------------------------------------------------------------------
// Windows

LavistaStatus lavista_window_create(const LavistaWindowOptions *options, LavistaWindow *out_window,
                                    LavistaError **out_error)
{
  prepare_thread();
  clear(out_window);
  clear(out_error);
  if (out_window == nullptr)
    return null_argument("out_window", out_error);
  LavistaWindowOptions in = lavista_window_options_init();
  if (options != nullptr && !capi::read_struct(options, in))
    return report(au::Error::with_status(Status::InvalidArgument, au::String("options has no struct_size")), out_error);
  if (in.spa_bundle_pack == nullptr && in.spa_bundle_pack_size != 0)
    return null_argument("spa_bundle_pack", out_error);
  lavista::WindowOptions out;
  if (in.title != nullptr)
    out.title = au::String(text_of(in.title));
  out.spa_bundle_path = au::String(text_of(in.spa_bundle_path));
  out.spa_bundle_pack.bytes = list(static_cast<const au::u8 *>(in.spa_bundle_pack), in.spa_bundle_pack_size);
  out.spa_query = au::String(text_of(in.spa_query));
  out.bootstrap_json = au::String(text_of(in.bootstrap_json));
  out.icon_path = au::String(text_of(in.icon_path));
  out.titlebar_theme = au::String(text_of(in.titlebar_theme));
  out.width = in.width;
  out.height = in.height;
  out.x = in.x;
  out.y = in.y;
  out.start_maximized = in.is_start_maximized;
  out.start_hidden = in.is_start_hidden;
  out.display_index = in.display_index;
  const auto window = lavista::Window::create(out);
  if (window.is_err())
    return report(window.unwrap_err(), out_error);
  *out_window = window.unwrap().id();
  return LAVISTA_STATUS_OK;
}

bool lavista_window_update(LavistaWindow window)
{
  prepare_thread();
  return lavista::Window(window).update();
}

void lavista_window_wait_for_events(LavistaWindow window, uint32_t timeout_ms)
{
  prepare_thread();
  lavista::Window(window).wait_for_events(timeout_ms);
}

LavistaStatus lavista_window_show(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).show(), out_error);
}

LavistaStatus lavista_window_hide(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).hide(), out_error);
}

LavistaStatus lavista_window_request_close(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).request_close(), out_error);
}

LavistaStatus lavista_window_destroy(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).destroy(), out_error);
}

LavistaStatus lavista_window_minimize(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).minimize(), out_error);
}

LavistaStatus lavista_window_maximize(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).maximize(), out_error);
}

LavistaStatus lavista_window_unmaximize(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).unmaximize(), out_error);
}

LavistaStatus lavista_window_move_to_top(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).move_to_top(), out_error);
}

LavistaStatus lavista_window_focus(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).focus(), out_error);
}

LavistaStatus lavista_window_focus_content(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).focus_content(), out_error);
}

LavistaStatus lavista_window_unbind_menu_button(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).unbind_menu_button(), out_error);
}

LavistaStatus lavista_window_unbind_before_close(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).unbind_before_close(), out_error);
}

LavistaStatus lavista_window_confirm_close(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).confirm_close(), out_error);
}

LavistaStatus lavista_window_cancel_close(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).cancel_close(), out_error);
}

LavistaStatus lavista_window_extend_close(LavistaWindow window, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).extend_close(), out_error);
}

LavistaStatus lavista_window_set_title(LavistaWindow window, const char *title, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_title(text_of(title)), out_error);
}

LavistaStatus lavista_window_unbind_event(LavistaWindow window, const char *event, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).unbind_event(text_of(event)), out_error);
}

LavistaStatus lavista_window_unbind_function(LavistaWindow window, const char *name, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).unbind_function(text_of(name)), out_error);
}

LavistaStatus lavista_window_eval_script(LavistaWindow window, const char *javascript, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).eval_script(text_of(javascript)), out_error);
}

LavistaStatus lavista_window_get_size(LavistaWindow window, int32_t *out_width, int32_t *out_height,
                                      LavistaError **out_error)
{
  prepare_thread();
  clear(out_width);
  clear(out_height);
  clear(out_error);
  const auto size = lavista::Window(window).size();
  if (size.is_err())
    return report(size.unwrap_err(), out_error);
  if (out_width != nullptr)
    *out_width = size.unwrap().width;
  if (out_height != nullptr)
    *out_height = size.unwrap().height;
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_set_size(LavistaWindow window, int32_t width, int32_t height, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_size(width, height), out_error);
}

LavistaStatus lavista_window_get_position(LavistaWindow window, int32_t *out_x, int32_t *out_y,
                                          LavistaError **out_error)
{
  prepare_thread();
  clear(out_x);
  clear(out_y);
  clear(out_error);
  const auto position = lavista::Window(window).position();
  if (position.is_err())
    return report(position.unwrap_err(), out_error);
  if (out_x != nullptr)
    *out_x = position.unwrap().x;
  if (out_y != nullptr)
    *out_y = position.unwrap().y;
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_set_position(LavistaWindow window, int32_t x, int32_t y, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_position(x, y), out_error);
}

LavistaStatus lavista_window_get_placement(LavistaWindow window, LavistaWindowPlacement *out_placement,
                                           LavistaError **out_error)
{
  prepare_thread();
  clear(out_placement);
  clear(out_error);
  if (out_placement == nullptr)
    return null_argument("out_placement", out_error);
  const auto placement = lavista::Window(window).placement();
  if (placement.is_err())
    return report(placement.unwrap_err(), out_error);
  const auto &found = placement.unwrap();
  *out_placement = {found.x, found.y, found.width, found.height, found.maximized};
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_get_title(LavistaWindow window, LavistaString **out_title, LavistaError **out_error)
{
  prepare_thread();
  clear(out_title);
  clear(out_error);
  if (out_title == nullptr)
    return null_argument("out_title", out_error);
  return hand_over(lavista::Window(window).title(), out_title, out_error);
}

LavistaStatus lavista_window_is_maximized(LavistaWindow window, bool *out_is_maximized, LavistaError **out_error)
{
  prepare_thread();
  clear(out_is_maximized);
  clear(out_error);
  if (out_is_maximized == nullptr)
    return null_argument("out_is_maximized", out_error);
  const auto value = lavista::Window(window).is_maximized();
  if (value.is_err())
    return report(value.unwrap_err(), out_error);
  *out_is_maximized = value.unwrap();
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_is_fullscreen(LavistaWindow window, bool *out_is_fullscreen, LavistaError **out_error)
{
  prepare_thread();
  clear(out_is_fullscreen);
  clear(out_error);
  if (out_is_fullscreen == nullptr)
    return null_argument("out_is_fullscreen", out_error);
  const auto value = lavista::Window(window).is_fullscreen();
  if (value.is_err())
    return report(value.unwrap_err(), out_error);
  *out_is_fullscreen = value.unwrap();
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_get_native_handle(LavistaWindow window, uint64_t *out_handle, LavistaError **out_error)
{
  prepare_thread();
  clear(out_handle);
  clear(out_error);
  if (out_handle == nullptr)
    return null_argument("out_handle", out_error);
  const auto value = lavista::Window(window).native_handle();
  if (value.is_err())
    return report(value.unwrap_err(), out_error);
  *out_handle = value.unwrap();
  return LAVISTA_STATUS_OK;
}

LavistaStatus lavista_window_set_fullscreen(LavistaWindow window, bool is_fullscreen, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_fullscreen(is_fullscreen), out_error);
}

bool lavista_window_has_input_focus(LavistaWindow window)
{
  prepare_thread();
  return lavista::Window(window).has_input_focus();
}

LavistaStatus lavista_window_set_drag_strip(LavistaWindow window, const LavistaWindowDragStripOptions *options,
                                            LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  LavistaWindowDragStripOptions in = lavista_window_drag_strip_options_init();
  if (options != nullptr && !capi::read_struct(options, in))
    return report(au::Error::with_status(Status::InvalidArgument, au::String("options has no struct_size")), out_error);
  return finish(lavista::Window(window).set_drag_strip({.start_x_percentage = in.start_x_percentage,
                                                        .start_y_percentage = in.start_y_percentage,
                                                        .end_x_percentage = in.end_x_percentage,
                                                        .end_y_percentage = in.end_y_percentage,
                                                        .start_x_px = in.start_x_px,
                                                        .start_y_px = in.start_y_px,
                                                        .end_x_px = in.end_x_px,
                                                        .end_y_px = in.end_y_px}),
                out_error);
}

LavistaStatus lavista_window_set_titlebar(LavistaWindow window, const char *html, int32_t height_px,
                                          LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_titlebar(text_of(html), height_px), out_error);
}

LavistaStatus lavista_window_set_titlebar_theme(LavistaWindow window, const char *background, const char *foreground,
                                                const char *border, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).set_titlebar_theme(text_of(background), text_of(foreground), text_of(border)),
                out_error);
}

// ---------------------------------------------------------------------------------------------------------------------
// Between the program and the page

void lavista_reply_set_json(LavistaReply *reply, const char *json)
{
  if (reply != nullptr)
    reply->json = au::String(text_of(json));
}

LavistaStatus lavista_window_bind_event(LavistaWindow window, const char *event, LavistaEventCallback callback,
                                        void *user_data, LavistaDestroyUserData destroy_user_data,
                                        LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  UserData data(user_data, destroy_user_data);
  if (callback == nullptr)
    return null_argument("callback", out_error);
  return finish(
      lavista::Window(window).bind_event(text_of(event),
                                         [callback, data = std::move(data)](au::StringView arguments) -> void {
                                           const au::String text(arguments); // ends in NUL
                                           callback(data.get(), capi::to_c_text<LavistaText>(text));
                                         }),
      out_error);
}

LavistaStatus lavista_window_bind_function(LavistaWindow window, const char *name, LavistaFunctionCallback callback,
                                           void *user_data, LavistaDestroyUserData destroy_user_data,
                                           LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  UserData data(user_data, destroy_user_data);
  if (callback == nullptr)
    return null_argument("callback", out_error);
  return finish(lavista::Window(window).bind_function(
                    text_of(name),
                    [callback, data = std::move(data)](au::StringView arguments) -> au::String {
                      const au::String text(arguments); // ends in NUL
                      LavistaReply reply;
                      callback(data.get(), capi::to_c_text<LavistaText>(text), &reply);
                      return reply.json.has_value() ? std::move(*reply.json) : au::String("null");
                    }),
                out_error);
}

LavistaStatus lavista_window_bind_menu_button(LavistaWindow window, LavistaCallback callback, void *user_data,
                                              LavistaDestroyUserData destroy_user_data, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  UserData data(user_data, destroy_user_data);
  if (callback == nullptr)
    return null_argument("callback", out_error);
  return finish(
      lavista::Window(window).bind_menu_button([callback, data = std::move(data)]() -> void { callback(data.get()); }),
      out_error);
}

LavistaStatus lavista_window_bind_before_close(LavistaWindow window, LavistaCallback callback, void *user_data,
                                               LavistaDestroyUserData destroy_user_data, LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  UserData data(user_data, destroy_user_data);
  if (callback == nullptr)
    return null_argument("callback", out_error);
  return finish(
      lavista::Window(window).bind_before_close([callback, data = std::move(data)]() -> void { callback(data.get()); }),
      out_error);
}

LavistaStatus lavista_window_dispatch_event(LavistaWindow window, const char *event_name, const char *detail_json,
                                            LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).dispatch_event(
                    text_of(event_name), detail_json == nullptr ? au::StringView("null") : text_of(detail_json)),
                out_error);
}

LavistaStatus lavista_window_dispatch_event_text(LavistaWindow window, const char *event_name, const char *detail_text,
                                                 LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  return finish(lavista::Window(window).dispatch_event_text(text_of(event_name), text_of(detail_text)), out_error);
}

LavistaStatus lavista_window_post_binary_data(LavistaWindow window, const void *data, size_t size,
                                              LavistaError **out_error)
{
  prepare_thread();
  clear(out_error);
  if (data == nullptr && size != 0)
    return null_argument("data", out_error);
  return finish(lavista::Window(window).post_binary_data(list(static_cast<const au::u8 *>(data), size)), out_error);
}

// ---------------------------------------------------------------------------------------------------------------------
// For all windows

void lavista_set_window_event_listener(LavistaWindowEventListener listener, void *user_data,
                                       LavistaDestroyUserData destroy_user_data)
{
  prepare_thread();
  UserData data(user_data, destroy_user_data);
  if (listener == nullptr)
    return lavista::clear_window_event_listener();
  lavista::set_window_event_listener(
      [listener, data = std::move(data)](lavista::Window window, lavista::WindowStateEventKind kind) -> void {
        listener(data.get(), window.id(), static_cast<LavistaWindowStateEventKind>(kind));
      });
}

void lavista_set_renderer_death_listener(LavistaRendererDeathListener listener, void *user_data,
                                         LavistaDestroyUserData destroy_user_data)
{
  prepare_thread();
  UserData data(user_data, destroy_user_data);
  if (listener == nullptr)
    return lavista::clear_renderer_death_listener();
  lavista::set_renderer_death_listener(
      [listener, data = std::move(data)](lavista::Window window, lavista::RendererDeathReason reason) -> void {
        listener(data.get(), window.id(), static_cast<LavistaRendererDeathReason>(reason));
      });
}

void lavista_set_file_drop_resolver(LavistaFileDropResolver resolver, void *user_data,
                                    LavistaDestroyUserData destroy_user_data)
{
  prepare_thread();
  UserData data(user_data, destroy_user_data);
  if (resolver == nullptr)
    return lavista::clear_file_drop_resolver();
  lavista::set_file_drop_resolver([resolver, data = std::move(data)](au::StringView page, au::u32 x, au::u32 y,
                                                                     au::Span<const au::String> paths) -> au::String {
    const au::String page_id(page); // ends in NUL
    au::Vec<LavistaText> texts;
    for (const au::String &path : paths)
      texts.push_back(capi::to_c_text<LavistaText>(path));
    LavistaReply reply;
    resolver(data.get(), capi::to_c_text<LavistaText>(page_id), x, y, texts.data(), capi::to_count(texts.size()),
             &reply);
    return reply.json.has_value() ? std::move(*reply.json) : au::String();
  });
}

LavistaStatus lavista_window_inject_file_drop(LavistaWindow window, uint32_t x, uint32_t y, const char *const *paths,
                                              uint32_t path_count, LavistaString **out_payload,
                                              LavistaError **out_error)
{
  prepare_thread();
  clear(out_payload);
  clear(out_error);
  auto payload = lavista::Window(window).inject_file_drop(x, y, strings(paths, path_count));
  if (payload.is_err())
    return report(payload.unwrap_err(), out_error);
  if (out_payload != nullptr)
    *out_payload = to_string(std::move(payload).unwrap());
  return LAVISTA_STATUS_OK;
}

// ---------------------------------------------------------------------------------------------------------------------
// JSON

LavistaString *lavista_json_escape_for_string_literal(const char *text)
{
  return to_string(lavista::json_escape_for_string_literal(text_of(text)));
}

LavistaString *lavista_json_encode_strings(const char *const *items, uint32_t count)
{
  const auto texts = strings(items, count);
  return to_string(lavista::json_encode_array(au::Span<const au::String>(texts.data(), texts.size())));
}

LavistaString *lavista_json_encode_ints(const int32_t *items, uint32_t count)
{
  return to_string(lavista::json_encode_array(list(items, count)));
}

LavistaString *lavista_json_encode_floats(const float *items, uint32_t count)
{
  return to_string(lavista::json_encode_array(list(items, count)));
}
