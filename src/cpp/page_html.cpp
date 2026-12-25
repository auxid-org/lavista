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

/**
 * @file page_html.cpp
 * @brief The text of the pages that LaVista itself writes: the title bar, and SPA pages loaded from a file.
 */

module;

#include <auxid/macros.hpp>

#include <array>
#include <new> // See file_dialogs.cpp.
#include <utility>

module lavista.internal;

AU_PROFILE(strict);

namespace LaVista::_internal
{
  namespace
  {
    constexpr StringView TITLEBAR_HTML = R"LV(
<style>
:root{color-scheme:dark;}
.lavista-tb-root{--tb-bg:linear-gradient(180deg,#1f293be8 0%,#111827f0 100%);--tb-border:#334155;--tb-fg:#e2e8f0;--tb-fg-title:#f1f5f9;--tb-btn-hover:#e2e8f01a;--tb-focus:#7dd3fc;display:grid;grid-template-columns:minmax(0,1fr) minmax(0,max-content) minmax(0,1fr);align-items:center;box-sizing:border-box;height:100%;padding:0 4px 0 6px;background:var(--tb-bg);border-bottom:1px solid var(--tb-border);box-shadow:inset 0 1px 0 #ffffff12;color:var(--tb-fg);font:13px/1.1 "Segoe UI",system-ui,sans-serif;user-select:none;}
.lavista-tb-theme-neon{--tb-bg:linear-gradient(180deg,#1b1039ed 0%,#140f2cf2 100%);--tb-border:#6366f1c2;--tb-fg:#e9ecff;--tb-fg-title:#f2f4ff;--tb-btn-hover:#c4b5fd24;--tb-focus:#a5b4fc;}
.lavista-tb-theme-minimal{--tb-bg:linear-gradient(180deg,#0f172af2 0%,#111827fa 100%);--tb-border:#64748b;--tb-fg:#dbe2ea;--tb-fg-title:#f8fafc;--tb-btn-hover:#e2e8f014;--tb-focus:#93c5fd;}
/* Flat: a single solid surface (no gradient, highlight, or text-shadow) that reads as one
   continuous band with the SPA below it. The default colours are a neutral dark grey
   and are meant to be overridden at runtime via set_titlebar_theme so the bar follows the
   app's active theme. */
.lavista-tb-theme-flat{--tb-bg:#181818;--tb-border:#2b2b2b;--tb-fg:#cccccc;--tb-fg-title:#cccccc;--tb-btn-hover:#ffffff14;--tb-focus:#0078d4;box-shadow:none;}
.lavista-tb-theme-flat .lavista-tb-title{text-shadow:none;}
.lavista-tb-theme-flat .lavista-tb-close:hover{background:#c42b1c;color:#fff;}
.lavista-tb-left{display:flex;align-items:center;gap:8px;min-width:0;justify-self:start;padding-left:2px;}
.lavista-tb-title{font-weight:600;letter-spacing:.01em;justify-self:center;text-align:center;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;min-width:0;max-width:min(100vw - 172px,560px);padding:0 8px;color:var(--tb-fg-title);text-shadow:0 1px 1px #00000042;}
.lavista-tb-nav{display:flex;height:100%;align-items:stretch;justify-self:end;gap:2px;padding-right:2px;}
.lavista-tb-btn{-webkit-appearance:none;appearance:none;inline-size:44px;border:0;background:transparent;color:inherit;cursor:pointer;line-height:1;display:flex;align-items:center;justify-content:center;transition:background-color .13s ease,color .13s ease,transform .13s ease;border-radius:6px;padding:0;margin:2px 0;}
.lavista-tb-btn:hover{background:var(--tb-btn-hover);}
.lavista-tb-btn:active{transform:translateY(.5px);}
.lavista-tb-btn:focus-visible{outline:1px solid var(--tb-focus);outline-offset:-1px;}
.lavista-tb-close:hover{background:#dc2626;color:#fff;}
.lavista-tb-min{font-size:18px;font-weight:300;}
.lavista-tb-max svg{display:block}
</style>
<header class="lavista-tb-root <theme_class_placeholder>"<root_inline_style_placeholder>>
<div class="lavista-tb-left">
<menu_button_placeholder>
<window_icon_placeholder>
</div>
<span class="lavista-tb-title"><window_title_placeholder></span>
<nav class="lavista-tb-nav">
<button type="button" class="lavista-tb-btn lavista-tb-min" aria-label="Minimize" onclick="if(window.LaVista_Minimize)window.LaVista_Minimize()">&#8211;</button>
<button type="button" id="lavista-max-btn" class="lavista-tb-btn lavista-tb-max" aria-label="Maximize" onclick="if(window.LaVista_Maximize)window.LaVista_Maximize();setTimeout(function(){if(window.lavistaSyncMaxIcon)window.lavistaSyncMaxIcon();},50);setTimeout(function(){if(window.lavistaSyncMaxIcon)window.lavistaSyncMaxIcon();},220);"></button>
<button type="button" class="lavista-tb-btn lavista-tb-close" aria-label="Close" onclick="if(window.LaVista_Close)window.LaVista_Close()">
<svg width="16px" height="16px" viewBox="0 0 1024 1024" xmlns="http://www.w3.org/2000/svg"><path fill="#fff" d="M764.288 214.592 512 466.88 259.712 214.592a31.936 31.936 0 0 0-45.12 45.12L466.752 512 214.528 764.224a31.936 31.936 0 1 0 45.12 45.184L512 557.184l252.288 252.288a31.936 31.936 0 0 0 45.12-45.12L557.12 512.064l252.288-252.352a31.936 31.936 0 1 0-45.12-45.184z"/></svg>
</button>
</nav>
</header>
<script>
(function(){
var MAX_HTML="<svg width='11' height='11' viewBox='0 0 11 11' fill='none' xmlns='http://www.w3.org/2000/svg'><rect x='1.5' y='1.5' width='8' height='8' stroke='currentColor' stroke-width='1.2'/></svg>";
var RST_HTML="<svg width='11' height='11' viewBox='0 0 11 11' fill='none' xmlns='http://www.w3.org/2000/svg'><rect x='3' y='1.5' width='6.5' height='6.5' stroke='currentColor' stroke-width='1.2'/><rect x='1.5' y='3' width='6.5' height='6.5' stroke='currentColor' stroke-width='1.2'/></svg>";
function lavistaBool(v){if(v===true||v===false)return v;if(typeof v==="string"){try{return JSON.parse(v);}catch(e){return v==="true";}}return false;}
function lavistaSyncMaxIcon(){
var b=document.getElementById("lavista-max-btn");
if(!b)return;
var q=window.LaVista_QueryMaximized;
if(typeof q!=="function"){b.innerHTML=MAX_HTML;return;}
var p=q();
if(p&&typeof p.then==="function"){
p.then(function(v){var m=lavistaBool(v);b.innerHTML=m?RST_HTML:MAX_HTML;b.setAttribute("aria-label",m?"Restore":"Maximize");}).catch(function(){b.innerHTML=MAX_HTML;});
}else{
try{var isMax=lavistaBool(p);b.innerHTML=isMax?RST_HTML:MAX_HTML;b.setAttribute("aria-label",isMax?"Restore":"Maximize");}catch(e){b.innerHTML=MAX_HTML;}
}
}
window.lavistaSyncMaxIcon=lavistaSyncMaxIcon;
if(document.readyState==="loading")document.addEventListener("DOMContentLoaded",lavistaSyncMaxIcon);else lavistaSyncMaxIcon();
window.addEventListener("resize",lavistaSyncMaxIcon);
})();
</script>
)LV";

    // The hamburger (application-menu) button. Present on the main window; omitted on popup
    // title bars, which have no application menu of their own.
    constexpr StringView TITLEBAR_MENU_BUTTON_HTML =
        "<button type=\"button\" class=\"lavista-tb-btn\" style=\"background: transparent; padding: 0; margin: 0; "
        "border: none;\" aria-label=\"Menu\" onclick=\"if(window.LaVista_Menu)window.LaVista_Menu()\">"
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"22px\" height=\"22px\" viewBox=\"0 0 24 24\" fill=\"none\">"
        "<path d=\"M20 7L4 7\" stroke=\"#ddd\" stroke-width=\"1.5\" stroke-linecap=\"round\"/>"
        "<path d=\"M20 12L4 12\" stroke=\"#ddd\" stroke-width=\"1.5\" stroke-linecap=\"round\"/>"
        "<path d=\"M20 17L4 17\" stroke=\"#ddd\" stroke-width=\"1.5\" stroke-linecap=\"round\"/>"
        "</svg></button>";

    constexpr StringView BASE64_DIGITS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    constexpr StringView HEX_DIGITS = "0123456789ABCDEF";

    auto replace_all(const String &text, StringView needle, StringView replacement) -> String
    {
      String out;
      usize copied = 0;
      for (usize at = text.find(needle); at != String::npos; at = text.find(needle, copied))
      {
        out += text.substr(copied, at - copied);
        out += replacement;
        copied = at + needle.size();
      }
      out += text.substr(copied);
      return out;
    }

    // Turns attr="/x" into attr="x", so that the page's base counts. attr="//host/x" stays, as it names a host.
    auto strip_root_slash_after(const String &html, StringView prefix) -> String
    {
      String out;
      usize copied = 0;
      usize at = html.find(prefix);
      while (at != String::npos)
      {
        const usize after = at + prefix.size();
        const StringView value = html.substr(after);
        if (value.starts_with("/") && !value.starts_with("//"))
        {
          out += html.substr(copied, after - copied);
          copied = after + 1;
        }
        at = html.find(prefix, after);
      }
      out += html.substr(copied);
      return out;
    }

    // Where the text after the <head> tag starts, or npos. A <header> is something else.
    auto end_of_head_tag(StringView html) -> usize
    {
      constexpr StringView TAG = "<head";
      for (usize at = html.find(TAG); at != StringView::npos; at = html.find(TAG, at + TAG.size()))
      {
        const StringView rest = html.substr(at + TAG.size());
        if (!rest.empty() && (rest[0] == '>' || ascii::is_space(rest[0])))
        {
          const usize end = html.find('>', at);
          return end == StringView::npos ? end : end + 1;
        }
      }
      return StringView::npos;
    }

    auto titlebar_theme_class(StringView theme) -> StringView AU_IN(static)
    {
      if (theme == "neon")
      {
        return "lavista-tb-theme-neon";
      }
      if (theme == "minimal")
      {
        return "lavista-tb-theme-minimal";
      }
      if (theme == "flat")
      {
        return "lavista-tb-theme-flat";
      }
      return "lavista-tb-theme-glass";
    }

    // Nothing for an empty value, so that the color of the theme stays.
    auto append_css_var(String &out, StringView name, const String &value) -> void
    {
      if (!value.empty())
      {
        out += name;
        out += ":";
        out += escape_html(value);
        out += ";";
      }
    }
  } // namespace

  auto escape_html(StringView text) -> String
  {
    String out;
    out.reserve(text.size() + 8);
    for (const char c : text)
    {
      switch (c)
      {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&#39;";
        break;
      default:
        out.push_back(c);
        break;
      }
    }
    return out;
  }

  auto percent_encode_path(StringView path) -> String
  {
    constexpr StringView KEPT = "/:-._~!$&'()*+,;=@";
    String out;
    for (const char c : path)
    {
      if (ascii::is_alnum(c) || KEPT.find(c) != StringView::npos)
      {
        out.push_back(c);
        continue;
      }
      const u32 byte = static_cast<u8>(c);
      out += "%";
      out.push_back(HEX_DIGITS[byte >> 4]);
      out.push_back(HEX_DIGITS[byte & 15]);
    }
    return out;
  }

  auto file_url_of(StringView absolute_path) -> String
  {
    // "C:/x" on Windows needs one more slash, or C would be the host.
    return String(absolute_path.starts_with("/") ? "file://" : "file:///") + percent_encode_path(absolute_path);
  }

  auto rewrite_spa_html(const String &html, StringView base_url) -> String
  {
    String out = html;
    if (const usize end = end_of_head_tag(html); end != StringView::npos)
    {
      out = String(html.substr(0, end)) + "<base href=\"" + escape_html(base_url) + "/\">" + html.substr(end);
    }
    for (const StringView prefix : {StringView("href=\""), StringView("src=\""), StringView("action=\""),
                                    StringView("srcset=\""), StringView("component-url=\""),
                                    StringView("renderer-url=\""), StringView("before-hydration-url=\"")})
    {
      out = strip_root_slash_after(out, prefix);
    }
    // Astro writes the properties of its components into the page like this.
    return replace_all(out, "[0,&quot;/", "[0,&quot;");
  }

  auto image_mime_of(StringView path) -> StringView AU_IN(static)
  {
    struct Kind
    {
      StringView AU_IN(static) extension;
      StringView AU_IN(static) mime;
    };
    constexpr std::array<Kind, 7> KINDS{{{".png", "image/png"},
                                    {".jpg", "image/jpeg"},
                                    {".jpeg", "image/jpeg"},
                                    {".gif", "image/gif"},
                                    {".webp", "image/webp"},
                                    {".bmp", "image/bmp"},
                                    {".tga", "image/x-tga"}}};
    for (const Kind &kind : KINDS)
    {
      if (ascii::ends_with_ignore_case(path, kind.extension))
      {
        return kind.mime;
      }
    }
    return "application/octet-stream";
  }

  auto base64_encode(StringView data) -> String
  {
    String out;
    out.reserve((data.size() + 2) / 3 * 4);
    for (usize i = 0; i < data.size(); i += 3)
    {
      const StringView group = data.substr(i, 3);
      u32 bits = 0;
      for (usize k = 0; k < 3; ++k)
      {
        bits = bits << 8 | (k < group.size() ? static_cast<u8>(group[k]) : 0U);
      }
      out.push_back(BASE64_DIGITS[bits >> 18 & 63]);
      out.push_back(BASE64_DIGITS[bits >> 12 & 63]);
      out.push_back(group.size() > 1 ? BASE64_DIGITS[bits >> 6 & 63] : '=');
      out.push_back(group.size() > 2 ? BASE64_DIGITS[bits & 63] : '=');
    }
    return out;
  }

  auto titlebar_html(const TitlebarLook &look, StringView icon, StringView icon_mime) -> String
  {
    const String image = String("<img src=\"data:") + icon_mime + ";base64," + base64_encode(icon) +
                         "\" width=\"22\" height=\"22\" alt=\"\" aria-hidden=\"true\" "
                         "style=\"display:block;object-fit:contain;flex-shrink:0;\" />";

    // The colors are in the page itself, so the first frame of a popup has them already.
    String colors;
    append_css_var(colors, "--tb-bg", look.background);
    append_css_var(colors, "--tb-fg", look.text);
    append_css_var(colors, "--tb-fg-title", look.text);
    append_css_var(colors, "--tb-border", look.border);
    const String style = colors.empty() ? String() : String(" style=\"") + colors + "\"";

    String html = replace_all(TITLEBAR_HTML, "<theme_class_placeholder>", titlebar_theme_class(look.theme));
    html = replace_all(html, "<root_inline_style_placeholder>", style);
    html = replace_all(html, "<menu_button_placeholder>",
                       look.menu_button ? TITLEBAR_MENU_BUTTON_HTML : StringView(""));
    html = replace_all(html, "<window_icon_placeholder>", image);
    return replace_all(html, "<window_title_placeholder>", escape_html(look.title));
  }

  auto resize_nearest(const RgbaImage &image, i32 width, i32 height) -> RgbaImage
  {
    RgbaImage out;
    if (width <= 0 || height <= 0 || image.width <= 0 || image.height <= 0)
    {
      return out;
    }
    const auto from_width = static_cast<usize>(image.width);
    const auto from_height = static_cast<usize>(image.height);
    const auto to_width = static_cast<usize>(width);
    const auto to_height = static_cast<usize>(height);
    out.width = width;
    out.height = height;
    out.pixels.reserve(to_width * to_height * 4);
    for (usize y = 0; y < to_height; ++y)
    {
      const usize row = y * from_height / to_height * from_width;
      for (usize x = 0; x < to_width; ++x)
      {
        const usize pixel = (row + x * from_width / to_width) * 4;
        for (usize channel = 0; channel < 4; ++channel)
        {
          out.pixels.push_back(image.pixels[pixel + channel]);
        }
      }
    }
    return out;
  }
} // namespace LaVista::_internal
