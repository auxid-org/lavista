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

#pragma once

#include <auxid/macros.hpp>

#include <cstddef>
#include <string_view>
#include <utility>

AU_PROFILE(strict);

namespace lavista::_dialog_validation
{
  inline constexpr std::size_t max_filter_groups = 64;
  inline constexpr std::size_t max_extensions_per_group = 128;
  inline constexpr std::size_t max_filter_extensions = 1024;
  inline constexpr std::size_t max_extension_bytes = 128;
  inline constexpr std::size_t max_filter_group_bytes = 4096;
  inline constexpr std::size_t max_filter_bytes = 16U * 1024U;

  template <typename GroupContainer> struct NormalizedFilters
  {
    GroupContainer groups;
    bool valid = true;
  };

  // Auxid's StringView does not turn into the standard one by itself.
  template <typename View>
  AU_TRUSTED("the data of a view has as many characters as its size says")
  [[nodiscard]] constexpr auto std_view_of(View AU_IN(a) text) -> std::string_view AU_IN(a)
  {
    return std::string_view(text.data(), text.size());
  }

  // As std::isspace in the "C" locale, which is what every program starts with.
  [[nodiscard]] constexpr auto is_ascii_space(char c) -> bool
  {
    return c == ' ' || (c >= '\t' && c <= '\r');
  }

  enum class ExtensionStatus
  {
    Valid,
    Wildcard,
    Invalid,
  };

  [[nodiscard]] inline auto trim_ascii_whitespace(std::string_view value) -> std::string_view
  {
    std::size_t first = 0;
    std::size_t last = value.size();
    while (first < last && is_ascii_space(value[first]))
      ++first;
    while (last > first && is_ascii_space(value[last - 1]))
      --last;
    return value.substr(first, last - first);
  }

  template <typename String> auto normalize_one_extension(std::string_view raw, String &normalized) -> ExtensionStatus
  {
    std::string_view extension = trim_ascii_whitespace(raw);
    if (extension == "*")
      return ExtensionStatus::Wildcard;
    if (extension.starts_with("*."))
      extension.remove_prefix(2);
    else if (extension.starts_with('.'))
      extension.remove_prefix(1);
    extension = trim_ascii_whitespace(extension);
    if (extension.empty() || extension.size() > max_extension_bytes)
      return ExtensionStatus::Invalid;

    for (const unsigned char ch : extension)
    {
      if (ch < 0x20 || ch == 0x7f || ch == ',' || ch == ';' || ch == '*' || ch == '?' || ch == '/' ||
          ch == '\\' || ch == ':' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
        return ExtensionStatus::Invalid;
    }
    for (const char ch : extension)
      normalized.push_back(ch);
    return ExtensionStatus::Valid;
  }

  /**
   * Normalize dialog filter groups without invoking platform UI. The container
   * type is generic so production uses Auxid strings while libFuzzer uses the
   * standard library and exercises the identical validation algorithm.
   */
  template <typename GroupContainer, typename FilterSpan>
  [[nodiscard]] auto normalize_filters(const FilterSpan &filters) -> NormalizedFilters<GroupContainer>
  {
    NormalizedFilters<GroupContainer> result;
    if (filters.size() > max_filter_groups)
    {
      result.valid = false;
      return result;
    }

    using String = typename GroupContainer::value_type;
    std::size_t total_extensions = 0;
    std::size_t total_bytes = 0;
    result.groups.reserve(filters.size());
    for (std::size_t filter_index = 0; filter_index < filters.size(); ++filter_index)
    {
      const std::string_view view = std_view_of(filters[filter_index]);
      if (view.size() > max_filter_bytes)
      {
        result.valid = false;
        result.groups.clear();
        return result;
      }

      String row;
      std::size_t group_extensions = 0;
      std::size_t start = 0;
      for (std::size_t i = 0; i <= view.size(); ++i)
      {
        if (i != view.size() && view[i] != ',')
          continue;
        String extension;
        const ExtensionStatus status = normalize_one_extension(view.substr(start, i - start), extension);
        if (status == ExtensionStatus::Invalid)
        {
          result.valid = false;
          result.groups.clear();
          return result;
        }
        if (status == ExtensionStatus::Valid)
        {
          ++group_extensions;
          ++total_extensions;
          if (group_extensions > max_extensions_per_group || total_extensions > max_filter_extensions)
          {
            result.valid = false;
            result.groups.clear();
            return result;
          }
          if (!row.empty())
            row.push_back(',');
          for (const char ch : extension)
            row.push_back(ch);
        }
        start = i + 1;
      }
      if (!row.empty())
      {
        total_bytes += row.size();
        if (row.size() > max_filter_group_bytes || total_bytes > max_filter_bytes)
        {
          result.valid = false;
          result.groups.clear();
          return result;
        }
        result.groups.push_back(std::move(row));
      }
    }
    return result;
  }
} // namespace lavista::_dialog_validation
