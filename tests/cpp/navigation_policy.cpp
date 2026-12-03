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

#include <navigation_policy.hpp>

#include <array>
#include <string_view>

import auxid;
import auxid.test;

using namespace au;

namespace
{
  namespace np = LaVista::nav_policy;

  struct NavigationPolicyBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override
    {
      return "navigation_policy";
    }

    auto declare_tests() -> void override
    {
      add_test("verdict_tokens", [this] { return verdict_tokens(); });
      add_test("decide_win64_origin", [this] { return decide_win64_origin(); });
      add_test("decide_linux_origin", [this] { return decide_linux_origin(); });
      add_test("decide_macos_origin", [this] { return decide_macos_origin(); });
      add_test("decide_file_drops_and_titlebar", [this] { return decide_file_drops_and_titlebar(); });
      add_test("decide_backend_asset_uris", [this] { return decide_backend_asset_uris(); });
      add_test("decide_about_empty_and_unknown", [this] { return decide_about_empty_and_unknown(); });
      add_test("predicates_direct", [this] { return predicates_direct(); });
      add_test("upper_and_mixed_case_schemes", [this] { return upper_and_mixed_case_schemes(); });
      add_test("backend_asset_authority_lookalikes", [this] { return backend_asset_authority_lookalikes(); });
    }

    auto check_verdict(const np::Context &ctx, np::NavKind kind, std::string_view url, np::Verdict expected,
                       const char *desc) -> bool
    {
      const np::Verdict actual = np::decide(ctx, kind, url);
      if (actual == expected)
      {
        return true;
      }
      return check_eq(String(np::verdict_token(actual)), String(np::verdict_token(expected)), desc);
    }

    auto verdict_tokens() -> bool
    {
      const std::array<np::Verdict, 5> verdicts = {
          np::Verdict::AllowInPlace, np::Verdict::OpenNativePopup, np::Verdict::OpenOsBrowser,
          np::Verdict::DispatchOpenUri, np::Verdict::Deny,
      };
      std::array<const char *, 5> tokens{};
      for (usize i = 0; i < verdicts.size(); ++i)
      {
        tokens[i] = np::verdict_token(verdicts[i]);
        if (!check(tokens[i] != nullptr, "verdict_token returns non-null"))
        {
          return false;
        }
        if (!check(std::string_view(tokens[i]).size() > 0, "verdict_token is non-empty"))
        {
          return false;
        }
      }

      for (usize i = 0; i < verdicts.size(); ++i)
      {
        for (usize j = i + 1; j < verdicts.size(); ++j)
        {
          if (!check_neq(String(tokens[i]), String(tokens[j]), "verdict tokens are distinct"))
          {
            return false;
          }
        }
      }

      return check_eq(String(tokens[0]), String("allow-in-place"), "AllowInPlace token") &&
             check_eq(String(tokens[1]), String("open-native-popup"), "OpenNativePopup token") &&
             check_eq(String(tokens[2]), String("open-os-browser"), "OpenOsBrowser token") &&
             check_eq(String(tokens[3]), String("dispatch-open-uri"), "DispatchOpenUri token") &&
             check_eq(String(tokens[4]), String("deny"), "Deny token");
    }

    auto decide_win64_origin() -> bool
    {
      const np::Context ctx{"https://lavista.bundle.invalid"};

      // AllowInPlace: SPA origin (exact, path, query, hash) + titlebar + backend asset + about:blank + empty
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid", np::Verdict::AllowInPlace,
                         "win64 bare origin"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid/index.html",
                         np::Verdict::AllowInPlace, "win64 origin + path"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid?folder=C%3A%5Cwork",
                         np::Verdict::AllowInPlace, "win64 origin + query"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid#main", np::Verdict::AllowInPlace,
                         "win64 origin + hash"))
        return false;

      // Prefix-confusion look-alikes must NOT match SPA origin
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid.evil.com/",
                         np::Verdict::OpenOsBrowser, "win64 prefix confusion .evil.com"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid-other.com/index.html",
                         np::Verdict::OpenOsBrowser, "win64 prefix confusion -other.com"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid:8443/index.html",
                         np::Verdict::OpenOsBrowser, "win64 different port"))
        return false;

      // OpenOsBrowser
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://example.com/", np::Verdict::OpenOsBrowser,
                         "win64 top-level http"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://example.com/docs", np::Verdict::OpenOsBrowser,
                         "win64 top-level https"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "mailto:dev@example.com", np::Verdict::OpenOsBrowser,
                         "win64 top-level mailto"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "https://example.com/docs", np::Verdict::OpenOsBrowser,
                         "win64 new-window https"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "mailto:dev@example.com", np::Verdict::OpenOsBrowser,
                         "win64 new-window mailto"))
        return false;

      // OpenNativePopup
      if (!check_verdict(ctx, np::NavKind::NewWindow, "", np::Verdict::OpenNativePopup, "win64 new-window empty"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "about:blank", np::Verdict::OpenNativePopup,
                         "win64 new-window about:blank"))
        return false;

      // DispatchOpenUri
      if (!check_verdict(ctx, np::NavKind::NewWindow, "axiom://open/readme.md", np::Verdict::DispatchOpenUri,
                         "win64 new-window custom URI"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "file:///C:/work/file.txt", np::Verdict::DispatchOpenUri,
                         "win64 new-window file URI"))
        return false;

      // Deny
      return check_verdict(ctx, np::NavKind::TopLevel, "file:///C:/work/dropped.txt", np::Verdict::Deny,
                           "win64 top-level file drop") &&
             check_verdict(ctx, np::NavKind::TopLevel, "ftp://example.com/file.zip", np::Verdict::Deny,
                           "win64 top-level unknown scheme");
    }

    auto decide_linux_origin() -> bool
    {
      const np::Context ctx{"lavista-app://"};

      // AllowInPlace
      if (!check_verdict(ctx, np::NavKind::TopLevel, "lavista-app://bundle", np::Verdict::AllowInPlace,
                         "linux origin bare"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "lavista-app://bundle/index.html?folder=/home/u/ws",
                         np::Verdict::AllowInPlace, "linux origin path+query"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "about:blank", np::Verdict::AllowInPlace,
                         "linux top-level about:blank"))
        return false;

      // OpenNativePopup
      if (!check_verdict(ctx, np::NavKind::NewWindow, "", np::Verdict::OpenNativePopup, "linux new-window empty"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "about:blank", np::Verdict::OpenNativePopup,
                         "linux new-window about:blank"))
        return false;

      // OpenOsBrowser
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://example.org/", np::Verdict::OpenOsBrowser,
                         "linux top-level https"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://example.org/", np::Verdict::OpenOsBrowser,
                         "linux top-level http"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "mailto:info@example.org", np::Verdict::OpenOsBrowser,
                         "linux top-level mailto"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "http://example.org/", np::Verdict::OpenOsBrowser,
                         "linux new-window http"))
        return false;

      // DispatchOpenUri
      if (!check_verdict(ctx, np::NavKind::NewWindow, "lavista-app://bundle/doc", np::Verdict::DispatchOpenUri,
                         "linux new-window app URI"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "vscode-file://vscode-app/index.html",
                         np::Verdict::DispatchOpenUri, "linux new-window custom URI"))
        return false;

      // Deny
      return check_verdict(ctx, np::NavKind::TopLevel, "file:///home/u/dropped.png", np::Verdict::Deny,
                           "linux top-level file drop") &&
             check_verdict(ctx, np::NavKind::TopLevel, "https://lavista.bundle.invalid/index.html",
                           np::Verdict::OpenOsBrowser, "linux rejects win64 origin as external") &&
             check_verdict(ctx, np::NavKind::TopLevel, "custom://something", np::Verdict::Deny,
                           "linux top-level unknown scheme");
    }

    auto decide_macos_origin() -> bool
    {
      const np::Context ctx{"http://127.0.0.1:43210"};

      // AllowInPlace
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:43210", np::Verdict::AllowInPlace,
                         "macos bare origin"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:43210/index.html?ws=1",
                         np::Verdict::AllowInPlace, "macos origin + path + query"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:43210#frag", np::Verdict::AllowInPlace,
                         "macos origin + hash"))
        return false;

      // Port prefix confusion must NOT match SPA origin
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:432100/index.html", np::Verdict::OpenOsBrowser,
                         "macos port prefix confusion"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:9999/other", np::Verdict::OpenOsBrowser,
                         "macos different loopback port non-asset"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:43210.evil.com/", np::Verdict::OpenOsBrowser,
                         "macos origin suffix confusion"))
        return false;

      // OpenNativePopup
      if (!check_verdict(ctx, np::NavKind::NewWindow, "about:blank", np::Verdict::OpenNativePopup,
                         "macos new-window about:blank"))
        return false;

      // OpenOsBrowser
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://apple.com", np::Verdict::OpenOsBrowser,
                         "macos top-level https"))
        return false;
      if (!check_verdict(ctx, np::NavKind::NewWindow, "mailto:hi@apple.com", np::Verdict::OpenOsBrowser,
                         "macos new-window mailto"))
        return false;

      // DispatchOpenUri
      if (!check_verdict(ctx, np::NavKind::NewWindow, "axiom://workspace", np::Verdict::DispatchOpenUri,
                         "macos new-window custom URI"))
        return false;

      // Deny
      return check_verdict(ctx, np::NavKind::TopLevel, "file:///Users/dev/photo.png", np::Verdict::Deny,
                           "macos top-level file drop") &&
             check_verdict(ctx, np::NavKind::TopLevel, "gopher://old.example", np::Verdict::Deny,
                           "macos top-level unknown scheme");
    }

    auto decide_file_drops_and_titlebar() -> bool
    {
      const np::Context ctx{"https://lavista.bundle.invalid"};

      // Titlebar temp files are allowed top-level
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///tmp/lavista-html-12345.html", np::Verdict::AllowInPlace,
                         "titlebar temp file unix"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///var/folders/ab/c/T/lavista-html-999.html",
                         np::Verdict::AllowInPlace, "titlebar temp file macOS tmp"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///C:/Users/dev/AppData/Local/Temp/lavista-html-42.html",
                         np::Verdict::AllowInPlace, "titlebar temp file win64"))
        return false;

      // Dropped files and look-alikes must be denied top-level
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///tmp/index.html", np::Verdict::Deny,
                         "file:// non-titlebar html"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///tmp/lavista-html-12345.htm", np::Verdict::Deny,
                         "file:// wrong extension"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///tmp/lavista-html-12345.html.txt", np::Verdict::Deny,
                         "file:// trailing suffix"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "file:///tmp/evil-lavista-html-12345.html", np::Verdict::Deny,
                         "file:// basename prefix mismatch"))
        return false;
      return check_verdict(ctx, np::NavKind::TopLevel, "file:///Users/dev/notes.txt", np::Verdict::Deny,
                           "file:// regular file drop");
    }

    auto decide_backend_asset_uris() -> bool
    {
      const np::Context ctx{"lavista-app://"};

      // Valid loopback asset URIs stay in-place regardless of platform SPA prefix
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:50001/_axiom_webview/index.html",
                         np::Verdict::AllowInPlace, "127.0.0.1 _axiom_webview"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://localhost:50001/_axiom_file/img/logo.png",
                         np::Verdict::AllowInPlace, "localhost _axiom_file"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://127.0.0.1:8443/_axiom_webview/render.js",
                         np::Verdict::AllowInPlace, "https 127.0.0.1 _axiom_webview"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "https://localhost:8443/_axiom_file/a.pdf",
                         np::Verdict::AllowInPlace, "https localhost _axiom_file"))
        return false;

      // Look-alikes that must NOT match backend asset URIs (must leave to OS browser)
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://example.com/_axiom_webview/index.html",
                         np::Verdict::OpenOsBrowser, "other host with _axiom_webview path"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://192.168.1.10:8080/_axiom_file/a.png",
                         np::Verdict::OpenOsBrowser, "non-loopback IP with _axiom_file path"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:50001/other/index.html",
                         np::Verdict::OpenOsBrowser, "loopback with non-reserved path"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://localhost:50001/_axiom_webview_other/index.html",
                         np::Verdict::OpenOsBrowser, "loopback with prefix-confused path 1"))
        return false;
      if (!check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:50001/_axiom_file2/a.png",
                         np::Verdict::OpenOsBrowser, "loopback with prefix-confused path 2"))
        return false;
      return check_verdict(ctx, np::NavKind::TopLevel, "http://127.0.0.1:50001/_axiom_webview",
                           np::Verdict::OpenOsBrowser, "loopback missing trailing slash on reserved prefix");
    }

    auto decide_about_empty_and_unknown() -> bool
    {
      const np::Context empty_ctx{""};

      if (!check_verdict(empty_ctx, np::NavKind::TopLevel, "", np::Verdict::AllowInPlace, "top-level empty URL"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::NewWindow, "", np::Verdict::OpenNativePopup, "new-window empty URL"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::TopLevel, "about:blank", np::Verdict::AllowInPlace,
                         "top-level about:blank"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::TopLevel, "about:srcdoc", np::Verdict::AllowInPlace,
                         "top-level about:srcdoc"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::NewWindow, "about:blank", np::Verdict::OpenNativePopup,
                         "new-window about:blank"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::TopLevel, "javascript:void(0)", np::Verdict::Deny,
                         "top-level javascript scheme"))
        return false;
      if (!check_verdict(empty_ctx, np::NavKind::TopLevel, "data:text/plain,hello", np::Verdict::Deny,
                         "top-level data scheme"))
        return false;
      return check_verdict(empty_ctx, np::NavKind::NewWindow, "custom://open", np::Verdict::DispatchOpenUri,
                           "new-window unknown scheme");
    }

    auto predicates_direct() -> bool
    {
      return check(np::is_external_web("http://example.com"), "is_external_web http") &&
             check(np::is_external_web("https://example.com"), "is_external_web https") &&
             check(np::is_external_web("mailto:a@b.com"), "is_external_web mailto") &&
             check_not(np::is_external_web("file:///tmp/a"), "is_external_web rejects file") &&
             check_not(np::is_external_web("about:blank"), "is_external_web rejects about") &&
             check_not(np::is_external_web("lavista-app://bundle"), "is_external_web rejects lavista-app") &&
             check_not(np::is_external_web(""), "is_external_web rejects empty") &&
             check(np::is_titlebar_temp_file("file:///tmp/lavista-html-1.html"), "is_titlebar_temp_file valid") &&
             check_not(np::is_titlebar_temp_file("file:///tmp/a.html"), "is_titlebar_temp_file rejects other") &&
             check_not(np::is_titlebar_temp_file("https://x/lavista-html-1.html"),
                       "is_titlebar_temp_file rejects https") &&
             check(np::is_backend_asset_uri("http://127.0.0.1:1234/_axiom_webview/x"),
                   "is_backend_asset_uri valid 127.0.0.1") &&
             check(np::is_backend_asset_uri("http://localhost:1234/_axiom_file/x"),
                   "is_backend_asset_uri valid localhost") &&
             check_not(np::is_backend_asset_uri("http://example.com/_axiom_webview/x"),
                       "is_backend_asset_uri rejects other host") &&
             check_not(np::is_backend_asset_uri("http://127.0.0.1:1234/other/x"),
                       "is_backend_asset_uri rejects other path");
    }

    auto upper_and_mixed_case_schemes() -> bool
    {
      // Per RFC 3986 and navigation_policy.hpp docs, schemes are case-insensitive.
      const np::Context win_ctx{"https://lavista.bundle.invalid"};
      const np::Context linux_ctx{"lavista-app://"};

      return check_verdict(win_ctx, np::NavKind::TopLevel, "HTTP://example.com/", np::Verdict::OpenOsBrowser,
                           "uppercase HTTP:// top-level") &&
             check_verdict(win_ctx, np::NavKind::TopLevel, "HTTPS://example.com/", np::Verdict::OpenOsBrowser,
                           "uppercase HTTPS:// top-level") &&
             check_verdict(win_ctx, np::NavKind::TopLevel, "MailTo:user@example.com", np::Verdict::OpenOsBrowser,
                           "mixed-case MailTo: top-level") &&
             check_verdict(win_ctx, np::NavKind::NewWindow, "Https://example.com/", np::Verdict::OpenOsBrowser,
                           "mixed-case Https:// new-window") &&
             check_verdict(win_ctx, np::NavKind::NewWindow, "ABOUT:blank", np::Verdict::OpenNativePopup,
                           "uppercase ABOUT:blank new-window") &&
             check_verdict(win_ctx, np::NavKind::TopLevel, "About:blank", np::Verdict::AllowInPlace,
                           "mixed-case About:blank top-level") &&
             check_verdict(win_ctx, np::NavKind::TopLevel, "FILE:///tmp/lavista-html-1.html", np::Verdict::AllowInPlace,
                           "uppercase FILE:// titlebar temp") &&
             check_verdict(win_ctx, np::NavKind::TopLevel, "HTTPS://lavista.bundle.invalid/index.html",
                           np::Verdict::AllowInPlace, "uppercase HTTPS:// win64 SPA origin") &&
             check_verdict(linux_ctx, np::NavKind::TopLevel, "LAVISTA-APP://bundle/index.html",
                           np::Verdict::AllowInPlace, "uppercase LAVISTA-APP:// linux SPA origin");
    }

    auto backend_asset_authority_lookalikes() -> bool
    {
      // Per navigation_policy.hpp, only loopback 127.0.0.1/localhost may match;
      // userinfo or domain suffixes sharing the prefix must NOT match.
      return check_not(np::is_backend_asset_uri("http://127.0.0.1:8080@evil.com/_axiom_webview/a.png"),
                       "userinfo @evil.com must not match loopback asset URI") &&
             check_not(np::is_backend_asset_uri("http://localhost:8080.evil.com/_axiom_file/a.png"),
                       "localhost:8080.evil.com suffix must not match loopback asset URI") &&
             check_not(np::is_backend_asset_uri("http://127.0.0.1:/_axiom_webview/a.png"),
                       "an empty port must not match") &&
             check_not(np::is_backend_asset_uri("http://127.0.0.1:123456/_axiom_webview/a.png"),
                       "a six-digit port must not match") &&
             check_not(np::is_backend_asset_uri("http://127.0.0.1:8080?/_axiom_webview/a.png"),
                       "the asset path must come straight after the authority, not in the query") &&
             check(np::is_backend_asset_uri("HTTP://LOCALHOST:8080/_axiom_file/a.png"),
                   "scheme and host match case-insensitively") &&
             check(np::is_backend_asset_uri("http://127.0.0.1:65535/_axiom_webview/a.png"),
                   "a real loopback asset URI still matches");
    }
  };

  const test::AutoRegister<NavigationPolicyBlock> _registered;
} // namespace
