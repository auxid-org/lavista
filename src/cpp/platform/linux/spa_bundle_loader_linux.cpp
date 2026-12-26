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

module lavista.internal;

AU_PROFILE(trusted, "WebKitGTK is a C library with raw handles");

extern "C"
{
  extern const unsigned char lavista_embedded_bundle_start[] __attribute__((weak));
  extern const unsigned char lavista_embedded_bundle_end[] __attribute__((weak));
}

namespace lavista::_internal
{
  auto load_spa_bundle_into_webview(Window window, webview_t w, const filesystem::Path &index_html,
                                    const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    // Serve the bundle over the custom lavista-app URI scheme (registered at window
    // creation in window_platform_linux) instead of inlining via file://, so the SPA
    // loads from a stable secure origin and the navigation carries the query string
    // the page reads at boot. For development the handler reads
    // spa_bundle_dir; packaged builds read the active in-memory BundlePack.
    window_ptr(window)->spa_bundle_dir = bundle_dir_abs;

    const String entry_name(index_html.filename().generic_string().c_str());
    String url = String(SPA_APP_SCHEME) + "://" + SPA_APP_HOST + "/" + entry_name;
    if (!spa_query.empty())
    {
      url += (spa_query.c_str()[0] == '?') ? spa_query : (String("?") + spa_query);
    }
    return webview_error_to_result(webview_navigate(w, url.c_str()), "webview_navigate(spa bundle)");
  }

  auto platform_load_embedded_bundle() -> Result<BundlePackView>
  {
    const auto *const start = lavista_embedded_bundle_start;
    const auto *const end = lavista_embedded_bundle_end;
    if (start == nullptr || end == nullptr || end <= start)
    {
      return fail(Status::NotFound, "no embedded LaVista ELF bundle (dev build serves the SPA from disk)");
    }
    return BundlePackView{Span<const u8>(start, static_cast<usize>(end - start))};
  }
} // namespace lavista::_internal
