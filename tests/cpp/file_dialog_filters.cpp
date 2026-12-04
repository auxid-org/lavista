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

#include <file_dialog_filter_validation.hpp>

#include <string>
#include <string_view>
#include <vector>

import auxid;
import auxid.test;

using namespace au;

namespace
{
  namespace dv = LaVista::_dialog_validation;

  struct FileDialogFiltersBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override
    {
      return "file_dialog_filters";
    }

    auto declare_tests() -> void override
    {
      add_test("trim_whitespace", [this] { return trim_whitespace(); });
      add_test("normalize_one_extension_valid", [this] { return normalize_one_extension_valid(); });
      add_test("normalize_one_extension_wildcard_invalid",
               [this] { return normalize_one_extension_wildcard_invalid(); });
      add_test("normalize_filters_empty_and_null", [this] { return normalize_filters_empty_and_null(); });
      add_test("normalize_filters_groups_and_wildcards", [this] { return normalize_filters_groups_and_wildcards(); });
      add_test("limit_max_filter_groups", [this] { return limit_max_filter_groups(); });
      add_test("limit_max_extensions_per_group", [this] { return limit_max_extensions_per_group(); });
      add_test("limit_max_filter_extensions", [this] { return limit_max_filter_extensions(); });
      add_test("limit_max_extension_bytes", [this] { return limit_max_extension_bytes(); });
      add_test("limit_max_filter_group_bytes", [this] { return limit_max_filter_group_bytes(); });
      add_test("limit_max_filter_bytes", [this] { return limit_max_filter_bytes(); });
    }

    auto trim_whitespace() -> bool
    {
      return check(dv::trim_ascii_whitespace("") == std::string_view(""), "empty") &&
             check(dv::trim_ascii_whitespace("   \t\r\n\v\f  ") == std::string_view(""), "all whitespace") &&
             check(dv::trim_ascii_whitespace("png") == std::string_view("png"), "no whitespace") &&
             check(dv::trim_ascii_whitespace(" \t png \r\n") == std::string_view("png"), "leading and trailing") &&
             check(dv::trim_ascii_whitespace("  a b  ") == std::string_view("a b"), "preserves internal whitespace");
    }

    auto check_ext(std::string_view raw, dv::ExtensionStatus expected_status, std::string_view expected_norm,
                   const char *desc) -> bool
    {
      std::string out;
      const dv::ExtensionStatus status = dv::normalize_one_extension(raw, out);
      return check(status == expected_status, desc) && check(out == expected_norm, desc);
    }

    auto normalize_one_extension_valid() -> bool
    {
      return check_ext("png", dv::ExtensionStatus::Valid, "png", "plain ext") &&
             check_ext(".png", dv::ExtensionStatus::Valid, "png", "leading dot") &&
             check_ext("*.png", dv::ExtensionStatus::Valid, "png", "leading star-dot") &&
             check_ext("  *.png  ", dv::ExtensionStatus::Valid, "png", "trimmed star-dot") &&
             check_ext("  .jpg\t", dv::ExtensionStatus::Valid, "jpg", "trimmed dot") &&
             check_ext(" *. webp ", dv::ExtensionStatus::Valid, "webp", "space after star-dot") &&
             check_ext(" . txt ", dv::ExtensionStatus::Valid, "txt", "space after dot") &&
             check_ext("tar.gz", dv::ExtensionStatus::Valid, "tar.gz", "compound extension") &&
             check_ext("*.tar.gz", dv::ExtensionStatus::Valid, "tar.gz", "star-dot compound extension") &&
             check_ext("..tar.gz", dv::ExtensionStatus::Valid, ".tar.gz", "double dot strips one dot") &&
             check_ext("C++", dv::ExtensionStatus::Valid, "C++", "preserves case and +") &&
             check_ext("\xc3\xa4\xc3\xb6", dv::ExtensionStatus::Valid, "\xc3\xa4\xc3\xb6", "UTF-8 bytes allowed");
    }

    auto normalize_one_extension_wildcard_invalid() -> bool
    {
      // Wildcard
      if (!check_ext("*", dv::ExtensionStatus::Wildcard, "", "bare * is wildcard") ||
          !check_ext(" \t*\n ", dv::ExtensionStatus::Wildcard, "", "trimmed * is wildcard"))
      {
        return false;
      }

      // Empty after stripping/trimming
      const char *const empties[] = {"", "   ", ".", "*.", " . ", " *. "};
      for (const char *s : empties)
      {
        if (!check_ext(s, dv::ExtensionStatus::Invalid, "", "empty/prefix-only extension is invalid"))
        {
          return false;
        }
      }

      // Forbidden characters
      const std::string_view bad[] = {
          "a*b",    "*.*.txt", "* .txt", "a?b",    "a/b",        "a\\b",  "a:b", "a\"b",
          "a<b",    "a>b",     "a|b",    "a;b",    "a,b",        "a\x01" "b", "a\nb", "a\x1f",
          "a\x7f" "b",
      };
      for (const std::string_view s : bad)
      {
        if (!check_ext(s, dv::ExtensionStatus::Invalid, "", "forbidden character rejected"))
        {
          return false;
        }
      }

      std::string nul_ext("a\0b", 3);
      return check_ext(nul_ext, dv::ExtensionStatus::Invalid, "", "embedded NUL rejected");
    }

    auto normalize_filters_empty_and_null() -> bool
    {
      {
        const std::vector<const char *> empty_filters;
        const auto res = dv::normalize_filters<std::vector<std::string>>(empty_filters);
        if (!check(res.valid, "empty filter span is valid") || !check(res.groups.empty(), "empty span yields no groups"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> null_filters = {nullptr, nullptr};
        const auto res = dv::normalize_filters<std::vector<std::string>>(null_filters);
        if (!check(res.valid, "nullptr entries skipped") || !check(res.groups.empty(), "nullptr-only yields no groups"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> empty_str = {""};
        const auto res = dv::normalize_filters<std::vector<std::string>>(empty_str);
        if (!check_not(res.valid, "empty string filter is invalid") || !check(res.groups.empty(), "invalid clears groups"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> blank_str = {"   \t "};
        const auto res = dv::normalize_filters<std::vector<std::string>>(blank_str);
        if (!check_not(res.valid, "whitespace-only filter is invalid"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> bad_commas[] = {{"png,"}, {",png"}, {"png,,jpg"}};
        for (const auto &f : bad_commas)
        {
          const auto res = dv::normalize_filters<std::vector<std::string>>(f);
          if (!check_not(res.valid, "empty comma element is invalid"))
          {
            return false;
          }
        }
      }
      return true;
    }

    auto normalize_filters_groups_and_wildcards() -> bool
    {
      {
        const std::vector<const char *> filters = {" *.png , .jpg , webp ", "txt", nullptr, "*.md"};
        const auto res = dv::normalize_filters<std::vector<std::string>>(filters);
        if (!check(res.valid, "valid multi-group normalization") ||
            !check_eq(res.groups.size(), static_cast<std::size_t>(3), "3 groups emitted") ||
            !check(res.groups[0] == "png,jpg,webp", "group 0 normalized") ||
            !check(res.groups[1] == "txt", "group 1 normalized") ||
            !check(res.groups[2] == "md", "group 2 normalized"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> wildcard_only = {"*", " * , * "};
        const auto res = dv::normalize_filters<std::vector<std::string>>(wildcard_only);
        if (!check(res.valid, "wildcard-only groups are valid") ||
            !check(res.groups.empty(), "wildcard-only groups produce no rows"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> mixed_wildcard = {"*, *.png, *, .jpg"};
        const auto res = dv::normalize_filters<std::vector<std::string>>(mixed_wildcard);
        if (!check(res.valid, "mixed wildcard + extensions is valid") ||
            !check_eq(res.groups.size(), static_cast<std::size_t>(1), "1 group emitted") ||
            !check(res.groups[0] == "png,jpg", "wildcards omitted from row"))
        {
          return false;
        }
      }
      {
        const std::vector<const char *> later_invalid = {"png", "jpg,bad/ext"};
        const auto res = dv::normalize_filters<std::vector<std::string>>(later_invalid);
        return check_not(res.valid, "invalid second group fails") &&
               check(res.groups.empty(), "failure clears previously collected groups");
      }
    }

    auto limit_max_filter_groups() -> bool
    {
      std::vector<const char *> at_limit(dv::max_filter_groups, "png");
      const auto ok = dv::normalize_filters<std::vector<std::string>>(at_limit);
      if (!check(ok.valid, "at max_filter_groups passes") ||
          !check_eq(ok.groups.size(), dv::max_filter_groups, "group count equals max_filter_groups"))
      {
        return false;
      }

      std::vector<const char *> over_limit(dv::max_filter_groups + 1, "png");
      const auto fail = dv::normalize_filters<std::vector<std::string>>(over_limit);
      return check_not(fail.valid, "one over max_filter_groups fails") &&
             check(fail.groups.empty(), "over max_filter_groups leaves groups empty");
    }

    auto limit_max_extensions_per_group() -> bool
    {
      auto make_group = [](std::size_t count) {
        std::string s;
        for (std::size_t i = 0; i < count; ++i)
        {
          if (i != 0)
            s.push_back(',');
          s += "a";
        }
        return s;
      };

      const std::string at_str = make_group(dv::max_extensions_per_group);
      const std::vector<const char *> at_filters = {at_str.c_str()};
      const auto ok = dv::normalize_filters<std::vector<std::string>>(at_filters);
      if (!check(ok.valid, "at max_extensions_per_group passes") ||
          !check_eq(ok.groups.size(), static_cast<std::size_t>(1), "1 group emitted"))
      {
        return false;
      }

      const std::string over_str = make_group(dv::max_extensions_per_group + 1);
      const std::vector<const char *> over_filters = {over_str.c_str()};
      const auto fail = dv::normalize_filters<std::vector<std::string>>(over_filters);
      return check_not(fail.valid, "one over max_extensions_per_group fails") &&
             check(fail.groups.empty(), "over max_extensions_per_group clears groups");
    }

    auto limit_max_filter_extensions() -> bool
    {
      // 16 groups * 64 extensions = 1024 == max_filter_extensions
      static_assert(16 * 64 == dv::max_filter_extensions);
      std::string group_64;
      for (std::size_t i = 0; i < 64; ++i)
      {
        if (i != 0)
          group_64.push_back(',');
        group_64.push_back('a');
      }

      std::vector<const char *> at_filters(16, group_64.c_str());
      const auto ok = dv::normalize_filters<std::vector<std::string>>(at_filters);
      if (!check(ok.valid, "at max_filter_extensions passes") ||
          !check_eq(ok.groups.size(), static_cast<std::size_t>(16), "16 groups emitted"))
      {
        return false;
      }

      std::vector<const char *> over_filters = at_filters;
      over_filters.push_back("b");
      const auto fail = dv::normalize_filters<std::vector<std::string>>(over_filters);
      return check_not(fail.valid, "one over max_filter_extensions fails") &&
             check(fail.groups.empty(), "over max_filter_extensions clears groups");
    }

    auto limit_max_extension_bytes() -> bool
    {
      const std::string at_ext(dv::max_extension_bytes, 'x');
      const std::string with_prefix = "*." + at_ext;
      const std::string over_ext(dv::max_extension_bytes + 1, 'x');

      return check_ext(at_ext, dv::ExtensionStatus::Valid, at_ext, "at max_extension_bytes passes") &&
             check_ext(with_prefix, dv::ExtensionStatus::Valid, at_ext, "prefix excluded from max_extension_bytes") &&
             check_ext(over_ext, dv::ExtensionStatus::Invalid, "", "one over max_extension_bytes fails");
    }

    auto limit_max_filter_group_bytes() -> bool
    {
      // Construct a normalized comma-joined group of exact size 4096:
      // 31 * 128 + 97 + 31 commas = 3968 + 97 + 31 = 4096
      static_assert(31 * dv::max_extension_bytes + 97 + 31 == dv::max_filter_group_bytes);
      const std::string ext128(dv::max_extension_bytes, 'a');
      std::string base;
      for (std::size_t i = 0; i < 31; ++i)
      {
        base += ext128;
        base.push_back(',');
      }
      const std::string at_group = base + std::string(97, 'b');
      const std::string over_group = base + std::string(98, 'b');

      const std::vector<const char *> at_filters = {at_group.c_str()};
      const auto ok = dv::normalize_filters<std::vector<std::string>>(at_filters);
      if (!check(ok.valid, "at max_filter_group_bytes passes") ||
          !check_eq(ok.groups.size(), static_cast<std::size_t>(1), "1 group emitted") ||
          !check_eq(ok.groups[0].size(), dv::max_filter_group_bytes, "group size is max_filter_group_bytes"))
      {
        return false;
      }

      const std::vector<const char *> over_filters = {over_group.c_str()};
      const auto fail = dv::normalize_filters<std::vector<std::string>>(over_filters);
      return check_not(fail.valid, "one over max_filter_group_bytes fails") &&
             check(fail.groups.empty(), "over max_filter_group_bytes clears groups");
    }

    auto limit_max_filter_bytes() -> bool
    {
      // 1) Raw input size limit per filter string
      std::string raw_at(dv::max_filter_bytes - 1, ' ');
      raw_at.push_back('a');
      const std::vector<const char *> raw_at_filters = {raw_at.c_str()};
      const auto raw_ok = dv::normalize_filters<std::vector<std::string>>(raw_at_filters);
      if (!check(raw_ok.valid, "raw input at max_filter_bytes passes") ||
          !check(raw_ok.groups.size() == 1 && raw_ok.groups[0] == "a", "raw input normalizes to a"))
      {
        return false;
      }

      std::string raw_over(dv::max_filter_bytes, ' ');
      raw_over.push_back('a');
      const std::vector<const char *> raw_over_filters = {raw_over.c_str()};
      const auto raw_fail = dv::normalize_filters<std::vector<std::string>>(raw_over_filters);
      if (!check_not(raw_fail.valid, "raw input one over max_filter_bytes fails") ||
          !check(raw_fail.groups.empty(), "raw over max_filter_bytes clears groups"))
      {
        return false;
      }

      // 2) Total normalized output bytes limit across groups: 4 * 4096 == 16384
      static_assert(4 * dv::max_filter_group_bytes == dv::max_filter_bytes);
      const std::string ext128(dv::max_extension_bytes, 'a');
      std::string full_group;
      for (std::size_t i = 0; i < 31; ++i)
      {
        full_group += ext128;
        full_group.push_back(',');
      }
      full_group += std::string(97, 'b');

      std::vector<const char *> total_at(4, full_group.c_str());
      const auto total_ok = dv::normalize_filters<std::vector<std::string>>(total_at);
      if (!check(total_ok.valid, "total normalized bytes at max_filter_bytes passes") ||
          !check_eq(total_ok.groups.size(), static_cast<std::size_t>(4), "4 full groups emitted"))
      {
        return false;
      }

      std::vector<const char *> total_over = total_at;
      total_over.push_back("z");
      const auto total_fail = dv::normalize_filters<std::vector<std::string>>(total_over);
      return check_not(total_fail.valid, "total normalized bytes one over max_filter_bytes fails") &&
             check(total_fail.groups.empty(), "total over max_filter_bytes clears groups");
    }
  };

  const test::AutoRegister<FileDialogFiltersBlock> _registered;
} // namespace
