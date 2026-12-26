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

#include <auxid/macros.hpp>

import auxid;
import auxid.test;
import lavista.internal;

AU_PROFILE(strict);

using namespace au;

namespace
{
  namespace li = lavista::_internal;

  struct PageServerBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override { return "page_server"; }

    auto declare_tests() -> void override
    {
      add_test("paths", [this] { return paths(); });
      add_test("hosts", [this] { return hosts(); });
      add_test("bad_requests", [this] { return bad_requests(); });
      add_test("responses", [this] { return responses(); });
    }

    static auto ask(StringView target, StringView headers = "\r\nHost: 127.0.0.1:5000") -> li::PageRequest
    {
      return li::parse_page_request(String("GET ") + target + " HTTP/1.1" + headers, "127.0.0.1:5000");
    }

    auto paths() -> bool
    {
      return check_eq(ask("/").path, String("index.html"), "root") &&
             check_eq(ask("/a/b.js?x=1#y").path, String("a/b.js"), "query and fragment") &&
             check_eq(ask("///etc/x").path, String("etc/x"), "never absolute") &&
             check_eq(ask("/%2Fetc/x").path, String("etc/x"), "an encoded slash") &&
             check_eq(ask("/a%20b%3Fc").path, String("a b?c"), "decoded") && check(!ask("/").head_only, "GET") &&
             check(li::parse_page_request("HEAD / HTTP/1.1\r\nhost:h", "h").head_only, "HEAD");
    }

    auto hosts() -> bool
    {
      return check_eq(ask("/").status, u16{200}, "its own name") &&
             check_eq(ask("/", "\r\nhost:127.0.0.1:5000 ").status, u16{200}, "any case and spaces") &&
             check_eq(ask("/", "\r\nHost: evil.example:5000").status, u16{403}, "another name") &&
             check_eq(ask("/", "\r\nHost: 127.0.0.1:5001").status, u16{403}, "another port") &&
             check_eq(ask("/", "\r\nX-Host: 127.0.0.1:5000").status, u16{403}, "another header") &&
             check_eq(ask("/", "").status, u16{403}, "none") &&
             check_eq(ask("/", "\r\nHost: 127.0.0.1:5000\r\nHost: evil.example").status, u16{403}, "two");
    }

    auto bad_requests() -> bool
    {
      return check_eq(li::parse_page_request("", "h").status, u16{400}, "nothing") &&
             check_eq(li::parse_page_request("GET /", "h").status, u16{400}, "no version") &&
             check_eq(li::parse_page_request("GET\r\nHost: h x HTTP/1.1", "h").status, u16{400}, "spaces in the next line") &&
             check_eq(li::parse_page_request("POST / HTTP/1.1\r\nHost: h", "h").status, u16{405}, "POST") &&
             check_eq(ask("/a%00b").status, u16{400}, "a zero in the path");
    }

    auto responses() -> bool
    {
      return check_eq(li::page_response_head(404, "text/plain", 4),
                      String("HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 4\r\n"
                             "Cache-Control: no-cache\r\nConnection: close\r\n\r\n"),
                      "head") &&
             check_eq(li::content_type_of("a/B.JS"), StringView("text/javascript; charset=utf-8"), "upper case") &&
             check_eq(li::content_type_of("a.wasm"), StringView("application/wasm"), "WebAssembly") &&
             check_eq(li::content_type_of("js"), StringView("application/octet-stream"), "no extension");
    }
  };

  // SAFETY: only adds to a list that is made when it is first used, so the order of globals does not matter.
  AU_UNSAFE const test::AutoRegister<PageServerBlock> _registered;
} // namespace
