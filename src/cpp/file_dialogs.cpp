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
 * @file file_dialogs.cpp
 * @brief Native file and folder dialog implementations; native_file_dialogs.cpp shows them.
 */

module;

#include <auxid/macros.hpp>

// <new> is required, not incidental. This file allocates through libc++, whose __libcpp_allocate needs a visible
// ::operator new. A module implementation unit does not get it from the interface, and on macOS nothing else here
// declares it: Clang 22 then crashed instead of saying so.
#include <new>
#include <utility>

#include "file_dialog_filter_validation.hpp"

module lavista;

import lavista.internal;

AU_PROFILE(strict);

namespace LaVista
{
  namespace
  {
    auto normalize_filters(Span<const StringView> filters) -> Result<Vec<String>>
    {
      auto normalized = _dialog_validation::normalize_filters<Vec<String>>(filters);
      if (!normalized.valid)
      {
        return fail("A file filter is empty, too long, or has a character that no extension can have");
      }
      return std::move(normalized.groups);
    }

    struct SplitPath
    {
      String directory;
      String name;
    };

    // The dialogs want the folder and the suggested name of a new file apart.
    auto split_save_default_path(const String &path) -> SplitPath
    {
      const StringView text = path;
      usize end = text.size();
      while (end > 0 && text[end - 1] != '/' && text[end - 1] != '\\')
      {
        --end;
      }
      return SplitPath{.directory = String(text.substr(0, end)), .name = String(text.substr(end))};
    }
  } // namespace

  auto open_file_dialog(Span<const StringView> filters, const String &default_path) -> Result<Option<String>>
  {
    const Vec<String> groups = AU_TRY(normalize_filters(filters));
    return _internal::show_dialog(_internal::DialogKind::OpenFile, groups, default_path, String());
  }

  auto open_files_dialog(Span<const StringView> filters, const String &default_path) -> Result<Option<Vec<String>>>
  {
    const Vec<String> groups = AU_TRY(normalize_filters(filters));
    return _internal::show_open_files_dialog(groups, default_path);
  }

  auto open_folder_dialog(const String &default_path) -> Result<Option<String>>
  {
    return _internal::show_dialog(_internal::DialogKind::OpenFolder, Vec<String>(), default_path, String());
  }

  auto save_file_dialog(Span<const StringView> filters, const String &default_path) -> Result<Option<String>>
  {
    const Vec<String> groups = AU_TRY(normalize_filters(filters));
    const SplitPath suggested = split_save_default_path(default_path);
    return _internal::show_dialog(_internal::DialogKind::SaveFile, groups, suggested.directory, suggested.name);
  }
} // namespace LaVista
