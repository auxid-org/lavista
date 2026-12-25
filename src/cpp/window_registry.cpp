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
 * @file window_registry.cpp
 * @brief Which windows exist, by the numbers in their handles.
 */

module;

#include <auxid/macros.hpp>

#include <new> // See file_dialogs.cpp.

module lavista.internal;

AU_PROFILE(trusted, "the state of a window adds itself when it is made, and removes itself when it is destroyed, both on "
                    "the main thread");

namespace LaVista
{
  namespace
  {
    struct OpenWindow
    {
      Window window;
      Window_T *state;
    };

    auto open_windows() -> Vec<OpenWindow> &
    {
      // Never destroyed: a window that is still open when the process ends removes itself from this.
      static auto *const windows = make_box<Vec<OpenWindow>>().release();
      return *windows;
    }
  } // namespace

  auto register_window(Window_T *state) -> Window
  {
    static u64 last_id = 0;
    ++last_id;
    const Window window(last_id);
    open_windows().push_back(OpenWindow{.window = window, .state = state});
    return window;
  }

  auto unregister_window(Window window) -> void
  {
    Vec<OpenWindow> &windows = open_windows();
    for (usize i = 0; i < windows.size(); ++i)
    {
      if (windows[i].window == window)
      {
        windows.erase(windows.begin() + static_cast<isize>(i));
        return;
      }
    }
  }

  auto window_ptr(Window window) -> Window_T *
  {
    for (const OpenWindow &open : open_windows())
    {
      if (open.window == window)
      {
        return open.state;
      }
    }
    return nullptr;
  }
} // namespace LaVista
