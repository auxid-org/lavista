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
 * @file lavista.h
 * @brief The LaVista C API (C99).
 *
 * Conventions, the same in all C libraries of auxid-org:
 * - Functions that can fail return an LavistaStatus. 0 (LAVISTA_STATUS_OK) is success. The numbers mean the same in
 * every library, and new ones may come: accept those that you do not know.
 * - Their last parameter is an optional `LavistaError **out_error`. After a failure it has the text, and you free it
 * with lavista_error_destroy(). After a success it is NULL. Pass NULL if you do not need it.
 * - After a failure, every other out_ parameter is NULL or 0.
 * - What you get as an `out_` pointer to a handle is yours. Free it with its _destroy function, which takes NULL too.
 * - Text is UTF-8. Text that you pass ends in NUL, and NULL is an empty one. Text that you get ends in NUL as well.
 * - A LavistaWindow is a number and not a handle: it can be copied and kept. After lavista_window_destroy() it names
 *   nothing, and every function with it gives LAVISTA_STATUS_NOT_FOUND.
 * - Everything is for the main thread, on macOS the first one of the process. Callbacks are called on it as well, from
 *   lavista_window_update().
 * - Functions that take a callback also take a pointer for it, and a function that frees what this points to. That one
 * can be NULL. Otherwise it is called exactly once, when the callback is not needed anymore, and also if binding it
 * fails.
 */

#ifndef LAVISTA_LAVISTA_H
#define LAVISTA_LAVISTA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(LAVISTA_SHARED_BUILD)
#  if defined(_WIN32) || defined(__CYGWIN__)
#    if defined(LAVISTA_BUILDING_LIBRARY)
#      define LAVISTA_API __declspec(dllexport)
#    else
#      define LAVISTA_API __declspec(dllimport)
#    endif
#  elif defined(LAVISTA_BUILDING_LIBRARY)
#    define LAVISTA_API __attribute__((visibility("default")))
#  else
#    define LAVISTA_API
#  endif
#else
#  define LAVISTA_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

  /* ---- Version ---- */

#define LAVISTA_VERSION_MAJOR 0
#define LAVISTA_VERSION_MINOR 1
#define LAVISTA_VERSION_PATCH 0

/** @brief Packs a version as (major << 22) | (minor << 12) | patch. */
#define LAVISTA_MAKE_VERSION(major, minor, patch)                                                                      \
  ((((uint32_t) (major)) << 22) | (((uint32_t) (minor)) << 12) | ((uint32_t) (patch)))

/** @brief The version of this header. */
#define LAVISTA_HEADER_VERSION LAVISTA_MAKE_VERSION(LAVISTA_VERSION_MAJOR, LAVISTA_VERSION_MINOR, LAVISTA_VERSION_PATCH)

  /** @brief The version of the linked library, packed like LAVISTA_MAKE_VERSION. */
  LAVISTA_API uint32_t lavista_version(void);

  /* ---- Status and errors ---- */

  typedef int32_t LavistaStatus;
#define LAVISTA_STATUS_OK 0                 /**< No error. */
#define LAVISTA_STATUS_INVALID_ARGUMENT 1   /**< The caller passed something wrong. */
#define LAVISTA_STATUS_OUT_OF_MEMORY 2      /**< There is not enough memory. */
#define LAVISTA_STATUS_IO_ERROR 3           /**< A file or a device failed. */
#define LAVISTA_STATUS_UNSUPPORTED 4        /**< The system cannot do this. */
#define LAVISTA_STATUS_PARSE_ERROR 5        /**< The input is malformed. */
#define LAVISTA_STATUS_LIMIT_EXCEEDED 6     /**< More than a limit allows. */
#define LAVISTA_STATUS_VALIDATION_FAILED 7  /**< It could be read, but breaks a rule. */
#define LAVISTA_STATUS_CANCELLED 8          /**< The caller asked to stop. */
#define LAVISTA_STATUS_INTERNAL 9           /**< A bug in the library. */
#define LAVISTA_STATUS_NOT_FOUND 10         /**< There is no such thing. */
#define LAVISTA_STATUS_TIMEOUT 11           /**< The time was over. */
#define LAVISTA_STATUS_CLOSED 12            /**< The other side is gone. */
#define LAVISTA_STATUS_PERMISSION_DENIED 13 /**< The system does not allow it. */
#define LAVISTA_STATUS_ALREADY_EXISTS 14    /**< It is there already. */
#define LAVISTA_STATUS_INVALID_STATE 15     /**< Not now, or not in this order. */
#define LAVISTA_STATUS_FAILED 16            /**< Something else. The text says what. */

  /** @brief A stable name for a status, such as "not_found". "unknown" for other numbers. */
  LAVISTA_API const char *lavista_status_name(LavistaStatus status);

  /** @brief LAVISTA_STATUS_OK if the linked library fits this header: pass LAVISTA_HEADER_VERSION. */
  LAVISTA_API LavistaStatus lavista_check_version(uint32_t header_version);

  /** @brief Text with its size in bytes. It also ends in NUL. */
  typedef struct LavistaText
  {
    const char *data;
    uint32_t size;
  } LavistaText;

  /** @brief What went wrong in one call. */
  typedef struct LavistaError LavistaError;
  LAVISTA_API LavistaStatus lavista_error_get_status(const LavistaError *error);
  LAVISTA_API LavistaText lavista_error_get_message(const LavistaError *error);
  LAVISTA_API void lavista_error_destroy(LavistaError *error);

  /** @brief Gets the message of a bug in LaVista, and where it was found. */
  typedef void (*LavistaPanicHook)(const char *message, const char *file, uint32_t line);

  /**
   * @brief Sets what is called before a bug that LaVista finds in itself ends the program, for example to log it.
   *
   * The program ends in any case. NULL removes the hook. A closed window never leads here: it gives a status.
   */
  LAVISTA_API void lavista_set_panic_hook(LavistaPanicHook hook);

  /* ---- Text and lists ---- */

  /** @brief Text that is yours. */
  typedef struct LavistaString LavistaString;
  /** @brief Lives as long as the string. */
  LAVISTA_API LavistaText lavista_string_get_text(const LavistaString *string);
  LAVISTA_API void lavista_string_destroy(LavistaString *string);

  /** @brief A list of texts that is yours. */
  typedef struct LavistaStringList LavistaStringList;
  LAVISTA_API uint32_t lavista_string_list_get_count(const LavistaStringList *list);
  /** @brief Lives as long as the list. Empty if there is no such index. */
  LAVISTA_API LavistaText lavista_string_list_get_text(const LavistaStringList *list, uint32_t index);
  LAVISTA_API void lavista_string_list_destroy(LavistaStringList *list);

  /* ---- The system ---- */

  /** @brief What a system may not have. Ask lavista_supports(). */
  typedef int32_t LavistaCapability;
#define LAVISTA_CAPABILITY_FILE_DRAG_OUT 0          /**< Files can be dragged out of the app. */
#define LAVISTA_CAPABILITY_BINARY_POST_TRANSPORT 1  /**< lavista_window_post_binary_data() works. */
#define LAVISTA_CAPABILITY_PER_WINDOW_FRAME_THEME 2 /**< The frame of one window can have a theme. */
#define LAVISTA_CAPABILITY_OS_COLOR_SCHEME_EVENTS 3 /**< There is an event when the colors of the system change. */
#define LAVISTA_CAPABILITY_OS_RESUME_EVENTS 4       /**< There is an event when the system wakes up. */
#define LAVISTA_CAPABILITY_WINDOW_RAISE 5           /**< lavista_window_move_to_top() raises the window. */
#define LAVISTA_CAPABILITY_EMBEDDED_BUNDLE 6        /**< A page can come from memory, see LavistaWindowOptions. */
#define LAVISTA_CAPABILITY_INPUT_FOCUS_QUERY 7      /**< lavista_window_has_input_focus() knows it. */

  /** @brief What has changed about a window or the system. */
  typedef int32_t LavistaWindowStateEventKind;
#define LAVISTA_WINDOW_STATE_EVENT_KIND_STATE_CHANGED 0   /**< Maximized, minimized, restored, fullscreen or focus. */
#define LAVISTA_WINDOW_STATE_EVENT_KIND_DISPLAY_CHANGED 1 /**< The displays, or how many pixels an inch has. */
#define LAVISTA_WINDOW_STATE_EVENT_KIND_RESUMED 2         /**< The system woke up. */
#define LAVISTA_WINDOW_STATE_EVENT_KIND_COLOR_SCHEME_CHANGED 3 /**< See lavista_query_color_scheme(). */

  /** @brief Why the process of a page is gone. */
  typedef int32_t LavistaRendererDeathReason;
#define LAVISTA_RENDERER_DEATH_REASON_CRASHED 0
#define LAVISTA_RENDERER_DEATH_REASON_KILLED_BY_OOM 1 /**< It took too much memory. */
#define LAVISTA_RENDERER_DEATH_REASON_UNRESPONSIVE 2  /**< It hangs, and may still recover. */

  /** @brief A display, in pixels of the virtual desktop. */
  typedef struct LavistaDisplayInfo
  {
    int32_t index;
    int32_t width;
    int32_t height;
    int32_t x;
    int32_t y;
  } LavistaDisplayInfo;

  /** @brief Where the pointer is on the virtual desktop, and the display that it is over. */
  typedef struct LavistaCursorScreenPoint
  {
    int32_t x;
    int32_t y;
    LavistaDisplayInfo display;
  } LavistaCursorScreenPoint;

  /** @brief What the system prefers. */
  typedef struct LavistaColorScheme
  {
    bool dark;
    bool high_contrast;
  } LavistaColorScheme;

  /** @brief Whether this system can do it. False for numbers that the library does not know. */
  LAVISTA_API bool lavista_supports(LavistaCapability capability);

  /**
   * @brief Lists the displays.
   *
   * @param out_displays Room for `capacity` displays. NULL with 0 if you only want to know how many there are.
   * @param out_count How many there are, which can be more than fit.
   */
  LAVISTA_API LavistaStatus lavista_list_displays(LavistaDisplayInfo *out_displays, uint32_t capacity,
                                                  uint32_t *out_count, LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_cursor_screen_point(LavistaCursorScreenPoint *out_point, LavistaError **out_error);
  /** @brief Light and without high contrast if the system does not say. */
  LAVISTA_API LavistaColorScheme lavista_query_color_scheme(void);
  /** @brief The version of what shows the pages. Empty if it is unknown, and never NULL. */
  LAVISTA_API LavistaString *lavista_webview_version(void);

  /** @brief Shows a file or folder in the file manager, selected. */
  LAVISTA_API LavistaStatus lavista_reveal_path_in_file_manager(const char *path, LavistaError **out_error);
  /** @brief Opens an address or a file with the program that the system has for it. */
  LAVISTA_API LavistaStatus lavista_open_external_target(const char *target, LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_move_to_trash(const char *path, LavistaError **out_error);

  /* ---- Dialogs ----
   *
   * If the user cancels, the status is LAVISTA_STATUS_OK, and what you get is NULL. A filter is a group of extensions,
   * such as "png,jpg". Pass NULL with 0 for all files. */

  LAVISTA_API LavistaStatus lavista_open_file_dialog(const char *const *filters, uint32_t filter_count,
                                                     const char *default_path, LavistaString **out_path,
                                                     LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_open_files_dialog(const char *const *filters, uint32_t filter_count,
                                                      const char *default_path, LavistaStringList **out_paths,
                                                      LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_open_folder_dialog(const char *default_path, LavistaString **out_path,
                                                       LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_save_file_dialog(const char *const *filters, uint32_t filter_count,
                                                     const char *default_path, LavistaString **out_path,
                                                     LavistaError **out_error);

  /* ---- Windows ---- */

  /** @brief A window of the system with a web page in it. 0 never names one. */
  typedef uint64_t LavistaWindow;

  typedef struct LavistaWindowOptions
  {
    uint32_t struct_size;        /**< Set by the _init function. */
    const char *title;           /**< NULL for "LaVista App". */
    const char *spa_bundle_path; /**< The folder of the page, with its index.html. */
    const void *spa_bundle_pack; /**< Or a page packed by tools/lvpack.py. It must outlive the window. */
    size_t spa_bundle_pack_size;
    const char *spa_query;      /**< What follows the ? in the address of the page. Windows only. */
    const char *bootstrap_json; /**< A JSON object that the page gets when it asks for it. */
    const char *icon_path;      /**< A PNG or JPEG file. */
    const char *titlebar_theme; /**< NULL, "glass", "neon", "minimal" or "flat". */
    int32_t width;
    int32_t height;
    int32_t x; /**< -1 lets the system choose. */
    int32_t y;
    int32_t display_index; /**< -1 for the primary one. */
    bool is_start_maximized;
    bool is_start_hidden; /**< Until lavista_window_show(). */
  } LavistaWindowOptions;

  static inline LavistaWindowOptions lavista_window_options_init(void)
  {
    LavistaWindowOptions value;
    memset(&value, 0, sizeof(value));
    value.struct_size = (uint32_t) sizeof(value);
    value.width = 800;
    value.height = 600;
    value.x = value.y = value.display_index = -1;
    return value;
  }

  /** @brief Opens a window with a page and a title bar. `options` can be NULL. */
  LAVISTA_API LavistaStatus lavista_window_create(const LavistaWindowOptions *options, LavistaWindow *out_window,
                                                  LavistaError **out_error);

  /**
   * @brief Handles what has happened since the last call. False once the window is closed.
   *
   * while (lavista_window_update(window))
   *   lavista_window_wait_for_events(window, 100);
   */
  LAVISTA_API bool lavista_window_update(LavistaWindow window);
  /** @brief Sleeps until something happens, or the time is over. */
  LAVISTA_API void lavista_window_wait_for_events(LavistaWindow window, uint32_t timeout_ms);

  /** @brief Shows a window that was created with is_start_hidden, or was hidden. */
  LAVISTA_API LavistaStatus lavista_window_show(LavistaWindow window, LavistaError **out_error);
  /** @brief Hides the window. The page lives on. */
  LAVISTA_API LavistaStatus lavista_window_hide(LavistaWindow window, LavistaError **out_error);
  /** @brief Asks the window to close, as the user would. Go on with lavista_window_update() until it says false. */
  LAVISTA_API LavistaStatus lavista_window_request_close(LavistaWindow window, LavistaError **out_error);
  /** @brief Ends the window. Its number names nothing afterwards. */
  LAVISTA_API LavistaStatus lavista_window_destroy(LavistaWindow window, LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_minimize(LavistaWindow window, LavistaError **out_error);
  /** @brief Does nothing while fullscreen. */
  LAVISTA_API LavistaStatus lavista_window_maximize(LavistaWindow window, LavistaError **out_error);
  /** @brief Does nothing while fullscreen. */
  LAVISTA_API LavistaStatus lavista_window_unmaximize(LavistaWindow window, LavistaError **out_error);
  /** @brief Raises the window without taking the focus. */
  LAVISTA_API LavistaStatus lavista_window_move_to_top(LavistaWindow window, LavistaError **out_error);
  /** @brief Brings the window to the front, and gives its page the keyboard. */
  LAVISTA_API LavistaStatus lavista_window_focus(LavistaWindow window, LavistaError **out_error);
  /** @brief Gives the page the keyboard. */
  LAVISTA_API LavistaStatus lavista_window_focus_content(LavistaWindow window, LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_unbind_menu_button(LavistaWindow window, LavistaError **out_error);
  /** @brief Closing needs no answer anymore. */
  LAVISTA_API LavistaStatus lavista_window_unbind_before_close(LavistaWindow window, LavistaError **out_error);
  /** @brief Goes on with a close that a before-close callback has put off. */
  LAVISTA_API LavistaStatus lavista_window_confirm_close(LavistaWindow window, LavistaError **out_error);
  /** @brief Forgets a close that a before-close callback has put off. */
  LAVISTA_API LavistaStatus lavista_window_cancel_close(LavistaWindow window, LavistaError **out_error);
  /** @brief Gives such a close more time. Call it now and then while the user is asked something. */
  LAVISTA_API LavistaStatus lavista_window_extend_close(LavistaWindow window, LavistaError **out_error);

  /** @brief Also the text of the default title bar. */
  LAVISTA_API LavistaStatus lavista_window_set_title(LavistaWindow window, const char *title, LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_unbind_event(LavistaWindow window, const char *event,
                                                        LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_unbind_function(LavistaWindow window, const char *name,
                                                           LavistaError **out_error);
  /** @brief Runs JavaScript in the page, some time later. Unsupported in builds without LAVISTA_TEST_AFFORDANCES. */
  LAVISTA_API LavistaStatus lavista_window_eval_script(LavistaWindow window, const char *javascript,
                                                       LavistaError **out_error);

  /** @brief The size without the frame, in pixels. */
  LAVISTA_API LavistaStatus lavista_window_get_size(LavistaWindow window, int32_t *out_width, int32_t *out_height,
                                                    LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_set_size(LavistaWindow window, int32_t width, int32_t height,
                                                    LavistaError **out_error);
  /** @brief Where the top left corner is on the virtual desktop. */
  LAVISTA_API LavistaStatus lavista_window_get_position(LavistaWindow window, int32_t *out_x, int32_t *out_y,
                                                        LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_set_position(LavistaWindow window, int32_t x, int32_t y,
                                                        LavistaError **out_error);

  /** @brief Where a window is, or where it goes back to if it is maximized. Keep it to open the window there again. */
  typedef struct LavistaWindowPlacement
  {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    bool maximized;
  } LavistaWindowPlacement;

  LAVISTA_API LavistaStatus lavista_window_get_placement(LavistaWindow window, LavistaWindowPlacement *out_placement,
                                                         LavistaError **out_error);

  LAVISTA_API LavistaStatus lavista_window_get_title(LavistaWindow window, LavistaString **out_title,
                                                     LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_is_maximized(LavistaWindow window, bool *out_is_maximized,
                                                        LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_is_fullscreen(LavistaWindow window, bool *out_is_fullscreen,
                                                         LavistaError **out_error);
  LAVISTA_API LavistaStatus lavista_window_set_fullscreen(LavistaWindow window, bool is_fullscreen,
                                                          LavistaError **out_error);
  /** @brief False if the system does not say. */
  LAVISTA_API bool lavista_window_has_input_focus(LavistaWindow window);
  /** @brief The HWND on Windows. An error where there is none. */
  LAVISTA_API LavistaStatus lavista_window_get_native_handle(LavistaWindow window, uint64_t *out_handle,
                                                             LavistaError **out_error);

  /** @brief A part of the page that moves the window. Pixels count if they are not negative, percents otherwise. */
  typedef struct LavistaWindowDragStripOptions
  {
    uint32_t struct_size; /**< Set by the _init function. */
    float start_x_percentage;
    float start_y_percentage;
    float end_x_percentage;
    float end_y_percentage;
    int32_t start_x_px;
    int32_t start_y_px;
    int32_t end_x_px;
    int32_t end_y_px;
  } LavistaWindowDragStripOptions;

  static inline LavistaWindowDragStripOptions lavista_window_drag_strip_options_init(void)
  {
    LavistaWindowDragStripOptions value;
    memset(&value, 0, sizeof(value));
    value.struct_size = (uint32_t) sizeof(value);
    value.end_x_percentage = 100.0f;
    value.end_y_percentage = 5.0f;
    value.start_x_px = value.start_y_px = value.end_x_px = value.end_y_px = -1;
    return value;
  }

  /** @brief `options` can be NULL. */
  LAVISTA_API LavistaStatus lavista_window_set_drag_strip(LavistaWindow window,
                                                          const LavistaWindowDragStripOptions *options,
                                                          LavistaError **out_error);
  /** @brief Shows HTML as the title bar. NULL or "" removes it. */
  LAVISTA_API LavistaStatus lavista_window_set_titlebar(LavistaWindow window, const char *html, int32_t height_px,
                                                        LavistaError **out_error);
  /** @brief Colors as in CSS. NULL or "" keeps one as it is. */
  LAVISTA_API LavistaStatus lavista_window_set_titlebar_theme(LavistaWindow window, const char *background,
                                                              const char *foreground, const char *border,
                                                              LavistaError **out_error);

  /* ---- Between the program and the page ---- */

  /** @brief Takes the answer of a callback. It is only there during the call. */
  typedef struct LavistaReply LavistaReply;
  /** @brief Copies the text, which must be a complete JSON value. The last call counts. */
  LAVISTA_API void lavista_reply_set_json(LavistaReply *reply, const char *json);

  typedef void (*LavistaDestroyUserData)(void *user_data);
  typedef void (*LavistaCallback)(void *user_data);
  /** @brief The arguments of the call in JavaScript are a JSON array. */
  typedef void (*LavistaEventCallback)(void *user_data, LavistaText arguments);
  /** @brief As above. JavaScript gets the reply, or null if there is none. */
  typedef void (*LavistaFunctionCallback)(void *user_data, LavistaText arguments, LavistaReply *reply);

  /** @brief Calls the callback when the page calls window.<event>(...). */
  LAVISTA_API LavistaStatus lavista_window_bind_event(LavistaWindow window, const char *event,
                                                      LavistaEventCallback callback, void *user_data,
                                                      LavistaDestroyUserData destroy_user_data,
                                                      LavistaError **out_error);
  /** @brief The same, with a reply: window.<name>(...) gives a Promise. A name cannot be an event as well. */
  LAVISTA_API LavistaStatus lavista_window_bind_function(LavistaWindow window, const char *name,
                                                         LavistaFunctionCallback callback, void *user_data,
                                                         LavistaDestroyUserData destroy_user_data,
                                                         LavistaError **out_error);
  /** @brief For the menu button of the default title bar. */
  LAVISTA_API LavistaStatus lavista_window_bind_menu_button(LavistaWindow window, LavistaCallback callback,
                                                            void *user_data, LavistaDestroyUserData destroy_user_data,
                                                            LavistaError **out_error);
  /**
   * @brief Calls the callback when the user wants to close the window, which then stays open.
   *
   * It closes after lavista_window_confirm_close(), or if nothing is heard for a while.
   */
  LAVISTA_API LavistaStatus lavista_window_bind_before_close(LavistaWindow window, LavistaCallback callback,
                                                             void *user_data, LavistaDestroyUserData destroy_user_data,
                                                             LavistaError **out_error);

  /** @brief Sends a CustomEvent to the page. `detail_json` is a JSON value. NULL is null. */
  LAVISTA_API LavistaStatus lavista_window_dispatch_event(LavistaWindow window, const char *event_name,
                                                          const char *detail_json, LavistaError **out_error);
  /** @brief The same with any text. */
  LAVISTA_API LavistaStatus lavista_window_dispatch_event_text(LavistaWindow window, const char *event_name,
                                                               const char *detail_text, LavistaError **out_error);
  /** @brief Sends bytes to the page. See LAVISTA_CAPABILITY_BINARY_POST_TRANSPORT. */
  LAVISTA_API LavistaStatus lavista_window_post_binary_data(LavistaWindow window, const void *data, size_t size,
                                                            LavistaError **out_error);

  /* ---- For all windows ---- */

  typedef void (*LavistaWindowEventListener)(void *user_data, LavistaWindow window, LavistaWindowStateEventKind kind);
  typedef void (*LavistaRendererDeathListener)(void *user_data, LavistaWindow window,
                                               LavistaRendererDeathReason reason);
  /**
   * @brief Gets the paths of files that were dropped on a page, and replies with what the page may know of them.
   *
   * The page gets the reply as a `lavista-external-drop` event. Without one, it gets nothing. The paths are only there
   * during the call. `page_id` tells pages apart, also those without a window of their own.
   */
  typedef void (*LavistaFileDropResolver)(void *user_data, LavistaText page_id, uint32_t x, uint32_t y,
                                          const LavistaText *paths, uint32_t path_count, LavistaReply *reply);

  /* There is one of each, and NULL removes it. */
  LAVISTA_API void lavista_set_window_event_listener(LavistaWindowEventListener listener, void *user_data,
                                                     LavistaDestroyUserData destroy_user_data);
  LAVISTA_API void lavista_set_renderer_death_listener(LavistaRendererDeathListener listener, void *user_data,
                                                       LavistaDestroyUserData destroy_user_data);
  LAVISTA_API void lavista_set_file_drop_resolver(LavistaFileDropResolver resolver, void *user_data,
                                                  LavistaDestroyUserData destroy_user_data);

  /**
   * @brief Does as if files had been dropped, for tests. Unsupported in builds without LAVISTA_TEST_AFFORDANCES.
   *
   * @param out_payload What the page got. Can be NULL.
   */
  LAVISTA_API LavistaStatus lavista_window_inject_file_drop(LavistaWindow window, uint32_t x, uint32_t y,
                                                            const char *const *paths, uint32_t path_count,
                                                            LavistaString **out_payload, LavistaError **out_error);

  /* ---- JSON ----
   *
   * None of these gives NULL. */

  /** @brief The text in quotes. */
  LAVISTA_API LavistaString *lavista_json_escape_for_string_literal(const char *text);
  LAVISTA_API LavistaString *lavista_json_encode_strings(const char *const *items, uint32_t count);
  LAVISTA_API LavistaString *lavista_json_encode_ints(const int32_t *items, uint32_t count);
  /** @brief Infinity and NaN become null. */
  LAVISTA_API LavistaString *lavista_json_encode_floats(const float *items, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif
