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

#include <gtk/gtk.h>
#if defined(GDK_WINDOWING_X11)
#  include <gdk/x11/gdkx.h>
#undef Status // X11 has a macro with this name, and we have au::Status.
#endif

module lavista.internal;

AU_PROFILE(trusted, "GDK is a C library with raw handles");

namespace lavista::_internal
{
  auto ensure_gtk_initialized() -> Result<void>
  {
    static bool initialized = false;
    if (!initialized)
    {
      // Inside a Flatpak sandbox WebKitGTK spawns its web processes through the
      // org.freedesktop.portal.Flatpak portal and derives the requested sandbox
      // a11y bus name from the default GApplication's id. Without one it falls
      // back to a hashed "org.webkit.app-<sha256>" name, which Flatpak >= 1.16
      // rejects ("Invalid sandbox a11y own name ... doesn't match app id"); the
      // portal then refuses the whole web-process spawn and the WebView aborts
      // ("Connection: failed to receive credentials"). Publish the sandbox's own
      // app id through a bare, never-run GApplication so WebKit's request
      // validates against the Flatpak app id. Proven empirically on WebKitGTK
      // 6.0 / GNOME 50 / flatpak 1.16.6; non-Flatpak behaviour is untouched
      // (FLATPAK_ID is only ever set inside a sandbox).
      if (const char* flatpak_id = g_getenv("FLATPAK_ID");
          flatpak_id != nullptr && *flatpak_id != '\0'
          && g_application_get_default() == nullptr
          && g_application_id_is_valid(flatpak_id))
      {
        if (GApplication* app = g_application_new(flatpak_id, G_APPLICATION_NON_UNIQUE))
        {
          // Intentionally kept alive for the process lifetime: WebKit reads the
          // default GApplication at each web-process launch.
          g_application_set_default(app);
        }
      }
      if (!gtk_init_check())
      {
        return fail(Status::Failed, "gtk_init_check() failed");
      }
      initialized = true;
    }
    return {};
  }

  namespace
  {
    struct LinuxMonitorRaw
    {
      GdkRectangle rect{};
      bool primary = false;
    };

    static auto linux_collect_displays() -> Result<Vec<DisplayInfo>>
    {
      auto gtk_init_result = ensure_gtk_initialized();
      if (gtk_init_result.is_err())
      {
        return fail(std::move(gtk_init_result.unwrap_err()));
      }

      GdkDisplay *const display = gdk_display_get_default();
      if (display == nullptr)
      {
        return fail(Status::Failed, "gdk_display_get_default() returned null");
      }

      GListModel *const monitors = gdk_display_get_monitors(display);
      if (monitors == nullptr)
      {
        return fail(Status::Failed, "gdk_display_get_monitors() returned null");
      }

      GdkMonitor *primary_mon = nullptr;
#if defined(GDK_WINDOWING_X11)
      if (GDK_IS_X11_DISPLAY(display))
      {
        primary_mon = gdk_x11_display_get_primary_monitor(display);
      }
#endif

      const guint n = g_list_model_get_n_items(monitors);
      Vec<LinuxMonitorRaw> raw;
      raw.reserve(static_cast<usize>(n));
      for (guint i = 0; i < n; ++i)
      {
        gpointer const item = g_list_model_get_item(monitors, i);
        if (item == nullptr)
        {
          continue;
        }
        GdkMonitor *const mon = GDK_MONITOR(item);
        GdkRectangle r{};
        gdk_monitor_get_geometry(mon, &r);
        LinuxMonitorRaw row{};
        row.rect = r;
        row.primary = (primary_mon != nullptr && mon == primary_mon);
        g_object_unref(G_OBJECT(item));
        raw.push_back(row);
      }

      std::sort(raw.begin(), raw.end(), [](const LinuxMonitorRaw &a, const LinuxMonitorRaw &b) {
        if (a.primary != b.primary)
        {
          return a.primary;
        }
        if (a.rect.y != b.rect.y)
        {
          return a.rect.y < b.rect.y;
        }
        return a.rect.x < b.rect.x;
      });

      Vec<DisplayInfo> out;
      out.reserve(raw.size());
      for (usize i = 0; i < raw.size(); ++i)
      {
        DisplayInfo d{};
        d.index = static_cast<i32>(i);
        d.x = static_cast<i32>(raw[i].rect.x);
        d.y = static_cast<i32>(raw[i].rect.y);
        d.width = static_cast<i32>(raw[i].rect.width);
        d.height = static_cast<i32>(raw[i].rect.height);
        out.push_back(d);
      }
      return out;
    }
  } // namespace

  auto platform_cursor_screen_point() -> Result<CursorScreenPoint>
  {
    GdkDisplay *const display = gdk_display_get_default();
    if (display == nullptr)
    {
      return fail(Status::Failed, "gdk_display_get_default() returned null");
    }

    // GTK4 has no portable "where is the pointer on the desktop" call: the GDK API
    // is surface-relative by design, and Wayland deliberately never tells a client
    // its own surface's position. X11 does answer, and answering exactly is the
    // whole point of this function, so query the X server directly and fail
    // honestly elsewhere -- the caller keeps its DOM-coordinate fallback.
#if !defined(GDK_WINDOWING_X11)
    (void) display;
    return fail(Status::Unsupported, "cursor_screen_point needs the X11 backend (this build has no X11 support compiled in)");
#else
    if (!GDK_IS_X11_DISPLAY(display))
    {
      return fail(Status::Unsupported, "cursor_screen_point needs the X11 backend (Wayland does not expose global pointer position)");
    }

    ::Display *const xdisplay = gdk_x11_display_get_xdisplay(display);
    if (xdisplay == nullptr)
    {
      return fail(Status::Failed, "gdk_x11_display_get_xdisplay() returned null");
    }
    const ::Window root = DefaultRootWindow(xdisplay);
    ::Window root_return = 0;
    ::Window child_return = 0;
    int root_x = 0;
    int root_y = 0;
    int win_x = 0;
    int win_y = 0;
    unsigned int mask = 0;
    if (XQueryPointer(xdisplay, root, &root_return, &child_return, &root_x, &root_y, &win_x, &win_y, &mask) == False)
    {
      return fail(Status::Failed, "XQueryPointer found no pointer on the default screen");
    }

    CursorScreenPoint out{};
    out.x = static_cast<i32>(root_x);
    out.y = static_cast<i32>(root_y);

    // Pick the monitor containing the pointer so the caller can clamp a new window
    // onto it; fall back to the first monitor rather than reporting no display.
    if (auto displays = platform_get_displays(); displays.is_ok())
    {
      const Vec<DisplayInfo> &all = displays.unwrap();
      for (const DisplayInfo &candidate : all)
      {
        if (out.x >= candidate.x && out.x < candidate.x + candidate.width &&
            out.y >= candidate.y && out.y < candidate.y + candidate.height)
        {
          out.display = candidate;
          return out;
        }
      }
      if (!all.empty())
      {
        out.display = all.front();
      }
    }
    return out;
#endif
  }

  auto platform_get_displays() -> Result<Vec<DisplayInfo>>
  {
    return linux_collect_displays();
  }
} // namespace lavista::_internal
