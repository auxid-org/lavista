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

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <cstdlib>
#include <utility>

module lavista.internal;

AU_PROFILE(trusted, "reads the bundle that is linked into the program through the Windows API");

namespace lavista::_internal
{
  auto load_spa_bundle_into_webview(Window window, webview_t w, const filesystem::Path &index_html,
                                    const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    // How the SPA origin (https://lavista.bundle.invalid/*) is served, in order:
    //   1. Embedded pack set  -> worker-aware WebResourceRequested from the pack.
    //   2. LAVISTA_WEBRESOURCE_INTERCEPT (dev) -> same handler, disk-backed.
    //   3. Default             -> SetVirtualHostNameToFolderMapping (folder).
    // All three navigate to the same vhost URL, so page origin and Trusted Types
    // are identical.
    auto map_result = [&]() -> Result<void> {
      if (active_bundle_pack() != nullptr)
      {
        return serve_webresource_from_pack(w);
      }
      char *intercept = nullptr;
      std::size_t intercept_length = 0;
      const auto intercept_error =
        _dupenv_s(&intercept, &intercept_length, "LAVISTA_WEBRESOURCE_INTERCEPT");
      const bool use_intercept =
        intercept_error == 0 && intercept != nullptr && intercept[0] != '\0' && intercept[0] != '0';
      std::free(intercept);
      return use_intercept ? setup_webresource_interception(w, bundle_dir_abs)
                           : map_webview2_spa_virtual_host(w, bundle_dir_abs);
    }();
    if (map_result.is_err())
    {
      return fail(std::move(map_result.unwrap_err()));
    }

    const String entry_name(index_html.filename().generic_string().c_str());
    String vhost_url = String("https://") + SPA_VIRTUAL_HOST_NAME + "/" + entry_name;
    if (!spa_query.empty())
    {
      vhost_url += (spa_query.c_str()[0] == '?') ? spa_query : (String("?") + spa_query);
    }
    // Navigated later, from the app's event loop (see Window_T::pending_spa_url), so that
    // functions the app binds after Window::create returns exist before the page runs.
    window_ptr(window)->pending_spa_url = std::move(vhost_url);
    return {};
  }
} // namespace lavista::_internal
