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
 * @file internal.cpp
 * @brief Display query and JSON helper implementations for the `lavista` module.
 */

module;

#include <auxid/macros.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>

module lavista;

import lavista.internal;

namespace LaVista
{
  auto get_displays() -> Result<Vec<DisplayInfo>>
  {
    return _internal::platform_get_displays();
  }

  auto cursor_screen_point() -> Result<CursorScreenPoint>
  {
    return _internal::platform_cursor_screen_point();
  }

  auto webview_runtime_version() -> String
  {
    return _internal::platform_webview_runtime_version();
  }

  auto query_color_scheme() -> ColorScheme
  {
    return _internal::platform_query_color_scheme();
  }

  auto reveal_path_in_file_manager(const String &path) -> Result<void>
  {
    return _internal::platform_reveal_path_in_file_manager(path);
  }

  auto open_external_target(const String &target) -> Result<void>
  {
    return _internal::platform_open_external_target(target);
  }

  auto move_to_trash(const String &path) -> Result<void>
  {
    return _internal::platform_move_to_trash(path);
  }

  auto supports(Capability capability) -> bool
  {
    return _internal::platform_supports(capability);
  }

  auto json_escape_for_string_literal(StringView raw) -> String
  {
    String out;
    out.reserve(raw.size() + 2);
    out.push_back('"');
    for (const unsigned char c : raw)
    {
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

  auto json_encode_array(const Vec<String> &items) -> String
  {
    String s;
    s.push_back('[');
    for (usize i = 0; i < items.size(); ++i)
    {
      if (i != 0)
      {
        s.push_back(',');
      }
      s += json_escape_for_string_literal(StringView(items[i].c_str(), items[i].size()));
    }
    s.push_back(']');
    return s;
  }

  auto json_encode_array(const Vec<i32> &items) -> String
  {
    String s;
    s.push_back('[');
    for (usize i = 0; i < items.size(); ++i)
    {
      if (i != 0)
      {
        s.push_back(',');
      }
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%d", items[i]);
      s += buf;
    }
    s.push_back(']');
    return s;
  }

  auto json_encode_array(const Vec<f32> &items) -> String
  {
    String s;
    s.push_back('[');
    for (usize i = 0; i < items.size(); ++i)
    {
      if (i != 0)
      {
        s.push_back(',');
      }
      const f32 v = items[i];
      if (!std::isfinite(static_cast<double>(v)))
      {
        s += "null";
      }
      else
      {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(v));
        s += buf;
      }
    }
    s.push_back(']');
    return s;
  }
} // namespace LaVista
