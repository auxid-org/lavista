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
 * @file lavista.definitions.cppm
 * @brief Shared LaVista types and option structs.
 *
 * Re-exported by `import lavista`. Types live in namespace `LaVista` and use LibAuxid aliases from `au`.
 */

module;

#include <format>
#include <string_view>

export module lavista.definitions;

export import auxid;

// Auxid 0.7's au::Error has no std::formatter, and LaVista formats errors with
// "{}" throughout. Format one the way Error::describe() renders it.
// TODO: move upstream into LibAuxid, next to Error.
template<> struct std::formatter<au::Error, char> : std::formatter<std::string_view, char>
{
  auto format(const au::Error &error, std::format_context &ctx) const
  {
    const auto text = error.describe();
    return std::formatter<std::string_view, char>::format(std::string_view(text.data(), text.size()), ctx);
  }
};

export namespace LaVista
{
  using namespace au;

  /** @brief Opaque native window handle. */
  using Window = void *;

  /** @brief Metadata for a connected display. */
  struct DisplayInfo
  {
    i32 index{-1};  ///< Zero-based display index.
    i32 width{-1};  ///< Pixel width of the display.
    i32 height{-1}; ///< Pixel height of the display.
    i32 x{-1};      ///< X coordinate of the display origin (virtual desktop space).
    i32 y{-1};      ///< Y coordinate of the display origin (virtual desktop space).
  };

  /**
   * @brief Where the pointer is on the virtual desktop, and the display it is over.
   *
   * The workbench decides whether a drag was released OUTSIDE its window -- the
   * gesture that tears an editor out into a floating window -- and where to place
   * that window. It cannot do either from DOM coordinates: WebKit reports
   * `window.screenX/screenY` as 0 and a DragEvent's `screenX/screenY` relative to
   * the window, so "outside" is computed in the wrong space and a maximized window
   * can never satisfy it. Only the host knows the real answer.
   */
  struct CursorScreenPoint
  {
    i32 x{0};              ///< Pointer X in virtual-desktop coordinates.
    i32 y{0};              ///< Pointer Y in virtual-desktop coordinates.
    DisplayInfo display{}; ///< The display containing the pointer.
  };

  /**
   * @brief The OS colour-scheme preference: light/dark plus the high-contrast flag.
   *
   * The exact pair the host's `ColorSchemeChanged` listener forwards to the SPA (`dark`,
   * `high_contrast`). Answered by `query_color_scheme()`; on every platform the query reads
   * the same OS source the `ColorSchemeChanged` event watches, so the value the host re-reads
   * when an event fires always agrees with the event that woke it (win64 registry
   * `AppsUseLightTheme` + `SPI_GETHIGHCONTRAST`; linux the `org.freedesktop.appearance`
   * settings portal; macOS `NSApp.effectiveAppearance` +
   * `accessibilityDisplayShouldIncreaseContrast`). Both fields default to the safe
   * "light, no high contrast" answer — what every platform returns when its preference
   * source is unreachable, so the query never fails.
   */
  struct ColorScheme
  {
    bool dark{false};          ///< OS prefers a dark application colour scheme.
    bool high_contrast{false}; ///< OS high-contrast accessibility mode is active.
  };

  /**
   * @brief A non-owning view of an embedded SPA bundle image (a `.lvpack`).
   *
   * Produced at build time by `tools/lvpack.py` and embedded into the executable
   * via the `lavista_embed_bundle` CMake helper; obtain one at runtime with
   * `load_embedded_bundle()`. The bytes must outlive every window created with
   * it — for the RCDATA/embedded path that is the module lifetime, so a value
   * from `load_embedded_bundle()` is always safe to pass to `create_window`.
   */
  struct BundlePackView
  {
    const u8 *data{nullptr};  ///< Pointer to the pack image (not owned).
    usize size{0};            ///< Image size in bytes.

    [[nodiscard]] auto valid() const -> bool { return data != nullptr && size > 0; }
  };

  /** @brief Options passed to `create_window`. */
  struct WindowCreateOptions
  {
    String title{"LaVista App"};   ///< Initial window title and default title-bar label.
    String spa_bundle_path{""};    ///< Path to the SPA build directory (e.g. Astro/Vite `dist/`).
    BundlePackView spa_bundle_pack{}; ///< Embedded SPA bundle. When `valid()`, it is served in place
                                   ///< of `spa_bundle_path` (which then need not exist) — the app ships
                                   ///< with no loose SPA files. `spa_query` semantics are unchanged.
                                   ///< Get one from `load_embedded_bundle()`. Windows + Linux (lavista-app
                                   ///< scheme); the fallback inline-HTML loader does not support packs.
    String spa_query{""};          ///< Optional query string (without leading '?') appended to the SPA entry URL,
                                   ///< e.g. "folder=c%3A%5Cwork". Lets the host pass startup parameters to the SPA
                                   ///< via `location.search`. Windows (WebView2 virtual-host URL) only; ignored by
                                   ///< loaders that inline the SPA HTML (linux/fallback), which have no URL.
    String bootstrap_json{""};     ///< Host bootstrap payload (a complete JSON object) returned verbatim by the
                                   ///< `LaVista_Handshake` binding, JSON-string-escaped so the SPA receives it as a
                                   ///< string to validate. The SPA treats a missing/empty handshake result as fatal —
                                   ///< the mandatory host contract (Axiom S2). Empty here yields an empty handshake
                                   ///< result, which the SPA surfaces as a bootstrap error rather than booting.
    String icon_path{""};          ///< Path to a PNG/JPEG icon (required on supported platforms).
    String titlebar_theme{""};     ///< Default title-bar theme: "" (built-in default), "glass", "neon", "minimal", or "flat".

    i32 width{800};   ///< Initial client width in pixels.
    i32 height{600};  ///< Initial client height in pixels.
    i32 x{-1};        ///< Initial X position; `-1` lets the platform choose.
    i32 y{-1};        ///< Initial Y position; `-1` lets the platform choose.

    bool start_maximized{false}; ///< Create the window already maximized; `width/height/x/y` are then the
                                 ///< restore ("normal") bounds it un-maximizes to. Avoids a normal-then-maximize flash.
    bool start_hidden{false};    ///< Create without presenting the native window. Call `show_window` once its
                                 ///< initial content is ready to avoid exposing a partially loaded frame.

    i32 display_index{-1}; ///< Target display index from `get_displays`; `-1` uses the primary display.
  };

  /**
   * @brief A window's placement: its restore ("normal") bounds plus whether it is maximized.
   *
   * Mirrors Win32 `WINDOWPLACEMENT` semantics — `x/y/width/height` are the bounds the window
   * occupies (or restores to, when `maximized`), captured atomically so maximize state and
   * normal bounds stay consistent. Feed straight back into `WindowCreateOptions` to reopen a
   * window where it was.
   */
  struct WindowPlacement
  {
    i32 x{0};
    i32 y{0};
    i32 width{800};
    i32 height{600};
    bool maximized{false};
  };

  /**
   * @brief Drag-to-move region over the SPA content webview.
   *
   * Specify either percentage bounds (`start_*_percentage` / `end_*_percentage`) or pixel bounds
   * (`start_*_px` / `end_*_px`). Pixel values take precedence when non-negative.
   */
  struct WindowDragStripOptions
  {
    f32 start_x_percentage{0.0f};   ///< Left edge of the drag strip as a percentage of client width.
    f32 start_y_percentage{0.0f};   ///< Top edge as a percentage of client height.
    f32 end_x_percentage{100.0f};   ///< Right edge as a percentage of client width.
    f32 end_y_percentage{5.0f};     ///< Bottom edge as a percentage of client height.

    i32 start_x_px{-1}; ///< Left edge in pixels; used when >= 0.
    i32 start_y_px{-1}; ///< Top edge in pixels; used when >= 0.
    i32 end_x_px{-1};   ///< Right edge in pixels; used when >= 0.
    i32 end_y_px{-1};   ///< Bottom edge in pixels; used when >= 0.
  };

  /**
   * @brief A platform capability the embedder can query instead of branching on OS.
   *
   * The `platform_*` seam does not offer bit-identical behaviour on every OS: WebKit is
   * not Chromium, Wayland refuses unsolicited raises, and some transports have no peer on
   * a given toolkit. Rather than have the host re-derive those facts from `#if _WIN32`,
   * `LaVista::supports(Capability)` answers them uniformly, so consumer code branches on
   * *capability*, not *platform*. Most values are a compile-time fact of the target;
   * `WindowRaise` (and `InputFocusQuery` under Wayland) are resolved from the live display
   * backend at runtime. The values reflect what the seam actually does today, not an
   * aspiration — see `docs/CONTRACT.md` for the per-capability rationale.
   */
  enum class Capability : u8
  {
    FileDragOut,         ///< Drag files OUT of the app to the desktop/Explorer (host drag source or staged pasteboard).
    BinaryPostTransport, ///< `post_binary_data` delivers raw bytes to the SPA (WebView2 shared buffer / custom URI scheme).
    PerWindowFrameTheme, ///< Theme the native window frame per-window (light/dark + border colour), not app-wide.
    OsColorSchemeEvents, ///< Raise `ColorSchemeChanged` when the OS light/dark or high-contrast preference changes.
    OsResumeEvents,      ///< Raise `Resumed` when the system wakes from suspend.
    WindowRaise,         ///< `move_window_top` actually raises the window (compositor may decline on Wayland).
    EmbeddedBundle,      ///< Serve the SPA from a bundle embedded in the executable (`load_embedded_bundle`).
    InputFocusQuery,     ///< `window_has_input_focus` returns a real answer (never a fabricated one).
  };
} // namespace LaVista
