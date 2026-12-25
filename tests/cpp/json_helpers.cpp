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

#include <limits>

import auxid;
import auxid.test;
import lavista;

AU_PROFILE(strict);

using namespace au;

namespace
{
  struct JsonHelpersBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override
    {
      return "json_helpers";
    }

    auto declare_tests() -> void override
    {
      add_test("escape_empty_and_plain", [this] { return escape_empty_and_plain(); });
      add_test("escape_quotes_and_backslashes", [this] { return escape_quotes_and_backslashes(); });
      add_test("escape_control_characters", [this] { return escape_control_characters(); });
      add_test("escape_utf8_and_line_separators", [this] { return escape_utf8_and_line_separators(); });
      add_test("encode_string_array", [this] { return encode_string_array(); });
      add_test("encode_i32_array", [this] { return encode_i32_array(); });
      add_test("encode_f32_array", [this] { return encode_f32_array(); });
    }

    auto escape_empty_and_plain() -> bool
    {
      return check_eq(LaVista::json_escape_for_string_literal(""), String("\"\""), "empty string") &&
             check_eq(LaVista::json_escape_for_string_literal("hello, world 123!"), String("\"hello, world 123!\""),
                      "plain ASCII");
    }

    auto escape_quotes_and_backslashes() -> bool
    {
      return check_eq(LaVista::json_escape_for_string_literal("\"quoted\""), String("\"\\\"quoted\\\"\""),
                      "double quotes") &&
             check_eq(LaVista::json_escape_for_string_literal("C:\\dir\\file.txt"),
                      String("\"C:\\\\dir\\\\file.txt\""), "backslashes") &&
             check_eq(LaVista::json_escape_for_string_literal("\\\"\\"), String("\"\\\\\\\"\\\\\""),
                      "mixed backslash and quote");
    }

    auto escape_control_characters() -> bool
    {
      String nul_and_low("\x01\x1f");
      nul_and_low = String::format("{}{}", '\0', nul_and_low);
      return check_eq(LaVista::json_escape_for_string_literal("\b\f\n\r\t"), String("\"\\b\\f\\n\\r\\t\""),
                      "named control escapes") &&
             check_eq(LaVista::json_escape_for_string_literal("\n\t\x01"), String("\"\\n\\t\\u0001\""),
                      "newline tab and 0x01") &&
             check_eq(LaVista::json_escape_for_string_literal(nul_and_low), String("\"\\u0000\\u0001\\u001f\""),
                      "NUL, 0x01, 0x1F use \\u00xx");
    }

    auto escape_utf8_and_line_separators() -> bool
    {
      // Non-ASCII UTF-8 passes through verbatim; U+2028/U+2029 are not escaped separately
      // (valid RFC 8259 JSON, passed through as raw UTF-8 bytes).
      const char utf8_sample[] = "caf\xc3\xa9 \xf0\x9f\x9a\x80";
      const char line_seps[] = "a\xe2\x80\xa8" "b\xe2\x80\xa9" "c";
      return check_eq(LaVista::json_escape_for_string_literal(utf8_sample),
                      String("\"caf\xc3\xa9 \xf0\x9f\x9a\x80\""), "UTF-8 passthrough") &&
             check_eq(LaVista::json_escape_for_string_literal(line_seps),
                      String("\"a\xe2\x80\xa8" "b\xe2\x80\xa9" "c\""), "U+2028/U+2029 passthrough");
    }

    auto encode_string_array() -> bool
    {
      const Vec<String> empty;
      if (!check_eq(LaVista::json_encode_array(empty), String("[]"), "empty string array"))
      {
        return false;
      }

      const Vec<String> items = {
          String("alpha"),
          String("b\"c"),
          String("d\\e"),
          String("line1\nline2"),
          String("\x01"),
      };
      return check_eq(LaVista::json_encode_array(items),
                      String("[\"alpha\",\"b\\\"c\",\"d\\\\e\",\"line1\\nline2\",\"\\u0001\"]"),
                      "encoded string array");
    }

    auto encode_i32_array() -> bool
    {
      const Vec<i32> empty;
      if (!check_eq(LaVista::json_encode_array(empty), String("[]"), "empty i32 array"))
      {
        return false;
      }

      const Vec<i32> items = {
          0, 1, -1, 42, -999, std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max(),
      };
      return check_eq(LaVista::json_encode_array(items), String("[0,1,-1,42,-999,-2147483648,2147483647]"),
                      "i32 array with negatives and limits");
    }

    auto encode_f32_array() -> bool
    {
      const Vec<f32> empty;
      if (!check_eq(LaVista::json_encode_array(empty), String("[]"), "empty f32 array"))
      {
        return false;
      }

      const Vec<f32> finite_vals = {0.0f, 1.5f, -2.25f, -0.0f};
      if (!check_eq(LaVista::json_encode_array(finite_vals), String("[0,1.5,-2.25,-0]"), "finite f32 values"))
      {
        return false;
      }

      const Vec<f32> non_finite = {
          std::numeric_limits<f32>::quiet_NaN(),
          std::numeric_limits<f32>::infinity(),
          -std::numeric_limits<f32>::infinity(),
          1.0f,
      };
      return check_eq(LaVista::json_encode_array(non_finite), String("[null,null,null,1]"),
                      "NaN and +/-inf encode as null");
    }
  };

  // SAFETY: only adds to a list that is made when it is first used, so the order of globals does not matter.
  AU_UNSAFE const test::AutoRegister<JsonHelpersBlock> _registered;
} // namespace
