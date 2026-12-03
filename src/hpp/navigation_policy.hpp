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

// One navigation-policy model, shared by all three engines (contract Phase 2b,
// packages/LaVista/docs/CONTRACT.md section 3.3).
//
// The workbench must make the SAME decision about a navigation regardless of platform:
// its own routes stay in-app, external http(s)/mailto leaves to the OS browser, a
// file-drop navigation is refused, window.open('about:blank') becomes a real native
// window, and anything else is handed back to the workbench opener. Before Phase 2b that
// decision was implemented three different ways (a WebKitGTK decide-policy allow-list on
// linux, a WebView2 NewWindowRequested handler on win64, and NOTHING on macOS -- WebKit
// default-allowed every navigation). This header is the single decision; each platform's
// engine hook is reduced to feeding it a (url, kind) pair and acting on the verdict.
//
// Deliberately dependency-free (only <string>/<string_view>): it is included by the
// `lavista.internal` module TUs (win64/linux), the `lavista` module TU
// (window_management, for the QA verdict binding) AND the module-free ObjC++ macOS glue
// (window_platform_macos.mm). A LaVista/au type here would not be usable from the last.

#include <string>
#include <string_view>

namespace LaVista::nav_policy
{
  // The two navigation shapes the engines report. A single top-level page navigation
  // (address-bar-style, main frame) vs. a request for a NEW window/tab
  // (window.open / target=_blank / the engine "create"/NewWindowRequested event).
  enum class NavKind
  {
    TopLevel,  // in-place, main-frame page navigation
    NewWindow, // window.open / target=_blank / engine new-window request
  };

  // What the engine hook must do with the navigation. Exactly one applies.
  enum class Verdict
  {
    AllowInPlace,    // let the engine proceed with the navigation in the current view
    OpenNativePopup, // build an auxiliary native window (blank / about:blank aux windows)
    OpenOsBrowser,   // hand http(s)/mailto to the OS default handler; cancel the in-app nav
    DispatchOpenUri, // forward the URI to the SPA as a `lavista-open-uri` event
    Deny,            // refuse the navigation (file:// drop, unknown-scheme top-level)
  };

  // Per-platform inputs the shared decision needs. Today that is only the SPA's own
  // origin, which is where the three platforms genuinely differ:
  //   win64  "https://lavista.bundle.invalid"  (WebView2 virtual host)
  //   linux  "lavista-app://"                   (registered secure app scheme; host follows)
  //   macos  "http://127.0.0.1:<spa_port>"      (loopback SPA server origin)
  // A navigation whose origin is the SPA's own is always allowed in place -- boot, the
  // splash, and the legitimate Open Folder / Open Workspace re-navigations all live there.
  struct Context
  {
    std::string_view spa_origin_prefix;
  };

  // The single decision. Pure and total: same inputs -> same verdict on every platform.
  auto decide(const Context &ctx, NavKind kind, std::string_view url) -> Verdict;

  // Stable token for a verdict (e.g. "allow-in-place"), used by the contract gate's
  // direct-assertion binding and any diagnostic logging. Never returns nullptr.
  auto verdict_token(Verdict verdict) -> const char *;

  // --- Predicates the decision is built from (exposed for reuse + unit/gate assertions) ---

  // The workbench's OWN asset routes, served over loopback HTTP by the desktop backend:
  // 127.0.0.1/localhost (any port) with a path under /_axiom_webview/ or /_axiom_file/.
  // A VS Code webview (image/media preview, notebook renderers, webview-backed extension
  // UIs) loads its document from one of these; they must stay in-app. Matched on loopback
  // host PLUS the backend's reserved path prefixes -- a host check alone would allow every
  // local service, a path check alone would let any origin serve a look-alike URL. This is
  // the class of bug LaVista 0c55397 fixed (opening a PNG opened the OS browser on linux).
  auto is_backend_asset_uri(std::string_view url) -> bool;

  // The host-drawn title bar's own generated document: a file:// page named
  // /<tmp>/lavista-html-<tick>.html by load_inline_html_into_webview. The ONLY file://
  // navigation that is allowed -- every other file:// (e.g. a dropped file) is refused.
  auto is_titlebar_temp_file(std::string_view url) -> bool;

  // An external web/mail navigation (http://, https://, mailto:) -- routed to the OS.
  auto is_external_web(std::string_view url) -> bool;
} // namespace LaVista::nav_policy
