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

module;

#include <auxid/macros.hpp>

#include <algorithm>
#include <windows.h>

module lavista.internal;

AU_PROFILE(trusted, "the Windows API has raw handles");

namespace lavista::_internal
{
  namespace
  {
    struct Win32MonitorRaw
    {
      RECT rc{};
      bool primary = false;
    };

    static BOOL CALLBACK win32_monitor_enum_proc(HMONITOR hmonitor, HDC, LPRECT, LPARAM userdata)
    {
      auto *const list = reinterpret_cast<Vec<Win32MonitorRaw> *>(userdata);
      MONITORINFO mi{};
      mi.cbSize = sizeof(MONITORINFO);
      if (!GetMonitorInfo(hmonitor, &mi))
      {
        return TRUE;
      }
      Win32MonitorRaw row{};
      row.rc = mi.rcMonitor;
      row.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
      list->push_back(row);
      return TRUE;
    }

    static auto win32_collect_displays() -> Result<Vec<DisplayInfo>>
    {
      Vec<Win32MonitorRaw> raw;
      if (EnumDisplayMonitors(nullptr, nullptr, win32_monitor_enum_proc, reinterpret_cast<LPARAM>(&raw)) == 0)
      {
        return fail(Status::Failed, "EnumDisplayMonitors() failed");
      }
      std::sort(raw.begin(), raw.end(), [](const Win32MonitorRaw &a, const Win32MonitorRaw &b) {
        if (a.primary != b.primary)
        {
          return a.primary;
        }
        if (a.rc.top != b.rc.top)
        {
          return a.rc.top < b.rc.top;
        }
        return a.rc.left < b.rc.left;
      });

      Vec<DisplayInfo> out;
      out.reserve(raw.size());
      for (usize i = 0; i < raw.size(); ++i)
      {
        DisplayInfo d{};
        d.index = static_cast<i32>(i);
        d.x = static_cast<i32>(raw[i].rc.left);
        d.y = static_cast<i32>(raw[i].rc.top);
        d.width = static_cast<i32>(raw[i].rc.right - raw[i].rc.left);
        d.height = static_cast<i32>(raw[i].rc.bottom - raw[i].rc.top);
        out.push_back(d);
      }
      return out;
    }
  } // namespace

  auto platform_cursor_screen_point() -> Result<CursorScreenPoint>
  {
    POINT cursor{};
    if (GetCursorPos(&cursor) == FALSE)
    {
      return fail(Status::Failed, "GetCursorPos failed");
    }
    CursorScreenPoint out{};
    out.x = static_cast<i32>(cursor.x);
    out.y = static_cast<i32>(cursor.y);

    // MONITOR_DEFAULTTONEAREST, not ...TONULL: a pointer parked in the gap between
    // two monitors still has to resolve to a display the caller can clamp against.
    HMONITOR const monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(MONITORINFO);
    if (monitor != nullptr && GetMonitorInfo(monitor, &info) != FALSE)
    {
      out.display.x = static_cast<i32>(info.rcMonitor.left);
      out.display.y = static_cast<i32>(info.rcMonitor.top);
      out.display.width = static_cast<i32>(info.rcMonitor.right - info.rcMonitor.left);
      out.display.height = static_cast<i32>(info.rcMonitor.bottom - info.rcMonitor.top);
      out.display.index = 0;
    }
    return out;
  }

  auto platform_get_displays() -> Result<Vec<DisplayInfo>>
  {
    return win32_collect_displays();
  }
} // namespace lavista::_internal
