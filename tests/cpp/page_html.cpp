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

import auxid;
import auxid.test;
import lavista.internal;

AU_PROFILE(strict);

using namespace au;

namespace
{
  namespace li = LaVista::_internal;

  struct PageHtmlBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override { return "page_html"; }

    auto declare_tests() -> void override
    {
      add_test("base64", [this] { return base64(); });
      add_test("file_urls", [this] { return file_urls(); });
      add_test("mime_types", [this] { return mime_types(); });
      add_test("spa_base", [this] { return spa_base(); });
      add_test("spa_root_paths", [this] { return spa_root_paths(); });
      add_test("titlebar", [this] { return titlebar(); });
      add_test("resize", [this] { return resize(); });
    }

    // The examples of RFC 4648, and bytes above 127.
    auto base64() -> bool
    {
      return check_eq(li::base64_encode(""), String(""), "empty") &&
             check_eq(li::base64_encode("f"), String("Zg=="), "one byte") &&
             check_eq(li::base64_encode("fo"), String("Zm8="), "two bytes") &&
             check_eq(li::base64_encode("foo"), String("Zm9v"), "three bytes") &&
             check_eq(li::base64_encode("foobar"), String("Zm9vYmFy"), "six bytes") &&
             check_eq(li::base64_encode("\xff\xfe\xfd\xfc"), String("//79/A=="), "high bytes");
    }

    auto file_urls() -> bool
    {
      return check_eq(li::file_url_of("/tmp/a-b_c.html"), String("file:///tmp/a-b_c.html"), "plain") &&
             check_eq(li::file_url_of("/a b#c?d"), String("file:///a%20b%23c%3Fd"), "space, # and ?") &&
             check_eq(li::file_url_of("/100%20/\"x\""), String("file:///100%2520/%22x%22"), "% and quotes") &&
             check_eq(li::file_url_of("/\xc3\xa4"), String("file:///%C3%A4"), "UTF-8") &&
             check_eq(li::file_url_of("C:/Users/x"), String("file:///C:/Users/x"), "a drive of Windows");
    }

    auto mime_types() -> bool
    {
      return check_eq(li::image_mime_of("/a/icon.PNG"), StringView("image/png"), "upper case") &&
             check_eq(li::image_mime_of("icon.jpeg"), StringView("image/jpeg"), "jpeg") &&
             check_eq(li::image_mime_of("png"), StringView("application/octet-stream"), "no extension");
    }

    auto spa_base() -> bool
    {
      const StringView base = "file:///app";
      return check_eq(li::rewrite_spa_html("<html><head><title>x</title></head>", base),
                      String("<html><head><base href=\"file:///app/\"><title>x</title></head>"), "after <head>") &&
             check_eq(li::rewrite_spa_html("<head lang=\"en\">", base),
                      String("<head lang=\"en\"><base href=\"file:///app/\">"), "a head with attributes") &&
             check_eq(li::rewrite_spa_html("<header>x</header>", base), String("<header>x</header>"),
                      "a header is not a head") &&
             check_eq(li::rewrite_spa_html("<head", base), String("<head"), "a page that ends in the tag") &&
             check_eq(li::rewrite_spa_html("<head>", "file:///a&copy"),
                      String("<head><base href=\"file:///a&amp;copy/\">"), "& in the path");
    }

    auto spa_root_paths() -> bool
    {
      const StringView base = "file:///app";
      return check_eq(li::rewrite_spa_html("<a href=\"/x\"><img src=\"/y\"><a href=\"/\">", base),
                      String("<a href=\"x\"><img src=\"y\"><a href=\"\">"), "root paths") &&
             check_eq(li::rewrite_spa_html("<a href=\"//host/x\"><a href=\"y\"><a href=\"", base),
                      String("<a href=\"//host/x\"><a href=\"y\"><a href=\""), "what stays") &&
             check_eq(li::rewrite_spa_html("[0,&quot;/a&quot;],[0,&quot;b&quot;]", base),
                      String("[0,&quot;a&quot;],[0,&quot;b&quot;]"), "Astro properties");
    }

    auto titlebar() -> bool
    {
      const String full = li::titlebar_html(
          li::TitlebarLook{
              .title = "<b>\"&\"</b>", .theme = "neon", .menu_button = true, .background = "#111", .text = "red;\"x"},
          "foo", "image/png");
      const String plain = li::titlebar_html(li::TitlebarLook{.title = "t", .menu_button = false}, "foo", "image/png");
      return check(full.find("&lt;b&gt;&quot;&amp;&quot;&lt;/b&gt;</span>") != String::npos, "escaped title") &&
             check(full.find("class=\"lavista-tb-root lavista-tb-theme-neon\"") != String::npos, "theme") &&
             check(full.find(" style=\"--tb-bg:#111;--tb-fg:red;&quot;x;--tb-fg-title:red;&quot;x;\">") != String::npos,
                   "colors") &&
             check(full.find("data:image/png;base64,Zm9v\"") != String::npos, "icon") &&
             check(full.find("LaVista_Menu") != String::npos, "menu button") &&
             check(plain.find("lavista-tb-root lavista-tb-theme-glass\">") != String::npos, "default look") &&
             check(plain.find("LaVista_Menu") == String::npos, "no menu button") &&
             check(full.find("_placeholder>") == String::npos && plain.find("_placeholder>") == String::npos,
                   "nothing left to fill in");
    }

    auto resize() -> bool
    {
      li::RgbaImage image;
      image.width = 2;
      image.height = 1;
      for (u8 i = 0; i < 8; ++i)
      {
        image.pixels.push_back(i);
      }
      const li::RgbaImage larger = li::resize_nearest(image, 4, 2);
      const li::RgbaImage smaller = li::resize_nearest(image, 1, 1);
      return check_eq(larger.pixels.size(), usize{32}, "size") && check_eq(larger.pixels[4], u8{0}, "first pixel twice") &&
             check_eq(larger.pixels[8], u8{4}, "second pixel") && check_eq(larger.pixels[31], u8{7}, "last byte") &&
             check_eq(smaller.pixels.size(), usize{4}, "smaller") &&
             check(li::resize_nearest(image, 0, 5).pixels.empty(), "no width") &&
             check(li::resize_nearest(li::RgbaImage{}, 4, 4).pixels.empty(), "no image") &&
             check(li::resize_nearest(image, -1, 5).pixels.empty(), "negative width");
    }
  };

  // SAFETY: only adds to a list that is made when it is first used, so the order of globals does not matter.
  AU_UNSAFE const test::AutoRegister<PageHtmlBlock> _registered;
} // namespace
