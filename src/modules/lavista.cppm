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
 * @file lavista.cppm
 * @brief LaVista public module interface.
 *
 * Import with `import lavista;` to access namespace `LaVista` and re-exported LibAuxid types from `au`.
 * Use `<auxid/macros.hpp>` for `AU_TRY_*` helpers.
 */

module;

#include <auxid/macros.hpp>

#include <functional>
#include <string>
#include <vector>

export module lavista;

export import auxid;
export import lavista.definitions;

AU_PROFILE(strict);

export namespace lavista
{
  using namespace au;

  /**
   * @brief Opens a native file picker for a single file.
   *
   * @param filters Groups of extensions, such as `"png,jpg"`; may be empty. An extension with a character that no
   *   file name can have is an error.
   * @param default_path Initial directory or file path shown in the dialog.
   * @return Selected path on success, empty `Option` if the user cancelled, or an error (see NFD message in result).
   */
  auto open_file_dialog(Span<const StringView> filters, StringView default_path = "")
      -> Result<Option<String>>;

  /**
   * @brief Opens a native file picker allowing multiple files.
   *
   * @param filters Groups of extensions, such as `"png,jpg"`; may be empty. An extension with a character that no
   *   file name can have is an error.
   * @param default_path Initial directory shown in the dialog.
   * @return Selected paths on success, empty `Option` if cancelled, or an error.
   */
  auto open_files_dialog(Span<const StringView> filters, StringView default_path = "")
      -> Result<Option<Vec<String>>>;

  /**
   * @brief Opens a native folder picker.
   *
   * @param default_path Initial directory shown in the dialog.
   * @return Selected folder path on success, empty `Option` if cancelled, or an error.
   */
  auto open_folder_dialog(StringView default_path = "") -> Result<Option<String>>;

  /**
   * @brief Opens a native save-file dialog.
   *
   * @param filters Groups of extensions, such as `"png,jpg"`; may be empty. An extension with a character that no
   *   file name can have is an error.
   * @param default_path Initial directory or suggested file path.
   * @return Chosen save path on success, empty `Option` if cancelled, or an error.
   */
  auto save_file_dialog(Span<const StringView> filters, StringView default_path = "")
      -> Result<Option<String>>;

  /**
   * @brief Queries connected displays.
   *
   * @return A vector of `DisplayInfo` entries with index, size, and position.
   */
  auto list_displays() -> Result<Vec<DisplayInfo>>;

  /**
   * @brief Current pointer position on the virtual desktop, with its display.
   *
   * Answers the question a web page cannot answer for itself on every platform:
   * where the pointer actually is in screen space. Fails on platforms with no
   * implementation, so callers keep whatever fallback they had.
   */
  auto cursor_screen_point() -> Result<CursorScreenPoint>;

  /**
   * @brief The installed renderer-runtime version string (WebView2 on Windows).
   *
   * A static query that needs no window/webview instance; used by the host to
   * populate `renderer.engineVersion` in the bootstrap payload. Empty string on
   * failure or where the platform has no queryable runtime version.
   */
  auto webview_version() -> String;

  /**
   * @brief The OS colour-scheme preference: light/dark plus the high-contrast flag.
   *
   * The portable answer to the one question the host's `ColorSchemeChanged` listener needs
   * off Windows, replacing the `#if _WIN32` registry read the host used to carry. On each
   * platform the query reads the very source that platform's `ColorSchemeChanged` raise site
   * watches (win64 the theme registry, linux the `org.freedesktop.appearance` settings portal,
   * macOS `NSApp.effectiveAppearance`), so the value re-read for an event agrees with the
   * event. Never fails: an unreachable preference source yields the safe "light, no high
   * contrast" default. `supports(OsColorSchemeEvents)` says whether the matching event fires.
   */
  auto query_color_scheme() -> ColorScheme;

  /**
   * @brief Reveal a path in the desktop file manager with the item selected.
   *
   * Explorer `/select` on win64,
   * Finder `open -R` on macOS, the `org.freedesktop.FileManager1` D-Bus interface on linux.
   * Runs in the process that owns the window, so the spawned window wins the foreground race. Best-effort: fails with an honest message where no
   * file manager answers, never a silent success.
   */
  auto reveal_path_in_file_manager(StringView path) -> Result<void>;

  /**
   * @brief Open a URL / file with its OS default handler, from the foreground host.
   *
   * `ShellExecuteW` on win64, `open` on macOS,
   * `xdg-open` on linux. Runs in-process for the same foreground reason as
   * `reveal_path_in_file_manager`. Fails with an honest message where no handler is available.
   */
  auto open_external_target(StringView target) -> Result<void>;

  /**
   * @brief Move a file/folder to the OS trash (undo-able), from the foreground host.
   *
   * Recycle Bin via
   * `SHFileOperationW(FO_DELETE | FOF_ALLOWUNDO)` on win64, `-[NSFileManager trashItemAtURL:]`
   * on macOS, `gio trash` on linux. The one member of the family whose result the caller
   * reports back, so it is synchronous; fails honestly where the trash operation is refused.
   */
  auto move_to_trash(StringView path) -> Result<void>;

  /**
   * @brief Whether this build/platform supports a given capability.
   *
   * The one query the host should ask instead of `#if _WIN32`. Answers are honest about
   * the current seam: a capability that is a documented no-op or a loud failure on this
   * platform returns `false` (e.g. `BinaryPostTransport` on macOS, `PerWindowFrameTheme`
   * on Linux). Compile-time per platform except `WindowRaise` on Linux, which reads the
   * live display backend. See `docs/CONTRACT.md` for the per-capability contract and rationale.
   *
   * @param capability The capability to query.
   * @return True iff a real implementation exists and behaves on this platform/session.
   */
  auto supports(Capability capability) -> bool;

  /**
   * @brief Escapes text as a JSON string literal.
   *
   * Returns `raw` wrapped in double quotes with standard JSON escaping, suitable for embedding in JSON payloads
   * or JavaScript source text.
   *
   * @param raw UTF-8 input text.
   * @return JSON string literal.
   */
  auto json_escape_for_string_literal(StringView raw) -> String;

  /**
   * @brief Serializes strings as a JSON array.
   *
   * Each element is escaped via `json_escape_for_string_literal`, e.g. `["a","b"]`.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(Span<const String> items) -> String;

  /**
   * @brief Serializes integers as a JSON array of numbers.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(Span<const i32> items) -> String;

  /**
   * @brief Serializes floats as a JSON array of numbers.
   *
   * Non-finite values encode as `null`.
   *
   * @param items Elements to encode.
   * @return JSON array string.
   */
  auto json_encode_array(Span<const f32> items) -> String;
} // namespace lavista
