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
 * @brief Native file and folder dialog implementations (Native File Dialog).
 */

module;

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <limits>
// <new> is required, not incidental. This TU allocates through libc++ (the
// std::string that std::vformat builds inside au::String::format, reached from
// every `fail("{}", ...)` below), and libc++'s __libcpp_allocate calls
// __builtin_operator_new, which needs a VISIBLE ::operator new declaration. A
// module implementation unit does not inherit the interface unit's global
// module fragment, so nothing else here declares it. The TU builds on Windows
// and Linux only because their <nfd.h> chain happens to drag a declaration in;
// darwin's does not, and there the omission surfaced as a clang 22.1.8 FRONTEND
// CRASH rather than a diagnostic -- EmitBuiltinNewDeleteCall null-derefs on the
// over-aligned new path (__new/allocate.h:35), while the unaligned path one
// line down correctly reports "no matching function for call to 'operator new'".
// Relying on a transitive declaration was the bug; the include is the fix, and
// it is correct on every platform rather than a darwin workaround.
#include <new>
#include <utility>

#include <nfd.h>

#include "file_dialog_filter_validation.hpp"

module lavista;

namespace LaVista
{
  namespace
  {
    constexpr usize MAX_FILTER_GROUPS = 64;
    constexpr usize MAX_EXTENSIONS_PER_GROUP = 128;
    constexpr usize MAX_FILTER_EXTENSIONS = 1024;
    constexpr usize MAX_EXTENSION_BYTES = 128;
    constexpr usize MAX_FILTER_GROUP_BYTES = 4096;
    constexpr usize MAX_FILTER_BYTES = 16 * 1024;

    enum class ExtensionStatus
    {
      Valid,
      Wildcard,
      Invalid,
    };

    struct NormalizedFilters
    {
      Vec<String> groups;
      bool valid = true;
    };

    auto trim_ascii_whitespace(StringView s) -> StringView
    {
      usize a = 0;
      usize b = s.size();
      while (a < b && std::isspace(static_cast<unsigned char>(s.data()[a])))
      {
        ++a;
      }
      while (b > a && std::isspace(static_cast<unsigned char>(s.data()[b - 1])))
      {
        --b;
      }
      return s.substr(a, b - a);
    }

    auto normalize_one_extension(StringView raw, String &normalized) -> ExtensionStatus
    {
      StringView e = trim_ascii_whitespace(raw);
      if (e.size() == 1 && e.data()[0] == '*')
      {
        return ExtensionStatus::Wildcard;
      }
      if (e.size() >= 2 && e.data()[0] == '*' && e.data()[1] == '.')
      {
        e = e.substr(2);
      }
      else if (!e.empty() && e.data()[0] == '.')
      {
        e = e.substr(1);
      }
      e = trim_ascii_whitespace(e);
      if (e.empty() || e.size() > MAX_EXTENSION_BYTES)
      {
        return ExtensionStatus::Invalid;
      }

      for (usize i = 0; i < e.size(); ++i)
      {
        const unsigned char ch = static_cast<unsigned char>(e.data()[i]);
        if (ch < 0x20 || ch == 0x7f || ch == ',' || ch == ';' || ch == '*' || ch == '?' || ch == '/' ||
            ch == '\\' || ch == ':' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
        {
          return ExtensionStatus::Invalid;
        }
      }

      normalized = String(StringView(e.data(), e.size()));
      return ExtensionStatus::Valid;
    }

    [[maybe_unused]] auto normalize_filters_legacy(const Span<const char *const> &filters) -> NormalizedFilters
    {
      NormalizedFilters result;
      if (filters.size() > MAX_FILTER_GROUPS)
      {
        result.valid = false;
        return result;
      }

      usize total_extensions = 0;
      usize total_bytes = 0;
      result.groups.reserve(filters.size());
      for (usize i = 0; i < filters.size(); ++i)
      {
        const char *const f = filters[i];
        if (f == nullptr)
        {
          continue;
        }
        String row;
        const StringView view(f, strlen(f));
        if (view.size() > MAX_FILTER_BYTES)
        {
          result.valid = false;
          result.groups.clear();
          return result;
        }
        usize group_extensions = 0;
        usize start = 0;
        for (usize i = 0; i <= view.size(); ++i)
        {
          if (i == view.size() || view.data()[i] == ',')
          {
            const StringView part = view.substr(start, i - start);
            String one;
            const ExtensionStatus status = normalize_one_extension(part, one);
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
              if (group_extensions > MAX_EXTENSIONS_PER_GROUP || total_extensions > MAX_FILTER_EXTENSIONS)
              {
                result.valid = false;
                result.groups.clear();
                return result;
              }
              if (!row.empty())
              {
                row.push_back(',');
              }
              row += one;
            }
            start = i + 1;
          }
        }
        if (!row.empty())
        {
          total_bytes += row.size();
          if (row.size() > MAX_FILTER_GROUP_BYTES || total_bytes > MAX_FILTER_BYTES)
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

    auto normalize_filters(const Span<const char *const> &filters) -> NormalizedFilters
    {
      auto normalized = _dialog_validation::normalize_filters<Vec<String>>(filters);
      return NormalizedFilters{std::move(normalized.groups), normalized.valid};
    }

    void split_save_default_path(const String &path, String &directory, String &name)
    {
      usize slash = path.size();
      bool found_slash = false;
      while (slash > 0)
      {
        --slash;
        if (path.data()[slash] == '/' || path.data()[slash] == '\\')
        {
          found_slash = true;
          break;
        }
      }
      if (!found_slash)
      {
        name = path;
        return;
      }
      directory = path.substr(0, slash + 1);
      if (slash + 1 < path.size())
      {
        name = path.substr(slash + 1);
      }
    }

#if defined(LAVISTA_NFD_EXTENDED)
    struct ExtendedFilterList
    {
      Vec<String> names;
      Vec<nfdu8filteritem_t> items;
    };

    struct NfdSession
    {
      nfdresult_t status = NFD_Init();

      ~NfdSession()
      {
        if (status == NFD_OKAY)
        {
          NFD_Quit();
        }
      }
    };

    auto build_extended_filter_list(const Vec<String> &groups) -> ExtendedFilterList
    {
      ExtendedFilterList result;
      result.names.reserve(groups.size());
      for (usize i = 0; i < groups.size(); ++i)
      {
        result.names.push_back(String("Files (") + groups[i] + String(")"));
      }
      result.items.reserve(groups.size());
      for (usize i = 0; i < groups.size(); ++i)
      {
        result.items.push_back(nfdu8filteritem_t{result.names[i].c_str(), groups[i].c_str()});
      }
      return result;
    }
#else
    auto build_nfd_filter_list(const Vec<String> &groups) -> String
    {
      String out;
      for (usize i = 0; i < groups.size(); ++i)
      {
        if (!out.empty())
        {
          out.push_back(';');
        }
        out += groups[i];
      }
      return out;
    }
#endif

    auto nfd_error_message() -> const char *
    {
      const char *e = NFD_GetError();
      return e != nullptr ? e : "Native file dialog failed";
    }
  } // namespace

  auto open_file_dialog(const Span<const char *const> &filters, const String &default_path) -> Result<Option<String>>
  {
    const NormalizedFilters normalized = normalize_filters(filters);

#if defined(LAVISTA_NFD_EXTENDED)
    const ExtendedFilterList filter_list = build_extended_filter_list(normalized.groups);
    const nfdu8filteritem_t *filter_items = filter_list.items.empty() ? nullptr : filter_list.items.data();
    const nfdfiltersize_t filter_count = static_cast<nfdfiltersize_t>(filter_list.items.size());
#else
    const String filter_str = build_nfd_filter_list(normalized.groups);
    const nfdchar_t *filter_items = filter_str.empty() ? nullptr : filter_str.c_str();
#endif

    const nfdchar_t *default_path_c = default_path.empty() ? nullptr : default_path.c_str();

    nfdchar_t *out_path = nullptr;
#if defined(LAVISTA_NFD_EXTENDED)
    NfdSession session;
    if (session.status != NFD_OKAY)
    {
      return fail("{}", nfd_error_message());
    }
    const nfdresult_t result = NFD_OpenDialogU8(&out_path, filter_items, filter_count, default_path_c);
#else
    const nfdresult_t result = NFD_OpenDialog(filter_items, default_path_c, &out_path);
#endif
    if (result == NFD_OKAY)
    {
      String path(out_path != nullptr ? out_path : "");
#if defined(LAVISTA_NFD_EXTENDED)
      NFD_FreePathU8(out_path);
#else
      std::free(out_path);
#endif
      return Option<String>(std::move(path));
    }
    if (result == NFD_CANCEL)
    {
      return Option<String>{};
    }
    return fail("{}", nfd_error_message());
  }

  auto open_files_dialog(const Span<const char *const> &filters, const String &default_path)
      -> Result<Option<Vec<String>>>
  {
    const NormalizedFilters normalized = normalize_filters(filters);

#if defined(LAVISTA_NFD_EXTENDED)
    const ExtendedFilterList filter_list = build_extended_filter_list(normalized.groups);
    const nfdu8filteritem_t *filter_items = filter_list.items.empty() ? nullptr : filter_list.items.data();
    const nfdfiltersize_t filter_count = static_cast<nfdfiltersize_t>(filter_list.items.size());
#else
    const String filter_str = build_nfd_filter_list(normalized.groups);
    const nfdchar_t *filter_items = filter_str.empty() ? nullptr : filter_str.c_str();
#endif

    const nfdchar_t *default_path_c = nullptr;
    if (!default_path.empty())
    {
      default_path_c = default_path.c_str();
    }

#if defined(LAVISTA_NFD_EXTENDED)
    NfdSession session;
    if (session.status != NFD_OKAY)
    {
      return fail("{}", nfd_error_message());
    }
    const nfdpathset_t *path_set = nullptr;
    const nfdresult_t result = NFD_OpenDialogMultipleU8(&path_set, filter_items, filter_count, default_path_c);
#else
    nfdpathset_t path_set{};
    const nfdresult_t result = NFD_OpenDialogMultiple(filter_items, default_path_c, &path_set);
#endif
    if (result == NFD_OKAY)
    {
      Vec<String> paths;
#if defined(LAVISTA_NFD_EXTENDED)
      nfdpathsetsize_t n = 0;
      if (NFD_PathSet_GetCount(path_set, &n) != NFD_OKAY)
      {
        NFD_PathSet_Free(path_set);
        return fail("{}", nfd_error_message());
      }
#else
      const size_t n = NFD_PathSet_GetCount(&path_set);
#endif
      paths.reserve(static_cast<usize>(n));
      for (usize i = 0; i < static_cast<usize>(n); ++i)
      {
#if defined(LAVISTA_NFD_EXTENDED)
        nfdu8char_t *p = nullptr;
        if (NFD_PathSet_GetPathU8(path_set, static_cast<nfdpathsetsize_t>(i), &p) != NFD_OKAY)
        {
          NFD_PathSet_Free(path_set);
          return fail("{}", nfd_error_message());
        }
#else
        nfdchar_t *p = NFD_PathSet_GetPath(&path_set, i);
#endif
        if (p != nullptr)
        {
          paths.push_back(String(p));
#if defined(LAVISTA_NFD_EXTENDED)
          NFD_PathSet_FreePathU8(p);
#endif
        }
      }
#if defined(LAVISTA_NFD_EXTENDED)
      NFD_PathSet_Free(path_set);
#else
      NFD_PathSet_Free(&path_set);
#endif
      return Option<Vec<String>>(std::move(paths));
    }
    if (result == NFD_CANCEL)
    {
      return Option<Vec<String>>{};
    }
    return fail("{}", nfd_error_message());
  }

  auto open_folder_dialog(const String &default_path) -> Result<Option<String>>
  {
    const nfdchar_t *default_path_c = nullptr;
    if (!default_path.empty())
    {
      default_path_c = default_path.c_str();
    }

    nfdchar_t *out_path = nullptr;
#if defined(LAVISTA_NFD_EXTENDED)
    NfdSession session;
    if (session.status != NFD_OKAY)
    {
      return fail("{}", nfd_error_message());
    }
    const nfdresult_t result = NFD_PickFolderU8(&out_path, default_path_c);
#else
    const nfdresult_t result = NFD_PickFolder(default_path_c, &out_path);
#endif
    if (result == NFD_OKAY)
    {
      String path(out_path != nullptr ? out_path : "");
#if defined(LAVISTA_NFD_EXTENDED)
      NFD_FreePathU8(out_path);
#else
      std::free(out_path);
#endif
      return Option<String>(std::move(path));
    }
    if (result == NFD_CANCEL)
    {
      return Option<String>{};
    }
    return fail("{}", nfd_error_message());
  }

  auto save_file_dialog(const Span<const char *const> &filters, const String &default_path) -> Result<Option<String>>
  {
    const NormalizedFilters normalized = normalize_filters(filters);

#if defined(LAVISTA_NFD_EXTENDED)
    const ExtendedFilterList filter_list = build_extended_filter_list(normalized.groups);
    const nfdu8filteritem_t *filter_items = filter_list.items.empty() ? nullptr : filter_list.items.data();
    const nfdfiltersize_t filter_count = static_cast<nfdfiltersize_t>(filter_list.items.size());
    String default_directory;
    String default_name;
    split_save_default_path(default_path, default_directory, default_name);
    const nfdchar_t *default_path_c = default_directory.empty() ? nullptr : default_directory.c_str();
    const nfdchar_t *default_name_c = default_name.empty() ? nullptr : default_name.c_str();
#else
    const String filter_str = build_nfd_filter_list(normalized.groups);
    const nfdchar_t *filter_items = filter_str.empty() ? nullptr : filter_str.c_str();

    // The legacy GTK4 NFD API accepts only an initial directory. Callers pass
    // a complete suggested save path, so forwarding it unchanged makes GTK
    // attempt to open the proposed filename as a directory.
    String default_directory;
    [[maybe_unused]] String default_name;
    split_save_default_path(default_path, default_directory, default_name);
    const nfdchar_t *default_path_c = default_directory.empty() ? nullptr : default_directory.c_str();
#endif

    nfdchar_t *out_path = nullptr;
#if defined(LAVISTA_NFD_EXTENDED)
    NfdSession session;
    if (session.status != NFD_OKAY)
    {
      return fail("{}", nfd_error_message());
    }
    const nfdresult_t result =
        NFD_SaveDialogU8(&out_path, filter_items, filter_count, default_path_c, default_name_c);
#else
    const nfdresult_t result = NFD_SaveDialog(filter_items, default_path_c, &out_path);
#endif
    if (result == NFD_OKAY)
    {
      String path(out_path != nullptr ? out_path : "");
#if defined(LAVISTA_NFD_EXTENDED)
      NFD_FreePathU8(out_path);
#else
      std::free(out_path);
#endif
      return Option<String>(std::move(path));
    }
    if (result == NFD_CANCEL)
    {
      return Option<String>{};
    }
    return fail("{}", nfd_error_message());
  }

} // namespace LaVista
