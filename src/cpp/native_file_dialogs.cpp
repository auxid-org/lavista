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
 * @file native_file_dialogs.cpp
 * @brief Shows the file dialogs of the operating system, through Native File Dialog.
 */

module;

#include <auxid/macros.hpp>

#include <cstdlib>
#include <new> // See file_dialogs.cpp.
#include <utility>

#include <nfd.h>

module lavista.internal;

AU_PROFILE(trusted, "wraps Native File Dialog, a C library, and each step says why it is right");

namespace lavista::_internal
{
  namespace
  {
    // NFD_GetError gives nothing or a null-terminated text, which is copied at once.
    auto dialog_error() -> Error
    {
      const char *const message = NFD_GetError();
      return Error(String(message != nullptr ? message : "Native file dialog failed"));
    }

    // The library reads the text only while the dialog is open, and the caller has it for longer.
    auto text_or_null(const String &text) -> const char *
    {
      return text.empty() ? nullptr : text.c_str();
    }

#if defined(LAVISTA_NFD_EXTENDED)
    // NFD_Quit belongs to an NFD_Init that worked.
    class NfdSession
    {
  public:
      NfdSession() : m_status(NFD_Init())
      {
      }

      ~NfdSession()
      {
        if (m_status == NFD_OKAY)
        {
          NFD_Quit();
        }
      }

      NfdSession(const NfdSession &) = delete;
      auto operator=(const NfdSession &) -> NfdSession & = delete;

      [[nodiscard]] auto works() const -> bool
      {
        return m_status == NFD_OKAY;
      }

  private:
      nfdresult_t m_status;
    };

    // The items point into the names and into the groups, so both have to stay as they are.
    // The names are not touched after the items point into them, and the caller keeps the groups while the dialog is
    // open.
    class FilterList
    {
  public:
      explicit FilterList(const Vec<String> &groups)
      {
        m_names.reserve(groups.size());
        m_items.reserve(groups.size());
        for (const String &group : groups)
        {
          m_names.push_back(String("Files (") + group + String(")"));
          m_items.push_back(nfdu8filteritem_t{m_names.back().c_str(), group.c_str()});
        }
      }

      FilterList(const FilterList &) = delete;
      auto operator=(const FilterList &) -> FilterList & = delete;

      [[nodiscard]] auto data() const -> const nfdu8filteritem_t *
      {
        return m_items.empty() ? nullptr : m_items.data();
      }

      [[nodiscard]] auto size() const -> nfdfiltersize_t
      {
        return static_cast<nfdfiltersize_t>(m_items.size());
      }

  private:
      Vec<String> m_names;
      Vec<nfdu8filteritem_t> m_items;
    };
#else
    auto join_filters(const Vec<String> &groups) -> String
    {
      String out;
      for (const String &group : groups)
      {
        if (!out.empty())
        {
          out.push_back(';');
        }
        out += group;
      }
      return out;
    }
#endif
  } // namespace

  // Every text lives until the dialog is closed, and a path that the library made is copied and then freed once,
  // with the function that belongs to it.
  auto show_dialog(DialogKind kind, const Vec<String> &groups, const String &directory, const String &name)
      -> Result<Option<String>>
  {
    nfdchar_t *path = nullptr;
    nfdresult_t result = NFD_ERROR;
#if defined(LAVISTA_NFD_EXTENDED)
    const NfdSession session;
    if (!session.works())
    {
      return fail(dialog_error());
    }
    const FilterList filters(groups);
    switch (kind)
    {
    case DialogKind::OpenFile:
      result = NFD_OpenDialogU8(&path, filters.data(), filters.size(), text_or_null(directory));
      break;
    case DialogKind::OpenFolder:
      result = NFD_PickFolderU8(&path, text_or_null(directory));
      break;
    case DialogKind::SaveFile:
      result = NFD_SaveDialogU8(&path, filters.data(), filters.size(), text_or_null(directory), text_or_null(name));
      break;
    }
#else
    AU_UNUSED(name); // The dialog of GTK 4 cannot suggest a name here.
    const String filters = join_filters(groups);
    switch (kind)
    {
    case DialogKind::OpenFile:
      result = NFD_OpenDialog(text_or_null(filters), text_or_null(directory), &path);
      break;
    case DialogKind::OpenFolder:
      result = NFD_PickFolder(text_or_null(directory), &path);
      break;
    case DialogKind::SaveFile:
      result = NFD_SaveDialog(text_or_null(filters), text_or_null(directory), &path);
      break;
    }
#endif
    if (result == NFD_CANCEL)
    {
      return Option<String>{};
    }
    if (result != NFD_OKAY)
    {
      return fail(dialog_error());
    }
    String out(path != nullptr ? path : "");
#if defined(LAVISTA_NFD_EXTENDED)
    NFD_FreePathU8(path);
#else
    std::free(path);
#endif
    return Option<String>(std::move(out));
  }

  // Every text lives until the dialog is closed, each path is copied and then freed, and the set of paths is freed
  // once on every way out.
  auto show_open_files_dialog(const Vec<String> &groups, const String &directory) -> Result<Option<Vec<String>>>
  {
#if defined(LAVISTA_NFD_EXTENDED)
    const NfdSession session;
    if (!session.works())
    {
      return fail(dialog_error());
    }
    const FilterList filters(groups);
    const nfdpathset_t *path_set = nullptr;
    const nfdresult_t result =
        NFD_OpenDialogMultipleU8(&path_set, filters.data(), filters.size(), text_or_null(directory));
#else
    const String filters = join_filters(groups);
    nfdpathset_t path_set{};
    const nfdresult_t result = NFD_OpenDialogMultiple(text_or_null(filters), text_or_null(directory), &path_set);
#endif
    if (result == NFD_CANCEL)
    {
      return Option<Vec<String>>{};
    }
    if (result != NFD_OKAY)
    {
      return fail(dialog_error());
    }

    Vec<String> paths;
#if defined(LAVISTA_NFD_EXTENDED)
    nfdpathsetsize_t count = 0;
    bool complete = NFD_PathSet_GetCount(path_set, &count) == NFD_OKAY;
    for (nfdpathsetsize_t i = 0; complete && i < count; ++i)
    {
      nfdu8char_t *path = nullptr;
      complete = NFD_PathSet_GetPathU8(path_set, i, &path) == NFD_OKAY;
      if (complete && path != nullptr)
      {
        paths.push_back(String(path));
        NFD_PathSet_FreePathU8(path);
      }
    }
    if (!complete)
    {
      Error error = dialog_error();
      NFD_PathSet_Free(path_set);
      return fail(std::move(error));
    }
    NFD_PathSet_Free(path_set);
#else
    const usize count = NFD_PathSet_GetCount(&path_set);
    paths.reserve(count);
    for (usize i = 0; i < count; ++i)
    {
      if (const nfdchar_t *const path = NFD_PathSet_GetPath(&path_set, i); path != nullptr)
      {
        paths.push_back(String(path));
      }
    }
    NFD_PathSet_Free(&path_set);
#endif
    return Option<Vec<String>>(std::move(paths));
  }
} // namespace lavista::_internal
