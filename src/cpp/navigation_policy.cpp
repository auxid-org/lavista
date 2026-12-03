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

// The single navigation-policy decision (contract Phase 2b). Plain C++ -- NOT a module
// unit -- so it links into LaVista alongside the module TUs and is includable from the
// module-free ObjC++ macOS glue. See navigation_policy.hpp for the contract.

#include <navigation_policy.hpp>

namespace LaVista::nav_policy
{
  namespace
  {
    auto starts_with(std::string_view s, std::string_view prefix) -> bool
    {
      return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
    }

    // Does `url`'s origin match the SPA's own?
    //
    // For a scheme-style prefix that ends in '/' (linux "lavista-app://") this is a plain
    // prefix test -- anything after the scheme is the host, exactly as the pre-2b linux
    // allow-list matched. For an origin without a trailing '/' (win64
    // "https://lavista.bundle.invalid", macOS "http://127.0.0.1:<port>") the character
    // after the prefix must be an origin boundary ('/', '?', '#', or end of string), so a
    // look-alike host like "https://lavista.bundle.invalid.evil.com/" does NOT match.
    auto matches_spa_origin(std::string_view url, std::string_view prefix) -> bool
    {
      if (prefix.empty() || !starts_with(url, prefix))
      {
        return false;
      }
      if (prefix.back() == '/')
      {
        return true; // scheme://-style: the host follows and is not part of the match
      }
      if (url.size() == prefix.size())
      {
        return true;
      }
      const char c = url[prefix.size()];
      return c == '/' || c == '?' || c == '#';
    }

    // The authority (host[:port]) of an http(s) URL, or empty for anything else.
    auto http_authority(std::string_view url) -> std::string_view
    {
      std::string_view rest;
      if (starts_with(url, "http://"))
      {
        rest = url.substr(7);
      }
      else if (starts_with(url, "https://"))
      {
        rest = url.substr(8);
      }
      else
      {
        return {};
      }
      const auto slash = rest.find('/');
      return slash == std::string_view::npos ? rest : rest.substr(0, slash);
    }
  } // namespace

  auto is_external_web(std::string_view url) -> bool
  {
    return starts_with(url, "http://") || starts_with(url, "https://") || starts_with(url, "mailto:");
  }

  auto is_backend_asset_uri(std::string_view url) -> bool
  {
    const std::string_view authority = http_authority(url);
    if (authority.empty())
    {
      return false;
    }
    if (!starts_with(authority, "127.0.0.1:") && !starts_with(authority, "localhost:"))
    {
      return false;
    }
    // The path begins right after the authority in the original URL.
    std::string_view path;
    if (starts_with(url, "http://"))
    {
      path = url.substr(7 + authority.size());
    }
    else
    {
      path = url.substr(8 + authority.size());
    }
    return starts_with(path, "/_axiom_webview/") || starts_with(path, "/_axiom_file/");
  }

  auto is_titlebar_temp_file(std::string_view url) -> bool
  {
    if (!starts_with(url, "file://"))
    {
      return false;
    }
    const auto slash = url.find_last_of('/');
    if (slash == std::string_view::npos)
    {
      return false;
    }
    const std::string_view base = url.substr(slash + 1);
    return starts_with(base, "lavista-html-") && base.size() >= 5 &&
           base.compare(base.size() - 5, 5, ".html") == 0;
  }

  auto decide(const Context &ctx, NavKind kind, std::string_view url) -> Verdict
  {
    if (kind == NavKind::NewWindow)
    {
      // window.open / target=_blank. A blank open is the workbench's auxiliary
      // (floating-editor / process-explorer / issue-reporter) window; external links go
      // to the OS; anything else is a document the workbench opener should handle.
      if (url.empty() || url == "about:blank")
      {
        return Verdict::OpenNativePopup;
      }
      if (is_external_web(url))
      {
        return Verdict::OpenOsBrowser;
      }
      return Verdict::DispatchOpenUri;
    }

    // NavKind::TopLevel -- an in-place, main-frame page navigation.
    if (url.empty())
    {
      return Verdict::AllowInPlace; // engine no-op; nothing to intercept
    }
    if (matches_spa_origin(url, ctx.spa_origin_prefix))
    {
      return Verdict::AllowInPlace;
    }
    if (starts_with(url, "about:"))
    {
      return Verdict::AllowInPlace; // blank / initial document states
    }
    if (is_titlebar_temp_file(url))
    {
      return Verdict::AllowInPlace; // the host title bar's own generated file:// document
    }
    if (is_backend_asset_uri(url))
    {
      return Verdict::AllowInPlace; // media preview / webview routes over loopback (0c55397)
    }
    if (is_external_web(url))
    {
      return Verdict::OpenOsBrowser; // external http(s)/mailto leaves to the OS browser
    }
    // A dropped file:// (the navigation this policy exists to stop), or any unknown scheme,
    // top-level: refuse. Refusing beats navigating the whole workbench to a raw file.
    return Verdict::Deny;
  }

  auto verdict_token(Verdict verdict) -> const char *
  {
    switch (verdict)
    {
    case Verdict::AllowInPlace:
      return "allow-in-place";
    case Verdict::OpenNativePopup:
      return "open-native-popup";
    case Verdict::OpenOsBrowser:
      return "open-os-browser";
    case Verdict::DispatchOpenUri:
      return "dispatch-open-uri";
    case Verdict::Deny:
      return "deny";
    }
    return "deny";
  }
} // namespace LaVista::nav_policy
