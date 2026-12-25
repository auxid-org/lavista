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

#include <auxid/macros.hpp>

#include <utility>

import lavista;

AU_PROFILE(strict);

#if defined(_WIN32)
#  include <windows.h>
#endif

using namespace au;

auto run_app() -> Result<void>
{
  auto &logger = auxid::get_thread_logger();

  // The page is copied next to the executable at build time (see CMakeLists.txt).
  AU_TRY_VAR(exe, env::executable_path());
  const auto spa_dir = exe.parent_path() / "hello-lavista-spa";

  LaVista::WindowCreateOptions win_opts;
  win_opts.title = "Hello LaVista";
  win_opts.spa_bundle_path = String(spa_dir.string().c_str());
  win_opts.icon_path = String((spa_dir / "logo-mark.png").string().c_str());
  win_opts.width = 800;
  win_opts.height = 600;

  AU_TRY_VAR(window, LaVista::create_window(win_opts));

  // Event-driven loop: wait_for_events blocks between frames so an idle window
  // uses ~no CPU. (An app that renders every frame would omit it and spin instead.)
  while (LaVista::update_window(window))
  {
    LaVista::wait_for_events(window);
  }

  AU_TRY_DISCARD(LaVista::destroy_window(window));

  return {};
}

auto app_main(int argc, char *argv[]) -> int
{
  auxid::MainThreadGuard _main_thread_guard;

  auto &logger = auxid::get_thread_logger();
  const auto result = run_app();
  if (result.is_err())
  {
    logger.error("Application failed to run with error: {}", result.unwrap_err());
    return 1;
  }
  return 0;
}

#if defined(_WIN32)
auto WINAPI WinMain(HINSTANCE h_instance, HINSTANCE h_prev_instance, LPSTR lp_cmd_line, int n_show_cmd) -> int
{
  (void) h_instance;
  (void) h_prev_instance;
  (void) lp_cmd_line;
  (void) n_show_cmd;
  return app_main(0, nullptr);
}
#else
auto main(int argc, char *argv[]) -> int
{
  (void) argc;
  (void) argv;
  return app_main(argc, argv);
}
#endif
