/*
 * LaVista: A Modern Platform for C++ Desktop Apps.
 *
 * Copyright (C) 2026 I-A-S (ias@iasoft.dev)
 * Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
 *
 * This source code is licensed under the Apache License, Version 2.0.
 * A copy of this license is included in the LICENSE file at the root of this project,
 * and is also available at <https://www.apache.org/licenses/LICENSE-2.0>.
 */

/**
 * @file lavista.hpp
 * @brief LaVista for C++17 programs of any compiler, header-only on top of lavista.h.
 *
 * The names are those of the C++ modules. Everything is for the main thread. A callback must not throw.
 */

#pragma once

#include <lavista/lavista.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lavista
{
  /** @brief Numbers that mean the same in all libraries of auxid-org. New ones may come. */
  enum class Status : std::int32_t
  {
    Ok = LAVISTA_STATUS_OK,
    InvalidArgument = LAVISTA_STATUS_INVALID_ARGUMENT,
    OutOfMemory = LAVISTA_STATUS_OUT_OF_MEMORY,
    IoError = LAVISTA_STATUS_IO_ERROR,
    Unsupported = LAVISTA_STATUS_UNSUPPORTED,
    ParseError = LAVISTA_STATUS_PARSE_ERROR,
    LimitExceeded = LAVISTA_STATUS_LIMIT_EXCEEDED,
    ValidationFailed = LAVISTA_STATUS_VALIDATION_FAILED,
    Cancelled = LAVISTA_STATUS_CANCELLED,
    Internal = LAVISTA_STATUS_INTERNAL,
    NotFound = LAVISTA_STATUS_NOT_FOUND,
    Timeout = LAVISTA_STATUS_TIMEOUT,
    Closed = LAVISTA_STATUS_CLOSED,
    PermissionDenied = LAVISTA_STATUS_PERMISSION_DENIED,
    AlreadyExists = LAVISTA_STATUS_ALREADY_EXISTS,
    InvalidState = LAVISTA_STATUS_INVALID_STATE,
    Failed = LAVISTA_STATUS_FAILED,
  };

  /** @brief What went wrong. */
  class Error
  {
public:
    Error(Status status, std::string message) : m_status(status), m_message(std::move(message))
    {
    }

    [[nodiscard]] auto status() const noexcept -> Status
    {
      return m_status;
    }

    /** @brief The name of the status and the text, such as "not_found: ...". */
    [[nodiscard]] auto describe() const -> std::string
    {
      return std::string(lavista_status_name(static_cast<LavistaStatus>(m_status))) + ": " + m_message;
    }

private:
    Status m_status;
    std::string m_message;
  };

  /** @brief A value or an error, with the names of au::Result. Taking what is not there ends the program. */
  template<typename T> class [[nodiscard]] Result
  {
    using Value = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

public:
    Result(Value value) : m_state(std::in_place_index<0>, std::move(value))
    {
    }

    Result(Error error) : m_state(std::in_place_index<1>, std::move(error))
    {
    }

    [[nodiscard]] auto is_ok() const noexcept -> bool
    {
      return m_state.index() == 0;
    }

    [[nodiscard]] auto is_err() const noexcept -> bool
    {
      return m_state.index() != 0;
    }

    explicit operator bool() const noexcept
    {
      return is_ok();
    }

    /** @brief Moves the value out. */
    auto unwrap() && -> Value
    {
      if (is_err())
        stop("unwrap() of an error");
      return std::move(*std::get_if<0>(&m_state));
    }

    [[nodiscard]] auto unwrap_err() const & -> const Error &
    {
      if (is_ok())
        stop("unwrap_err() of a value");
      return *std::get_if<1>(&m_state);
    }

private:
    [[noreturn]] static auto stop(const char *why) -> void
    {
      std::fprintf(stderr, "lavista: %s\n", why);
      std::abort();
    }

    std::variant<Value, Error> m_state;
  };

  namespace detail
  {
    template<auto Free> struct Destroy
    {
      template<typename T> auto operator()(T *handle) const noexcept -> void
      {
        Free(handle);
      }
    };

    template<typename T, auto Free> using Handle = std::unique_ptr<T, Destroy<Free>>;

    inline auto to_string(LavistaText text) -> std::string
    {
      return std::string(text.data, static_cast<std::size_t>(text.size));
    }

    inline auto take(LavistaStatus status, LavistaError *error) -> Error
    {
      const Handle<LavistaError, lavista_error_destroy> owner(error);
      return Error(static_cast<Status>(status), to_string(lavista_error_get_message(error)));
    }
  } // namespace detail

  namespace detail
  {
    using String = Handle<LavistaString, lavista_string_destroy>;
    using StringList = Handle<LavistaStringList, lavista_string_list_destroy>;

    inline auto to_view(LavistaText text) -> std::string_view
    {
      return std::string_view(text.data, static_cast<std::size_t>(text.size));
    }

    inline auto take_string(LavistaString *made) -> std::string
    {
      const String owner(made);
      return to_string(lavista_string_get_text(made));
    }

    inline auto to_pointers(const std::vector<std::string> &texts) -> std::vector<const char *>
    {
      std::vector<const char *> out;
      out.reserve(texts.size());
      for (const std::string &text : texts)
        out.push_back(text.c_str());
      return out;
    }

    template<typename Call> auto run(Call &&call) -> Result<void>
    {
      LavistaError *error = nullptr;
      if (const LavistaStatus status = call(&error); status != LAVISTA_STATUS_OK)
        return take(status, error);
      return std::monostate{};
    }

    template<typename T, typename Call> auto run_for(Call &&call) -> Result<T>
    {
      T value{};
      LavistaError *error = nullptr;
      if (const LavistaStatus status = call(&value, &error); status != LAVISTA_STATUS_OK)
        return take(status, error);
      return value;
    }

    // A dialog, which gives nothing if the user cancels.
    template<typename Call> auto ask_path(Call &&call) -> Result<std::optional<std::string>>
    {
      LavistaString *made = nullptr;
      LavistaError *error = nullptr;
      if (const LavistaStatus status = call(&made, &error); status != LAVISTA_STATUS_OK)
        return take(status, error);
      if (made == nullptr)
        return std::optional<std::string>();
      return std::optional<std::string>(take_string(made));
    }

    // C gets a pointer to a copy of the function, and gives it back to free_function when it is done with it.
    template<typename F> auto keep(F function) -> void *
    {
      return new F(std::move(function));
    }

    template<typename F> auto free_function(void *function) -> void
    {
      delete static_cast<F *>(function);
    }

    template<typename F> auto call_function(void *function) noexcept -> void
    {
      (*static_cast<F *>(function))();
    }
  } // namespace detail

  /** @brief What a system may not have. Ask lavista_supports(). */
  enum class Capability : std::int32_t
  {
    FileDragOut = LAVISTA_CAPABILITY_FILE_DRAG_OUT,                  ///< Files can be dragged out of the app.
    BinaryPostTransport = LAVISTA_CAPABILITY_BINARY_POST_TRANSPORT,  ///< lavista_window_post_binary_data() works.
    PerWindowFrameTheme = LAVISTA_CAPABILITY_PER_WINDOW_FRAME_THEME, ///< The frame of one window can have a theme.
    OsColorSchemeEvents =
        LAVISTA_CAPABILITY_OS_COLOR_SCHEME_EVENTS,          ///< There is an event when the colors of the system change.
    OsResumeEvents = LAVISTA_CAPABILITY_OS_RESUME_EVENTS,   ///< There is an event when the system wakes up.
    WindowRaise = LAVISTA_CAPABILITY_WINDOW_RAISE,          ///< lavista_window_move_to_top() raises the window.
    EmbeddedBundle = LAVISTA_CAPABILITY_EMBEDDED_BUNDLE,    ///< A page can come from memory, see LavistaWindowOptions.
    InputFocusQuery = LAVISTA_CAPABILITY_INPUT_FOCUS_QUERY, ///< lavista_window_has_input_focus() knows it.
  };

  /** @brief What has changed about a window or the system. */
  enum class WindowStateEventKind : std::int32_t
  {
    StateChanged =
        LAVISTA_WINDOW_STATE_EVENT_KIND_STATE_CHANGED, ///< Maximized, minimized, restored, fullscreen or focus.
    DisplayChanged = LAVISTA_WINDOW_STATE_EVENT_KIND_DISPLAY_CHANGED, ///< The displays, or how many pixels an inch has.
    Resumed = LAVISTA_WINDOW_STATE_EVENT_KIND_RESUMED,                ///< The system woke up.
    ColorSchemeChanged = LAVISTA_WINDOW_STATE_EVENT_KIND_COLOR_SCHEME_CHANGED, ///< See lavista_query_color_scheme().
  };

  /** @brief Why the process of a page is gone. */
  enum class RendererDeathReason : std::int32_t
  {
    Crashed = LAVISTA_RENDERER_DEATH_REASON_CRASHED,
    KilledByOom = LAVISTA_RENDERER_DEATH_REASON_KILLED_BY_OOM, ///< It took too much memory.
    Unresponsive = LAVISTA_RENDERER_DEATH_REASON_UNRESPONSIVE, ///< It hangs, and may still recover.
  };

  /** @brief A display, in pixels of the virtual desktop. */
  struct DisplayInfo
  {
    std::int32_t index = -1;
    std::int32_t width = -1;
    std::int32_t height = -1;
    std::int32_t x = -1;
    std::int32_t y = -1;
  };

  /** @brief Where the pointer is on the virtual desktop, and the display that it is over. */
  struct CursorScreenPoint
  {
    std::int32_t x = 0;
    std::int32_t y = 0;
    DisplayInfo display;
  };

  /** @brief What the system prefers. */
  struct ColorScheme
  {
    bool dark = false;
    bool high_contrast = false;
  };

  /** @brief A page packed by tools/lvpack.py. The bytes must outlive every window with it. */
  struct BundlePackView
  {
    const void *data = nullptr;
    std::size_t size = 0;

    [[nodiscard]] auto valid() const noexcept -> bool
    {
      return size != 0;
    }
  };

  struct WindowOptions
  {
    std::string title = "LaVista App";
    std::string spa_bundle_path;    ///< The folder of the page, with its index.html.
    BundlePackView spa_bundle_pack; ///< Used instead of the folder if there is one.
    std::string spa_query;          ///< What follows the ? in the address of the page. Windows only.
    std::string bootstrap_json;     ///< A JSON object that the page gets when it asks for it.
    std::string icon_path;          ///< A PNG or JPEG file.
    std::string titlebar_theme;     ///< "", "glass", "neon", "minimal" or "flat".

    std::int32_t width = 800;
    std::int32_t height = 600;
    std::int32_t x = -1; ///< -1 lets the system choose.
    std::int32_t y = -1;

    bool start_maximized = false;
    bool start_hidden = false; ///< Until Window::show().

    std::int32_t display_index = -1; ///< -1 for the primary one.
  };

  /** @brief Where a window is, or where it goes back to if it is maximized. */
  struct WindowPlacement
  {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 800;
    std::int32_t height = 600;
    bool maximized = false;
  };

  /** @brief A part of the page that moves the window. Pixels count if they are not negative, percents otherwise. */
  struct WindowDragStripOptions
  {
    float start_x_percentage = 0.0f;
    float start_y_percentage = 0.0f;
    float end_x_percentage = 100.0f;
    float end_y_percentage = 5.0f;
    std::int32_t start_x_px = -1;
    std::int32_t start_y_px = -1;
    std::int32_t end_x_px = -1;
    std::int32_t end_y_px = -1;
  };

  struct WindowSize
  {
    std::int32_t width = 0;
    std::int32_t height = 0;
  };

  struct WindowPosition
  {
    std::int32_t x = 0;
    std::int32_t y = 0;
  };

  /**
   * @brief A window of the system with a web page in it. It is only a number, so it can be copied and kept.
   *
   * The destructor does nothing: destroy() ends the window. After that, every function gives an error.
   */
  class Window
  {
public:
    constexpr Window() = default;

    constexpr explicit Window(std::uint64_t id) : m_id(id)
    {
    }

    [[nodiscard]] constexpr auto id() const noexcept -> std::uint64_t
    {
      return m_id;
    }

    [[nodiscard]] friend constexpr auto operator==(Window a, Window b) noexcept -> bool
    {
      return a.m_id == b.m_id;
    }

    [[nodiscard]] friend constexpr auto operator!=(Window a, Window b) noexcept -> bool
    {
      return a.m_id != b.m_id;
    }

    [[nodiscard]] static auto create(const WindowOptions &options) -> Result<Window>
    {
      LavistaWindowOptions in = lavista_window_options_init();
      in.title = options.title.c_str();
      in.spa_bundle_path = options.spa_bundle_path.c_str();
      in.spa_bundle_pack = options.spa_bundle_pack.data;
      in.spa_bundle_pack_size = options.spa_bundle_pack.size;
      in.spa_query = options.spa_query.c_str();
      in.bootstrap_json = options.bootstrap_json.c_str();
      in.icon_path = options.icon_path.c_str();
      in.titlebar_theme = options.titlebar_theme.c_str();
      in.width = options.width;
      in.height = options.height;
      in.x = options.x;
      in.y = options.y;
      in.display_index = options.display_index;
      in.is_start_maximized = options.start_maximized;
      in.is_start_hidden = options.start_hidden;
      LavistaWindow made = 0;
      LavistaError *error = nullptr;
      if (const LavistaStatus status = lavista_window_create(&in, &made, &error); status != LAVISTA_STATUS_OK)
        return detail::take(status, error);
      return Window(made);
    }

    /** @brief Handles what has happened since the last call. False once the window is closed. */
    [[nodiscard]] auto update() const -> bool
    {
      return lavista_window_update(m_id);
    }

    /** @brief Sleeps until something happens, or the time is over. */
    auto wait_for_events(std::uint32_t timeout_ms = 100) const -> void
    {
      lavista_window_wait_for_events(m_id, timeout_ms);
    }

    /** @brief Shows a window that was created with start_hidden, or was hidden. */
    [[nodiscard]] auto show() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_show(m_id, error); });
    }

    /** @brief Hides the window. The page lives on. */
    [[nodiscard]] auto hide() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_hide(m_id, error); });
    }

    /** @brief Asks the window to close, as the user would. Go on with update() until it says false. */
    [[nodiscard]] auto request_close() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_request_close(m_id, error); });
    }

    /** @brief Ends the window. Its number names nothing afterwards. */
    [[nodiscard]] auto destroy() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_destroy(m_id, error); });
    }

    [[nodiscard]] auto minimize() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_minimize(m_id, error); });
    }

    /** @brief Does nothing while fullscreen. */
    [[nodiscard]] auto maximize() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_maximize(m_id, error); });
    }

    /** @brief Does nothing while fullscreen. */
    [[nodiscard]] auto unmaximize() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_unmaximize(m_id, error); });
    }

    /** @brief Raises the window without taking the focus. */
    [[nodiscard]] auto move_to_top() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_move_to_top(m_id, error); });
    }

    /** @brief Brings the window to the front, and gives its page the keyboard. */
    [[nodiscard]] auto focus() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_focus(m_id, error); });
    }

    /** @brief Gives the page the keyboard. */
    [[nodiscard]] auto focus_content() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_focus_content(m_id, error); });
    }

    [[nodiscard]] auto unbind_menu_button() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_unbind_menu_button(m_id, error); });
    }

    /** @brief Closing needs no answer anymore. */
    [[nodiscard]] auto unbind_before_close() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_unbind_before_close(m_id, error); });
    }

    /** @brief Goes on with a close that a before-close callback has put off. */
    [[nodiscard]] auto confirm_close() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_confirm_close(m_id, error); });
    }

    /** @brief Forgets a close that a before-close callback has put off. */
    [[nodiscard]] auto cancel_close() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_cancel_close(m_id, error); });
    }

    /** @brief Gives such a close more time. Call it now and then while the user is asked something. */
    [[nodiscard]] auto extend_close() const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_extend_close(m_id, error); });
    }

    /** @brief Also the text of the default title bar. */
    [[nodiscard]] auto set_title(const std::string &title) const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_set_title(m_id, title.c_str(), error); });
    }

    [[nodiscard]] auto unbind_event(const std::string &event) const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_unbind_event(m_id, event.c_str(), error); });
    }

    [[nodiscard]] auto unbind_function(const std::string &name) const -> Result<void>
    {
      return detail::run(
          [&](LavistaError **error) { return lavista_window_unbind_function(m_id, name.c_str(), error); });
    }

    /** @brief Runs JavaScript in the page, some time later. Unsupported in builds without LAVISTA_TEST_AFFORDANCES. */
    [[nodiscard]] auto eval_script(const std::string &javascript) const -> Result<void>
    {
      return detail::run(
          [&](LavistaError **error) { return lavista_window_eval_script(m_id, javascript.c_str(), error); });
    }

    /** @brief The size without the frame, in pixels. */
    [[nodiscard]] auto size() const -> Result<WindowSize>
    {
      return detail::run_for<WindowSize>([&](auto *out, LavistaError **error) {
        return lavista_window_get_size(m_id, &out->width, &out->height, error);
      });
    }

    [[nodiscard]] auto set_size(std::int32_t width, std::int32_t height) const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_set_size(m_id, width, height, error); });
    }

    /** @brief Where the top left corner is on the virtual desktop. */
    [[nodiscard]] auto position() const -> Result<WindowPosition>
    {
      return detail::run_for<WindowPosition>(
          [&](auto *out, LavistaError **error) { return lavista_window_get_position(m_id, &out->x, &out->y, error); });
    }

    [[nodiscard]] auto set_position(std::int32_t x, std::int32_t y) const -> Result<void>
    {
      return detail::run([&](LavistaError **error) { return lavista_window_set_position(m_id, x, y, error); });
    }

    [[nodiscard]] auto placement() const -> Result<WindowPlacement>
    {
      LavistaWindowPlacement in{};
      LavistaError *error = nullptr;
      if (const LavistaStatus status = lavista_window_get_placement(m_id, &in, &error); status != LAVISTA_STATUS_OK)
        return detail::take(status, error);
      return WindowPlacement{in.x, in.y, in.width, in.height, in.maximized};
    }

    [[nodiscard]] auto title() const -> Result<std::string>
    {
      LavistaString *made = nullptr;
      LavistaError *error = nullptr;
      if (const LavistaStatus status = lavista_window_get_title(m_id, &made, &error); status != LAVISTA_STATUS_OK)
        return detail::take(status, error);
      return detail::take_string(made);
    }

    [[nodiscard]] auto is_maximized() const -> Result<bool>
    {
      return detail::run_for<bool>(
          [&](bool *out, LavistaError **error) { return lavista_window_is_maximized(m_id, out, error); });
    }

    [[nodiscard]] auto is_fullscreen() const -> Result<bool>
    {
      return detail::run_for<bool>(
          [&](bool *out, LavistaError **error) { return lavista_window_is_fullscreen(m_id, out, error); });
    }

    /** @brief The HWND on Windows. An error where there is none. */
    [[nodiscard]] auto native_handle() const -> Result<std::uint64_t>
    {
      return detail::run_for<std::uint64_t>(
          [&](std::uint64_t *out, LavistaError **error) { return lavista_window_get_native_handle(m_id, out, error); });
    }

    [[nodiscard]] auto set_fullscreen(bool is_fullscreen) const -> Result<void>
    {
      return detail::run(
          [&](LavistaError **error) { return lavista_window_set_fullscreen(m_id, is_fullscreen, error); });
    }

    /** @brief False if the system does not say. */
    [[nodiscard]] auto has_input_focus() const -> bool
    {
      return lavista_window_has_input_focus(m_id);
    }

    [[nodiscard]] auto set_drag_strip(const WindowDragStripOptions &options) const -> Result<void>
    {
      LavistaWindowDragStripOptions in = lavista_window_drag_strip_options_init();
      in.start_x_percentage = options.start_x_percentage;
      in.start_y_percentage = options.start_y_percentage;
      in.end_x_percentage = options.end_x_percentage;
      in.end_y_percentage = options.end_y_percentage;
      in.start_x_px = options.start_x_px;
      in.start_y_px = options.start_y_px;
      in.end_x_px = options.end_x_px;
      in.end_y_px = options.end_y_px;
      return detail::run([&](LavistaError **error) { return lavista_window_set_drag_strip(m_id, &in, error); });
    }

    /** @brief Shows HTML as the title bar. An empty text removes it. */
    [[nodiscard]] auto set_titlebar(const std::string &html, std::int32_t height_px = 40) const -> Result<void>
    {
      return detail::run(
          [&](LavistaError **error) { return lavista_window_set_titlebar(m_id, html.c_str(), height_px, error); });
    }

    /** @brief Colors as in CSS. An empty text keeps one as it is. */
    [[nodiscard]] auto set_titlebar_theme(const std::string &background, const std::string &foreground,
                                          const std::string &border) const -> Result<void>
    {
      return detail::run([&](LavistaError **error) {
        return lavista_window_set_titlebar_theme(m_id, background.c_str(), foreground.c_str(), border.c_str(), error);
      });
    }

    /** @brief Calls the callback with a JSON array of the arguments when the page calls window.<event>(...). */
    [[nodiscard]] auto bind_event(const std::string &event, std::function<void(std::string_view)> callback) const
        -> Result<void>
    {
      using F = std::function<void(std::string_view)>;
      const LavistaEventCallback call = [](void *function, LavistaText arguments) noexcept {
        (*static_cast<F *>(function))(detail::to_view(arguments));
      };
      return detail::run([&](LavistaError **error) {
        return lavista_window_bind_event(m_id, event.c_str(), call, detail::keep(std::move(callback)),
                                         detail::free_function<F>, error);
      });
    }

    /** @brief The same, with a JSON value as the reply: window.<name>(...) gives a Promise. */
    [[nodiscard]] auto bind_function(const std::string &name,
                                     std::function<std::string(std::string_view)> handler) const -> Result<void>
    {
      using F = std::function<std::string(std::string_view)>;
      const LavistaFunctionCallback call = [](void *function, LavistaText arguments, LavistaReply *reply) noexcept {
        lavista_reply_set_json(reply, (*static_cast<F *>(function))(detail::to_view(arguments)).c_str());
      };
      return detail::run([&](LavistaError **error) {
        return lavista_window_bind_function(m_id, name.c_str(), call, detail::keep(std::move(handler)),
                                            detail::free_function<F>, error);
      });
    }

    /** @brief For the menu button of the default title bar. */
    [[nodiscard]] auto bind_menu_button(std::function<void()> callback) const -> Result<void>
    {
      using F = std::function<void()>;
      return detail::run([&](LavistaError **error) {
        return lavista_window_bind_menu_button(m_id, detail::call_function<F>, detail::keep(std::move(callback)),
                                               detail::free_function<F>, error);
      });
    }

    /** @brief Calls the callback when the user wants to close the window, which stays open until confirm_close(). */
    [[nodiscard]] auto bind_before_close(std::function<void()> callback) const -> Result<void>
    {
      using F = std::function<void()>;
      return detail::run([&](LavistaError **error) {
        return lavista_window_bind_before_close(m_id, detail::call_function<F>, detail::keep(std::move(callback)),
                                                detail::free_function<F>, error);
      });
    }

    /** @brief Sends a CustomEvent to the page. */
    [[nodiscard]] auto dispatch_event(const std::string &event_name, const std::string &detail_json = "null") const
        -> Result<void>
    {
      return detail::run([&](LavistaError **error) {
        return lavista_window_dispatch_event(m_id, event_name.c_str(), detail_json.c_str(), error);
      });
    }

    /** @brief The same with any text. */
    [[nodiscard]] auto dispatch_event_text(const std::string &event_name, const std::string &detail_text) const
        -> Result<void>
    {
      return detail::run([&](LavistaError **error) {
        return lavista_window_dispatch_event_text(m_id, event_name.c_str(), detail_text.c_str(), error);
      });
    }

    /** @brief Sends bytes to the page. See Capability::BinaryPostTransport. */
    [[nodiscard]] auto post_binary_data(const void *data, std::size_t size) const -> Result<void>
    {
      return detail::run(
          [&](LavistaError **error) { return lavista_window_post_binary_data(m_id, data, size, error); });
    }

    /** @brief Does as if files had been dropped, for tests. Gives what the page got. */
    [[nodiscard]] auto inject_file_drop(std::uint32_t x, std::uint32_t y, const std::vector<std::string> &paths) const
        -> Result<std::string>
    {
      const std::vector<const char *> list = detail::to_pointers(paths);
      LavistaString *made = nullptr;
      LavistaError *error = nullptr;
      const LavistaStatus status = lavista_window_inject_file_drop(
          m_id, x, y, list.data(), static_cast<std::uint32_t>(list.size()), &made, &error);
      if (status != LAVISTA_STATUS_OK)
        return detail::take(status, error);
      return detail::take_string(made);
    }

private:
    std::uint64_t m_id = 0;
  };

  /** @brief Whether this system can do it. */
  [[nodiscard]] inline auto supports(Capability capability) -> bool
  {
    return lavista_supports(static_cast<LavistaCapability>(capability));
  }

  inline auto list_displays() -> Result<std::vector<DisplayInfo>>
  {
    std::vector<LavistaDisplayInfo> found(8);
    std::uint32_t count = 0;
    for (;;)
    {
      LavistaError *error = nullptr;
      const LavistaStatus status =
          lavista_list_displays(found.data(), static_cast<std::uint32_t>(found.size()), &count, &error);
      if (status != LAVISTA_STATUS_OK)
        return detail::take(status, error);
      if (count <= found.size())
        break;
      found.resize(count);
    }
    std::vector<DisplayInfo> displays;
    for (std::uint32_t i = 0; i < count; ++i)
      displays.push_back({found[i].index, found[i].width, found[i].height, found[i].x, found[i].y});
    return displays;
  }

  inline auto cursor_screen_point() -> Result<CursorScreenPoint>
  {
    LavistaCursorScreenPoint in{};
    LavistaError *error = nullptr;
    if (const LavistaStatus status = lavista_cursor_screen_point(&in, &error); status != LAVISTA_STATUS_OK)
      return detail::take(status, error);
    return CursorScreenPoint{
        in.x, in.y, {in.display.index, in.display.width, in.display.height, in.display.x, in.display.y}};
  }

  [[nodiscard]] inline auto query_color_scheme() -> ColorScheme
  {
    const LavistaColorScheme in = lavista_query_color_scheme();
    return {in.dark, in.high_contrast};
  }

  /** @brief Empty if it is unknown. */
  [[nodiscard]] inline auto webview_version() -> std::string
  {
    return detail::take_string(lavista_webview_version());
  }

  /** @brief Shows a file or folder in the file manager, selected. */
  inline auto reveal_path_in_file_manager(const std::string &path) -> Result<void>
  {
    return detail::run([&](LavistaError **error) { return lavista_reveal_path_in_file_manager(path.c_str(), error); });
  }

  /** @brief Opens an address or a file with the program that the system has for it. */
  inline auto open_external_target(const std::string &target) -> Result<void>
  {
    return detail::run([&](LavistaError **error) { return lavista_open_external_target(target.c_str(), error); });
  }

  inline auto move_to_trash(const std::string &path) -> Result<void>
  {
    return detail::run([&](LavistaError **error) { return lavista_move_to_trash(path.c_str(), error); });
  }

  /** @brief A filter is a group of extensions, such as "png,jpg". Nothing if the user cancels. */
  inline auto open_file_dialog(const std::vector<std::string> &filters = {}, const std::string &default_path = {})
      -> Result<std::optional<std::string>>
  {
    const std::vector<const char *> list = detail::to_pointers(filters);
    return detail::ask_path([&](LavistaString **out, LavistaError **error) {
      return lavista_open_file_dialog(list.data(), static_cast<std::uint32_t>(list.size()), default_path.c_str(), out,
                                      error);
    });
  }

  /** @brief A filter is a group of extensions, such as "png,jpg". Nothing if the user cancels. */
  inline auto save_file_dialog(const std::vector<std::string> &filters = {}, const std::string &default_path = {})
      -> Result<std::optional<std::string>>
  {
    const std::vector<const char *> list = detail::to_pointers(filters);
    return detail::ask_path([&](LavistaString **out, LavistaError **error) {
      return lavista_save_file_dialog(list.data(), static_cast<std::uint32_t>(list.size()), default_path.c_str(), out,
                                      error);
    });
  }

  inline auto open_files_dialog(const std::vector<std::string> &filters = {}, const std::string &default_path = {})
      -> Result<std::optional<std::vector<std::string>>>
  {
    const std::vector<const char *> list = detail::to_pointers(filters);
    LavistaStringList *made = nullptr;
    LavistaError *error = nullptr;
    const LavistaStatus status = lavista_open_files_dialog(list.data(), static_cast<std::uint32_t>(list.size()),
                                                           default_path.c_str(), &made, &error);
    if (status != LAVISTA_STATUS_OK)
      return detail::take(status, error);
    if (made == nullptr)
      return std::optional<std::vector<std::string>>();
    const detail::StringList owner(made);
    std::vector<std::string> paths;
    for (std::uint32_t i = 0; i < lavista_string_list_get_count(made); ++i)
      paths.push_back(detail::to_string(lavista_string_list_get_text(made, i)));
    return std::optional<std::vector<std::string>>(std::move(paths));
  }

  inline auto open_folder_dialog(const std::string &default_path = {}) -> Result<std::optional<std::string>>
  {
    return detail::ask_path([&](LavistaString **out, LavistaError **error) {
      return lavista_open_folder_dialog(default_path.c_str(), out, error);
    });
  }

  /** @brief There is one for all windows. */
  inline auto set_window_event_listener(std::function<void(Window, WindowStateEventKind)> listener) -> void
  {
    using F = std::function<void(Window, WindowStateEventKind)>;
    const LavistaWindowEventListener call = [](void *function, LavistaWindow window,
                                               LavistaWindowStateEventKind value) noexcept {
      (*static_cast<F *>(function))(Window(window), static_cast<WindowStateEventKind>(value));
    };
    lavista_set_window_event_listener(call, detail::keep(std::move(listener)), detail::free_function<F>);
  }

  inline auto clear_window_event_listener() -> void
  {
    lavista_set_window_event_listener(nullptr, nullptr, nullptr);
  }

  /** @brief There is one for all windows. */
  inline auto set_renderer_death_listener(std::function<void(Window, RendererDeathReason)> listener) -> void
  {
    using F = std::function<void(Window, RendererDeathReason)>;
    const LavistaRendererDeathListener call = [](void *function, LavistaWindow window,
                                                 LavistaRendererDeathReason value) noexcept {
      (*static_cast<F *>(function))(Window(window), static_cast<RendererDeathReason>(value));
    };
    lavista_set_renderer_death_listener(call, detail::keep(std::move(listener)), detail::free_function<F>);
  }

  inline auto clear_renderer_death_listener() -> void
  {
    lavista_set_renderer_death_listener(nullptr, nullptr, nullptr);
  }

  /** @brief Gets the paths of dropped files, and gives the JSON that the page gets. "" for nothing. */
  using FileDropResolver = std::function<std::string(std::string_view page_id, std::uint32_t x, std::uint32_t y,
                                                     const std::vector<std::string> &paths)>;

  inline auto set_file_drop_resolver(FileDropResolver resolver) -> void
  {
    const LavistaFileDropResolver call = [](void *function, LavistaText page_id, std::uint32_t x, std::uint32_t y,
                                            const LavistaText *paths, std::uint32_t count,
                                            LavistaReply *reply) noexcept {
      std::vector<std::string> list;
      for (std::uint32_t i = 0; i < count; ++i)
        list.push_back(detail::to_string(paths[i]));
      lavista_reply_set_json(
          reply, (*static_cast<FileDropResolver *>(function))(detail::to_view(page_id), x, y, list).c_str());
    };
    lavista_set_file_drop_resolver(call, detail::keep(std::move(resolver)), detail::free_function<FileDropResolver>);
  }

  inline auto clear_file_drop_resolver() -> void
  {
    lavista_set_file_drop_resolver(nullptr, nullptr, nullptr);
  }

  /** @brief The text in quotes, up to its first NUL. */
  [[nodiscard]] inline auto json_escape_for_string_literal(const std::string &text) -> std::string
  {
    return detail::take_string(lavista_json_escape_for_string_literal(text.c_str()));
  }

  [[nodiscard]] inline auto json_encode_array(const std::vector<std::string> &items) -> std::string
  {
    const std::vector<const char *> list = detail::to_pointers(items);
    return detail::take_string(lavista_json_encode_strings(list.data(), static_cast<std::uint32_t>(list.size())));
  }

  [[nodiscard]] inline auto json_encode_array(const std::vector<std::int32_t> &items) -> std::string
  {
    return detail::take_string(lavista_json_encode_ints(items.data(), static_cast<std::uint32_t>(items.size())));
  }

  [[nodiscard]] inline auto json_encode_array(const std::vector<float> &items) -> std::string
  {
    return detail::take_string(lavista_json_encode_floats(items.data(), static_cast<std::uint32_t>(items.size())));
  }
} // namespace lavista
