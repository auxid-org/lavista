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


// IAVis inside a LaVista window. IAVis' WebGPU cube sample, built to WebAssembly, runs in the
// page; this host serves the page, puts the frame rate the page reports into the window title,
// and tells the page which shadow setting to start with (--no-shadows turns them off).
//
// The IAVis web files are not in this repository: build-iavis-web.sh builds them from a pinned
// IAVis commit into spa/iavis/. Without them the page says so and how to build them.

#include <auxid/macros.hpp>

#include <cstring>
#include <string>
#include <utility>

import lavista;

#if defined(_WIN32)
#  include <windows.h>
#endif

using namespace au;

namespace
{
  // The first element of a binding's JSON argument array when it is a plain number, as the page
  // sends the frame rate. Anything else reads as 0.
  auto first_number_arg(const String &args) -> i32
  {
    const char *p = args.c_str();
    while (*p == '[' || *p == ' ')
    {
      ++p;
    }
    i32 value = 0;
    while (*p >= '0' && *p <= '9')
    {
      value = value * 10 + (*p - '0');
      ++p;
    }
    return value;
  }
} // namespace

auto run_app(bool shadows) -> Result<void>
{
  // The page is copied next to the executable at build time (see CMakeLists.txt).
  AU_TRY_VAR(exe, env::executable_path());
  const auto spa_dir = exe.parent_path() / "iavis-cube-spa";

  LaVista::WindowCreateOptions win_opts;
  win_opts.title = "IAVis on LaVista";
  win_opts.spa_bundle_path = String(spa_dir.string().c_str());
  win_opts.icon_path = String((spa_dir / "logo-mark.png").string().c_str());
  win_opts.width = 1024;
  win_opts.height = 720;

  AU_TRY_VAR(window, LaVista::create_window(win_opts));

  // Page -> C++: the page calls cube_settings() once, before it starts IAVis.
  AU_TRY_DISCARD(LaVista::bind_window_function(window, "cube_settings", [shadows](const String &) -> String {
    return shadows ? String("{\"shadows\":true}") : String("{\"shadows\":false}");
  }));

  // Page -> C++, no reply: about once a second the page sends its frame rate, and the title shows it.
  AU_TRY_DISCARD(LaVista::bind_window_event(window, "cube_fps", [window](const String &args) {
    String title("IAVis on LaVista  ");
    title += String(std::to_string(first_number_arg(args)).c_str());
    title += " fps";
    (void) LaVista::set_window_title(window, title);
  }));

  // The page draws with requestAnimationFrame inside the webview, so the host loop can still
  // sleep between events.
  while (LaVista::update_window(window))
  {
    LaVista::wait_for_events(window);
  }

  AU_TRY_DISCARD(LaVista::destroy_window(window));
  return {};
}

auto app_main(bool shadows) -> int
{
  auxid::MainThreadGuard _main_thread_guard;

  const auto result = run_app(shadows);
  if (result.is_err())
  {
    auxid::get_thread_logger().error("IAVis on LaVista failed: {}", result.unwrap_err());
    return 1;
  }
  return 0;
}

#if defined(_WIN32)
auto WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR lp_cmd_line, int) -> int
{
  return app_main(lp_cmd_line == nullptr || std::strstr(lp_cmd_line, "--no-shadows") == nullptr);
}
#else
auto main(int argc, char *argv[]) -> int
{
  bool shadows = true;
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--no-shadows") == 0)
    {
      shadows = false;
    }
  }
  return app_main(shadows);
}
#endif
