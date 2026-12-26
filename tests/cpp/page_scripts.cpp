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

#include <initializer_list>

import auxid;
import auxid.test;
import lavista.definitions;
import lavista.internal;

AU_PROFILE(strict);

using namespace au;

namespace
{
  namespace li = lavista::_internal;

  struct PageScriptsBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override { return "page_scripts"; }

    auto declare_tests() -> void override
    {
      add_test("colors", [this] { return colors(); });
      add_test("arguments", [this] { return arguments(); });
      add_test("secrets", [this] { return secrets(); });
      add_test("what_is_no_secret", [this] { return what_is_no_secret(); });
      add_test("long_messages", [this] { return long_messages(); });
      add_test("console_lines", [this] { return console_lines(); });
      add_test("scripts", [this] { return scripts(); });
      add_test("titlebar_pages", [this] { return titlebar_pages(); });
    }

    auto color_is(StringView css, u32 rgb) -> bool
    {
      const Option<u32> color = li::parse_css_color(css);
      return check(color.has_value(), "is a color") && check_eq(*color, rgb, "the color");
    }

    auto colors() -> bool
    {
      for (const StringView bad :
           {StringView(""), StringView("#"), StringView("#12"), StringView("#xyz"), StringView("red"),
            StringView("rgb"), StringView("rgb("), StringView("rgb(1,2)"), StringView("hsl(210, 50, 50)")})
      {
        if (!check(!li::parse_css_color(bad).has_value(), "not a color"))
        {
          return false;
        }
      }
      return color_is("#abc", 0xAABBCC) && color_is(" #1e2F3a", 0x1E2F3A) && color_is("#1e2f3a80", 0x1E2F3A) &&
             color_is("rgb(1, 2, 3)", 0x010203) && color_is("rgba(255,0,16,0.5)", 0xFF0010) &&
             color_is("rgb(99999999999999999999, 0, 0)", 0xFF0000) && check(li::is_dark_color(0x181818), "dark") &&
             check_not(li::is_dark_color(0xFFFFFF), "light");
    }

    auto arguments() -> bool
    {
      return check_eq(li::first_string_argument("[\"a%20b%0Ac\"]"), String("a b\nc"), "decoded") &&
             check_eq(li::first_string_argument("[\"a\",\"b\"]"), String("a"), "only the first") &&
             check_eq(li::first_string_argument("[]"), String(""), "none") &&
             check_eq(li::first_string_argument("[\"abc"), String("abc"), "no end") &&
             check_eq(li::percent_decode("100%"), String("100%"), "% at the end") &&
             check_eq(li::percent_decode("%4"), String("%4"), "one digit") &&
             check_eq(li::percent_decode("%zz%41"), String("%zzA"), "not hexadecimal") &&
             check_eq(li::percent_decode("%C3%A4"), String("\xc3\xa4"), "UTF-8");
    }

    auto secrets() -> bool
    {
      struct Case
      {
        StringView AU_IN(static) in;
        StringView AU_IN(static) out;
      };
      const Case cases[] = {
          {"token=abc next", "token=<REDACTED> next"},
          {"a&API_KEY=abc&b=1", "a&API_KEY=<REDACTED>&b=1"},
          {"X-Api-Key: abc", "X-Api-Key: <REDACTED>"},
          {"{\"password\": \"a b,c\", \"n\": 1}", "{\"password\": \"<REDACTED>\", \"n\": 1}"},
          {"{\"password\":\"a\\\"b\"}x", "{\"password\":\"<REDACTED>\"}x"},
          {"{\"password\":\"a\\\\\"}x", "{\"password\":\"<REDACTED>\"}x"},
          {"\"{\\\"token\\\":\\\"abc\\\",\\\"n\\\":1}\"", "\"{\\\"token\\\":\\\"<REDACTED>\\\",\\\"n\\\":1}\""},
          {"token: Bearer abc next", "token: <REDACTED> next"},
          {"Authorization: Bearer abc\nnext", "Authorization: <REDACTED>\nnext"},
          {"Authorization: token abc", "Authorization: <REDACTED>"},
          {"authorization: Digest user=\"x\", response=\"y\"", "authorization: <REDACTED>"},
          {"secret='abc", "secret='<REDACTED>"},
          {"token=", "token=<REDACTED>"},
          {"token=a token=b", "token=<REDACTED> token=<REDACTED>"},
      };
      for (const Case &one : cases)
      {
        if (!check_eq(li::redact_secrets(one.in), String(one.out), "redacted"))
        {
          return false;
        }
      }
      return true;
    }

    auto what_is_no_secret() -> bool
    {
      for (const StringView same :
           {StringView(""), StringView("plain text"), StringView("key=value"), StringView("the token is gone"),
            StringView("token"), StringView("Unexpected token '}'"), StringView("monkey: banana")})
      {
        if (!check_eq(li::redact_secrets(same), String(same), "unchanged"))
        {
          return false;
        }
      }
      return true;
    }

    auto long_messages() -> bool
    {
      String text;
      for (usize i = 0; i < 64 * 1024; ++i)
      {
        text.push_back('a');
      }
      const String at_limit = li::redact_secrets(text);
      text.push_back('b');
      const String over = li::redact_secrets(text);
      return check_eq(at_limit.size(), usize{64 * 1024}, "at the limit") && check(over.ends_with("a <TRUNCATED>"), "over");
    }

    auto console_lines() -> bool
    {
      const li::ConsoleLine error = li::parse_console_line("[\"error%09token%3Dabc%09x\"]");
      const li::ConsoleLine warning = li::parse_console_line("[\"warn%09w\"]");
      const li::ConsoleLine plain = li::parse_console_line("[\"no level\"]");
      return check(error.level == li::ConsoleLevel::Error, "error") &&
             check_eq(error.text, String("token=<REDACTED>\tx"), "text of the error") &&
             check(warning.level == li::ConsoleLevel::Warning, "warning") &&
             check(plain.level == li::ConsoleLevel::Info, "info") && check_eq(plain.text, String("no level"), "text");
    }

    auto scripts() -> bool
    {
      lavista::WindowDragStripOptions strip;
      strip.end_x_percentage = 100.0F;
      strip.end_y_percentage = 12.5F;
      strip.end_x_px = -1;
      strip.end_y_px = 40;
      const String drag = li::drag_region_script(strip);
      return check(drag.find("ex:100,ey:12.5,") != String::npos, "percentages") &&
             check(drag.find("epx:-1,epy:40}") != String::npos, "pixels") &&
             check(li::drag_script(strip).find("innerWidth") != String::npos, "the listener") &&
             check(li::titlebar_title_script("a\"</b>\n").find("t.textContent=\"a\\\"</b>\\n\";") != String::npos,
                   "a title cannot become code") &&
             check(li::dispatch_event_script("x", "").find("var __lvDetail=null;") != String::npos, "no detail") &&
             check(li::titlebar_theme_script("#111", "", "x").find("s('--tb-bg',\"#111\");s('--tb-fg',\"\")") !=
                       String::npos,
                   "theme");
    }

    auto titlebar_pages() -> bool
    {
      return check_eq(li::titlebar_page(" \n<!DOCTYPE html><p>"), String(" \n<!DOCTYPE html><p>"), "a document") &&
             check_eq(li::titlebar_page("<HTML>"), String("<HTML>"), "without a doctype") &&
             check(li::titlebar_page("<b>x</b>").ends_with("<body><b>x</b></body></html>"), "a part of one") &&
             check(li::titlebar_page("").ends_with("<body></body></html>"), "nothing");
    }
  };

  // SAFETY: only adds to a list that is made when it is first used, so the order of globals does not matter.
  AU_UNSAFE const test::AutoRegister<PageScriptsBlock> _registered;
} // namespace
