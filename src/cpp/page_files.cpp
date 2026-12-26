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
 * @file page_files.cpp
 * @brief Reads icons and pages from files, and shows a page through a temporary file.
 */

module;

#include <auxid/macros.hpp>

#include <chrono>
#include <filesystem>
#include <limits>
#include <new> // See file_dialogs.cpp.
#include <system_error>
#include <utility>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_SIMD  // The SIMD code needs more stack than Auxid permits, and this only reads icons.
#define STBI_NO_STDIO // Auxid reads the file, which also works for names that are not ASCII on Windows.
#define STBIDEF static
#include <stb_image.h>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

module lavista.internal;

AU_PROFILE(trusted, "calls the webview and the image decoder, which are C libraries, with handles that the platform code "
                    "owns. What the pages say is in page_html.cpp");

namespace lavista::_internal
{
  namespace
  {
    auto file_url_of_path(const filesystem::Path &path) -> String
    {
      std::error_code ec;
      const filesystem::Path absolute = filesystem::fs::absolute(path, ec);
      return file_url_of(utf8_of(ec ? path : absolute));
    }

    // The window deletes the file when it is destroyed. A caller without a window gets the path, to do the same.
    auto show_through_temp_file(Window window, webview_t w, StringView prefix, StringView html, StringView query,
                                const char *context, filesystem::Path *out_temp_path) -> Result<void>
    {
      const auto tick = static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
      const filesystem::Path temp_html =
          AU_TRY(filesystem::temp_directory_path()) / filesystem::make_path(String::format("{}{}.html", prefix, tick));

      std::error_code ec;
      if (auto written = filesystem::write_file(temp_html, html); written.is_err())
      {
        filesystem::fs::remove(temp_html, ec); // Half a page, if the disk is full.
        return written;
      }

      const String url = file_url_of_path(temp_html) + query;
      auto shown = webview_error_to_result(webview_navigate(w, url.c_str()), context);
      if (shown.is_err())
      {
        filesystem::fs::remove(temp_html, ec);
        return shown;
      }
      if (is_open(window))
      {
        window_ptr(window)->temp_files.push_back(temp_html);
      }
      if (out_temp_path != nullptr)
      {
        *out_temp_path = temp_html;
      }
      return {};
    }
  } // namespace

  auto utf8_of(const filesystem::Path &path) -> String
  {
    String out;
    for (const auto c : path.generic_u8string())
    {
      out.push_back(static_cast<char>(c));
    }
    return out;
  }

  auto build_default_titlebar_html(const TitlebarLook &look, const String &icon_path) -> Result<String>
  {
    const String icon = AU_TRY(filesystem::read_file(StringView(icon_path)));
    if (icon.empty())
    {
      return fail(Status::ParseError, "The icon for the title bar is empty: {}", icon_path);
    }
    return titlebar_html(look, icon, image_mime_of(icon_path));
  }

  auto load_inline_html_into_webview(Window window, webview_t w, const String &html_document,
                                     filesystem::Path *out_temp_path) -> Result<void>
  {
    return show_through_temp_file(window, w, "lavista-html-", html_document, "", "webview_navigate(inline html)",
                                  out_temp_path);
  }

  auto load_image_rgba_from_file(const String &path) -> Result<RgbaImage>
  {
    const String file = AU_TRY(filesystem::read_file(StringView(path)));
    if (file.size() > static_cast<usize>(std::numeric_limits<int>::max()))
    {
      return fail(Status::LimitExceeded, "The window icon '{}' is too large", path);
    }
    int width = 0;
    int height = 0;
    stbi_uc *const pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc *>(file.data()),
                                                  static_cast<int>(file.size()), &width, &height, nullptr, 4);
    if (pixels == nullptr)
    {
      const char *const why = stbi_failure_reason();
      return fail(Status::ParseError, "Failed to decode window icon '{}': {}", path, why != nullptr ? why : "unknown error");
    }
    RgbaImage out;
    out.width = width;
    out.height = height;
    // The decoder refuses images whose size in bytes does not fit an int.
    out.pixels = Vec<u8>(pixels, pixels + static_cast<usize>(width) * static_cast<usize>(height) * 4);
    stbi_image_free(pixels);
    return out;
  }
} // namespace lavista::_internal

namespace lavista::utils
{
  auto load_spa_bundle_file_scheme(Window window, webview_t w, const filesystem::Path &index_html,
                                   const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    const String html = AU_TRY(filesystem::read_file(index_html));
    const String page = _internal::rewrite_spa_html(html, _internal::file_url_of_path(bundle_dir_abs));
    const bool needs_mark = !spa_query.empty() && !spa_query.starts_with("?");
    return _internal::show_through_temp_file(window, w, "lavista-spa-", page,
                                             needs_mark ? String("?") + spa_query : spa_query,
                                             "webview_navigate(spa bundle)", nullptr);
  }
} // namespace lavista::utils
