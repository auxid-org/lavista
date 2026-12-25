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

#include <windows.h>

AU_PROFILE(trusted, "the platform code owns what these handles name, and frees it");

namespace LaVista
{
  struct PlatformWindowContext
  {
    HWND hwnd = nullptr;
    HICON icon_small = nullptr;
    HICON icon_big = nullptr;
    // Last immersive-frame state pushed to the OS: -1 = none yet, 0 = light, 1 = dark. Used to
    // force a one-time frame repaint when the value changes (Windows 10 won't otherwise refresh
    // the border until the window is resized).
    int frame_dark = -1;
  };
} // namespace LaVista
