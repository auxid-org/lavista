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
 * @file page_server.cpp
 * @brief What the local web server for a page (macOS) reads from a request and answers. The sockets are elsewhere.
 */

module;

#include <auxid/macros.hpp>

#include <array>
#include <new> // See file_dialogs.cpp.
#include <utility>

module lavista.internal;

AU_PROFILE(strict);

namespace lavista::_internal
{
  namespace
  {
    // The value of a header, without the spaces around it. Nothing if it is missing or there more than once.
    auto header_value(StringView head, StringView name) -> Option<String>
    {
      Option<String> found;
      usize at = head.find("\r\n");
      while (at != StringView::npos)
      {
        const StringView rest = head.substr(at + 2);
        const usize end = rest.find("\r\n");
        const StringView line = rest.substr(0, end);
        const usize colon = line.find(':');
        if (colon == name.size() && ascii::starts_with_ignore_case(line, name))
        {
          if (found.has_value())
          {
            return {};
          }
          found = String(line.substr(colon + 1).trim());
        }
        at = end == StringView::npos ? end : at + 2 + end;
      }
      return found;
    }
  } // namespace

  auto parse_page_request(StringView head, StringView host) -> PageRequest
  {
    const StringView line = head.substr(0, head.find("\r\n"));
    const usize method_end = line.find(' ');
    const usize target_end = method_end == StringView::npos ? method_end : line.find(' ', method_end + 1);
    if (target_end == StringView::npos || !line.substr(target_end + 1).starts_with("HTTP/1."))
    {
      return PageRequest{.status = 400};
    }
    const StringView method = line.substr(0, method_end);
    if (method != "GET" && method != "HEAD")
    {
      return PageRequest{.status = 405};
    }
    // A website can let its own name point to this computer. Its requests have that name here.
    const Option<String> asked_host = header_value(head, "host");
    if (!asked_host.has_value() || *asked_host != host)
    {
      return PageRequest{.status = 403};
    }

    StringView target = line.substr(method_end + 1, target_end - method_end - 1);
    target = target.substr(0, target.find('?'));
    target = target.substr(0, target.find('#'));
    const String decoded = percent_decode(target);
    if (decoded.find('\0') != String::npos)
    {
      return PageRequest{.status = 400};
    }
    StringView path = decoded;
    while (path.starts_with("/"))
    {
      path = path.substr(1);
    }
    return PageRequest{
        .status = 200, .head_only = method == "HEAD", .path = String(path.empty() ? StringView("index.html") : path)};
  }

  auto page_response_head(u16 status, StringView content_type, u64 content_length) -> String
  {
    StringView reason = "Internal Server Error";
    switch (status)
    {
    case 200:
      reason = "OK";
      break;
    case 400:
      reason = "Bad Request";
      break;
    case 403:
      reason = "Forbidden";
      break;
    case 404:
      reason = "Not Found";
      break;
    case 405:
      reason = "Method Not Allowed";
      break;
    default:
      break;
    }
    return String::format("HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n"
                          "Cache-Control: no-cache\r\nConnection: close\r\n\r\n",
                          status, reason, content_type, content_length);
  }

  auto content_type_of(StringView path) -> StringView AU_IN(static)
  {
    struct Kind
    {
      StringView AU_IN(static) extension;
      StringView AU_IN(static) type;
    };
    constexpr std::array<Kind, 15> KINDS{{{".html", "text/html; charset=utf-8"},
                                          {".js", "text/javascript; charset=utf-8"},
                                          {".mjs", "text/javascript; charset=utf-8"},
                                          {".css", "text/css; charset=utf-8"},
                                          {".json", "application/json; charset=utf-8"},
                                          {".svg", "image/svg+xml"},
                                          {".png", "image/png"},
                                          {".jpg", "image/jpeg"},
                                          {".jpeg", "image/jpeg"},
                                          {".gif", "image/gif"},
                                          {".webp", "image/webp"},
                                          {".woff", "font/woff"},
                                          {".woff2", "font/woff2"},
                                          {".ttf", "font/ttf"},
                                          {".wasm", "application/wasm"}}};
    for (const Kind &kind : KINDS)
    {
      if (ascii::ends_with_ignore_case(path, kind.extension))
      {
        return kind.type;
      }
    }
    return "application/octet-stream";
  }
} // namespace lavista::_internal
