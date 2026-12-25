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
 * @file page_scripts.cpp
 * @brief The scripts that LaVista runs in a page, and what it reads from the text that a page sends.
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
    constexpr StringView CONSOLE_FORWARD_JS = R"JS((function(){
  if (window.__lavistaConsoleForwarded) { return; }
  window.__lavistaConsoleForwarded = true;
  var fmt = function(a){
    if (typeof a === 'string') { return a; }
    if (a instanceof Error) { return (a.stack || a.message || String(a)); }
    try { return JSON.stringify(a); } catch (e) { return String(a); }
  };
  var send = function(level, args){
    try {
      var parts = [];
      var start = 0;
      // Apply console format directives (%c/%s/%d/%i/%f/%o/%O/%j/%%) the way
      // DevTools would, instead of dumping them verbatim into the host log.
      // %c consumes its CSS argument and contributes nothing to the text.
      if (args.length > 0 && typeof args[0] === 'string' && /%[csdifoOj%]/.test(args[0])) {
        var next = 1;
        var text = args[0].replace(/%([csdifoOj%])/g, function(m, d){
          if (d === '%') { return '%'; }
          if (next >= args.length) { return m; }
          var v = args[next++];
          if (d === 'c') { return ''; }
          if (d === 'd' || d === 'i') { return String(parseInt(v, 10)); }
          if (d === 'f') { return String(parseFloat(v)); }
          return fmt(v);
        });
        parts.push(text.replace(/^\s+/, ''));
        start = next;
      }
      for (var i = start; i < args.length; i++) { parts.push(fmt(args[i])); }
      var line = level + '\t' + parts.join(' ');
      if (window.__lavista_console_sink) { window.__lavista_console_sink(encodeURIComponent(line)); }
    } catch (e) {}
  };
  ['log','info','warn','error','debug'].forEach(function(level){
    var orig = (typeof console[level] === 'function') ? console[level].bind(console) : function(){};
    console[level] = function(){ send(level, arguments); return orig.apply(console, arguments); };
  });
  window.addEventListener('error', function(e){
    // Say WHERE, not just what. Two error families reach here with nothing useful
    // in `message`, and both used to log a single anonymous line:
    //   * a script error the platform MUTED because it considers the script
    //     cross-origin to the document -- WebKit reports the literal string
    //     "Script error." with a null `error` and an empty filename;
    //   * a RESOURCE load failure (script/img/link), which is an ErrorEvent on the
    //     element with no message at all -- previously logged as bare 'window error'.
    // Appending the filename/line, the failing element and the document URL is what
    // makes either one findable; a muted error at least names the document it
    // happened in.
    try {
      var detail = (e && e.error && e.error.stack) || (e && e.message) || 'window error';
      var where = [];
      if (e && e.filename) { where.push(e.filename + ':' + (e.lineno || 0) + ':' + (e.colno || 0)); }
      var target = e && e.target;
      if (target && target !== window && target.tagName) {
        where.push('<' + String(target.tagName).toLowerCase() + '>' +
                   (target.src || target.href ? ' ' + String(target.src || target.href) : ''));
      }
      try { where.push('in ' + document.location.href); } catch (_) {}
      // A cross-origin script error the engine MUTED arrives with message
      // "Script error.", no filename/line/col and a null `error` -- the document URL
      // above says WHICH document, but not which script. A muted error can only come
      // from a script the document loaded from a FOREIGN origin, so listing exactly
      // those collapses the search to that set (usually one). Runs only on the muted
      // shape, never for a resource-load error (those carry a tagged target above).
      var isMuted = (target === window || !target) && !(e && e.filename) && !(e && e.error);
      if (isMuted) {
        try {
          var here = document.location.origin;
          var foreign = [];
          var scripts = document.getElementsByTagName('script');
          for (var si = 0; si < scripts.length && foreign.length < 12; si++) {
            var src = scripts[si].src;
            if (!src) { continue; }
            var o = '';
            try { o = new URL(src, document.location.href).origin; } catch (_) {}
            if (o && o !== here) { foreign.push(src); }
          }
          where.push(foreign.length
            ? 'cross-origin scripts: ' + foreign.join(', ')
            : 'no cross-origin <script> in document (origin ' + here + ')');
        } catch (_) {}
      }
      if (where.length) { detail += ' [' + where.join(' | ') + ']'; }
      send('error', [ detail ]);
    } catch (_) {}
  }, true);
  // A worker that dies reports almost nothing to the page. Its ErrorEvent reaches
  // the parent with the message stripped whenever the engine considers the worker
  // script cross-origin -- the same muting that turns a page error into the bare
  // "Script error." -- and if nobody listens, the failure is silent altogether.
  // Wrapping the constructor is the only place that sees every worker, including
  // the ones created before any of our code could attach a listener to them.
  //
  // A Proxy construct trap rather than a wrapper function on purpose: it forwards
  // new.target, so `class X extends Worker` keeps working and the prototype chain
  // is untouched. Attaching a listener never cancels the event, so a worker that
  // already handles its own errors behaves exactly as before.
  try {
    var NativeWorker = window.Worker;
    if (typeof NativeWorker === 'function' && typeof Proxy === 'function') {
      window.Worker = new Proxy(NativeWorker, {
        construct: function(target, args, newTarget){
          var worker = Reflect.construct(target, args, newTarget || target);
          try {
            var url = '';
            try { url = String(args && args[0] || ''); } catch (_) {}
            worker.addEventListener('error', function(ev){
              try {
                var what = (ev && ev.message) || 'worker error';
                var at = ev && ev.filename
                  ? ev.filename + ':' + (ev.lineno || 0) + ':' + (ev.colno || 0) : url;
                send('error', [ 'worker error: ' + what + ' [' + at + ']' ]);
              } catch (_) {}
            });
            worker.addEventListener('messageerror', function(){
              try { send('error', [ 'worker message could not be deserialised [' + url + ']' ]); }
              catch (_) {}
            });
          } catch (_) {}
          return worker;
        }
      });
    }
  } catch (_) {}
  var isCancellation = function(r){
    // Some page frameworks signal cancellation by rejecting with a "Canceled"
    // sentinel (name/message 'Canceled', or a CancellationError). These can fire
    // in bulk during shutdown and are expected control flow, not faults. Don't
    // forward them as errors or the host log drowns in 'unhandledrejection: Canceled'.
    return !!r && (r.name === 'Canceled' || r.name === 'CancellationError' || r.message === 'Canceled');
  };
  window.addEventListener('unhandledrejection', function(e){
    try {
      var reason = e && e.reason;
      if (isCancellation(reason)) { return; }
      send('error', [ 'unhandledrejection: ' + ((reason && (reason.stack || reason.message)) || String(reason)) ]);
    } catch (_) {}
  });
})();)JS";

    constexpr usize MAX_LOG_BYTES = usize{64} * 1024;
    constexpr StringView REDACTED = "<REDACTED>";

    // Whether the text starts with a tag of this name. The name is in lower case.
    auto starts_with_tag(StringView html, StringView name) -> bool
    {
      return html.starts_with("<") && ascii::starts_with_ignore_case(html.substr(1), name);
    }

    auto hex_digit(char c) -> Option<u32>
    {
      if (c >= '0' && c <= '9')
      {
        return static_cast<u32>(c - '0');
      }
      const char lower = ascii::to_lower(c);
      if (lower >= 'a' && lower <= 'f')
      {
        return static_cast<u32>(lower - 'a' + 10);
      }
      return {};
    }

    auto skip_spaces(StringView text, usize at) -> usize
    {
      while (at < text.size() && ascii::is_space(text[at]))
      {
        ++at;
      }
      return at;
    }

    auto skip_backslashes(StringView text, usize at) -> usize
    {
      while (at < text.size() && text[at] == '\\')
      {
        ++at;
      }
      return at;
    }

    auto is_key_char(char c) -> bool
    {
      return ascii::is_alnum(c) || c == '_' || c == '.' || c == '-';
    }

    // The key in lower case and without separators, so that X-Api-Key and api_key are the same.
    auto plain_key(StringView key) -> String
    {
      String out;
      for (const char c : key)
      {
        if (ascii::is_alnum(c))
        {
          out.push_back(ascii::to_lower(c));
        }
      }
      return out;
    }

    auto is_secret_key(const String &plain) -> bool
    {
      for (const StringView marker :
           {StringView("apikey"), StringView("token"), StringView("secret"), StringView("password"),
            StringView("passwd"), StringView("credential"), StringView("privatekey"), StringView("accesskey"),
            StringView("authorization")})
      {
        if (plain.find(marker) != String::npos)
        {
          return true;
        }
      }
      return false;
    }

    // Where the value that starts here ends. If the quote before it had backslashes, it is JSON inside a string, and
    // the quote that ends it has as many. In doubt the value is longer.
    auto end_of_quoted_value(StringView text, usize at, char quote, usize quote_backslashes) -> usize
    {
      usize backslashes = 0;
      for (; at < text.size(); ++at)
      {
        if (text[at] == quote &&
            (quote_backslashes == 0 ? backslashes % 2 == 0 : backslashes <= quote_backslashes))
        {
          return quote_backslashes == 0 ? at : at - backslashes;
        }
        backslashes = text[at] == '\\' ? backslashes + 1 : 0;
      }
      return at;
    }

    auto end_of_plain_value(StringView text, usize at, bool whole_line) -> usize
    {
      // "Bearer x" and "Basic x" are one value.
      const StringView rest = text.substr(at);
      if (ascii::starts_with_ignore_case(rest, "bearer ") || ascii::starts_with_ignore_case(rest, "basic "))
      {
        while (at < text.size() && !ascii::is_space(text[at]))
        {
          ++at;
        }
        at = skip_spaces(text, at);
      }
      constexpr StringView ENDS = ",;&}";
      while (at < text.size() && (whole_line ? text[at] != '\n' && text[at] != '\r'
                                             : !ascii::is_space(text[at]) && ENDS.find(text[at]) == StringView::npos))
      {
        ++at;
      }
      return at;
    }

    // One of the three numbers in rgb(). More than 255 counts as 255.
    auto read_color_part(StringView text, usize &at) -> Option<u32>
    {
      while (at < text.size() && (text[at] == ' ' || text[at] == ','))
      {
        ++at;
      }
      if (at >= text.size() || !ascii::is_digit(text[at]))
      {
        return {};
      }
      u32 value = 0;
      for (; at < text.size() && ascii::is_digit(text[at]); ++at)
      {
        value = value * 10 + static_cast<u32>(text[at] - '0');
        value = value > 255 ? 255 : value;
      }
      return value;
    }

    auto drag_region(const WindowDragStripOptions &options) -> String
    {
      return String::format("{{sx:{:.9g},sy:{:.9g},ex:{:.9g},ey:{:.9g},spx:{},spy:{},epx:{},epy:{}}}",
                            static_cast<f64>(options.start_x_percentage), static_cast<f64>(options.start_y_percentage),
                            static_cast<f64>(options.end_x_percentage), static_cast<f64>(options.end_y_percentage),
                            options.start_x_px, options.start_y_px, options.end_x_px, options.end_y_px);
    }
  } // namespace

  auto json_string(StringView raw) -> String
  {
    String out;
    out.reserve(raw.size() + 2);
    out.push_back('"');
    for (const unsigned char c : raw)
    {
      switch (c)
      {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20U)
        {
          out += String::format("\\u{:04x}", static_cast<u32>(c));
        }
        else
        {
          out.push_back(static_cast<char>(c));
        }
      }
    }
    out.push_back('"');
    return out;
  }

  auto titlebar_page(const String &html) -> String
  {
    const StringView start = html.trim();
    if (starts_with_tag(start, "html") || starts_with_tag(start, "!doctype"))
    {
      return html;
    }
    return String("<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
                  "<style>html,body{margin:0;padding:0;width:100%;height:100%;overflow:hidden;}"
                  "</style></head><body>") +
           html + "</body></html>";
  }

  auto console_forward_script() -> String
  {
    return CONSOLE_FORWARD_JS;
  }

  auto drag_script(const WindowDragStripOptions &options) -> String
  {
    return String("(function(){window.__lavistaDragStrip=") + drag_region(options) +
           ";"
           "if(window.__lavistaDragMouseDownInstalled)return;"
           "window.__lavistaDragMouseDownInstalled=true;"
           "document.addEventListener('mousedown',function(e){"
           "var o=window.__lavistaDragStrip;if(!o)return;"
           "if(e.target.closest('button,a,[data-lavista-no-drag]'))return;"
           "var w=window.innerWidth,h=window.innerHeight;"
           "var left=o.spx>=0?o.spx:w*o.sx/100.0;"
           "var top=o.spy>=0?o.spy:h*o.sy/100.0;"
           "var right=o.epx>=0?o.epx:w*o.ex/100.0;"
           "var bottom=o.epy>=0?o.epy:h*o.ey/100.0;"
           "if(e.button===0&&e.clientX>=left&&e.clientX<right&&e.clientY>=top&&e.clientY<bottom){"
           "if(window.startWindowDrag)window.startWindowDrag();}"
           "},true);"
           "})();";
  }

  auto drag_region_script(const WindowDragStripOptions &options) -> String
  {
    return String("window.__lavistaDragStrip=") + drag_region(options) + ";";
  }

  auto titlebar_theme_script(StringView background, StringView text, StringView border) -> String
  {
    // Every color is a value of setProperty, so it cannot become code or another property. The script skips empty ones.
    const String text_json = json_string(text);
    return String("(function(){var r=document.querySelector('.lavista-tb-root');if(!r)return;"
                  "var s=function(k,v){if(v)r.style.setProperty(k,v);};"
                  "s('--tb-bg',") +
           json_string(background) + ");s('--tb-fg'," + text_json + ");s('--tb-fg-title'," + text_json +
           ");s('--tb-border'," + json_string(border) + ");})();";
  }

  auto titlebar_title_script(StringView title) -> String
  {
    return String("(function(){var t=document.querySelector('.lavista-tb-title');if(!t)return;t.textContent=") +
           json_string(title) + ";})();";
  }

  auto dispatch_event_script(StringView name, StringView detail_json) -> String
  {
    return String("(function(){var __lvName=") + json_string(name) +
           ";var __lvDetail=" + (detail_json.empty() ? StringView("null") : detail_json) +
           ";window.dispatchEvent(new CustomEvent(__lvName,{detail:__lvDetail}));})();";
  }

  auto parse_css_color(StringView css) -> Option<u32>
  {
    const StringView text = css.trim();
    u32 rgb = 0;
    if (text.starts_with("#"))
    {
      usize count = 0;
      while (count < 8 && count + 1 < text.size() && hex_digit(text[count + 1]).has_value())
      {
        ++count;
      }
      if (count < 3)
      {
        return {};
      }
      for (usize i = 0; i < 6; ++i)
      {
        const usize digit = count >= 6 ? i : i / 2; // "#abc" is "#aabbcc".
        const Option<u32> value = hex_digit(text[digit + 1]);
        rgb = rgb << 4 | (value.has_value() ? *value : 0U);
      }
      return rgb;
    }

    if (!ascii::starts_with_ignore_case(text, "rgb"))
    {
      return {};
    }
    usize at = text.find('(');
    if (at == StringView::npos)
    {
      return {};
    }
    ++at;
    for (usize part = 0; part < 3; ++part)
    {
      const Option<u32> value = read_color_part(text, at);
      if (!value.has_value())
      {
        return {};
      }
      rgb = rgb << 8 | *value;
    }
    return rgb;
  }

  auto is_dark_color(u32 rgb) -> bool
  {
    // The luma of Rec. 601.
    return ((rgb >> 16 & 0xFF) * 299 + (rgb >> 8 & 0xFF) * 587 + (rgb & 0xFF) * 114) / 1000 < 128;
  }

  auto percent_decode(StringView text) -> String
  {
    String out;
    out.reserve(text.size());
    for (usize i = 0; i < text.size(); ++i)
    {
      if (text[i] == '%' && i + 2 < text.size())
      {
        const Option<u32> high = hex_digit(text[i + 1]);
        const Option<u32> low = hex_digit(text[i + 2]);
        if (high.has_value() && low.has_value())
        {
          out.push_back(static_cast<char>(*high << 4 | *low));
          i += 2;
          continue;
        }
      }
      out.push_back(text[i]);
    }
    return out;
  }

  auto first_string_argument(StringView request) -> String
  {
    const usize start = request.find('"');
    if (start == StringView::npos)
    {
      return {};
    }
    const StringView rest = request.substr(start + 1);
    return percent_decode(rest.substr(0, rest.find('"')));
  }

  auto redact_secrets(StringView message) -> String
  {
    const StringView text = message.substr(0, MAX_LOG_BYTES);
    String out;
    usize copied = 0;
    usize at = 0;
    while (at < text.size())
    {
      const usize key_start = at;
      while (at < text.size() && is_key_char(text[at]))
      {
        ++at;
      }
      if (at == key_start)
      {
        ++at;
        continue;
      }
      const String key = plain_key(text.substr(key_start, at - key_start));
      if (!is_secret_key(key))
      {
        continue;
      }

      usize value = skip_backslashes(text, at);
      if (value < text.size() && (text[value] == '"' || text[value] == '\''))
      {
        ++value; // The end of a quoted key.
      }
      value = skip_spaces(text, value);
      if (value >= text.size() || (text[value] != ':' && text[value] != '='))
      {
        continue;
      }
      value = skip_spaces(text, value + 1);

      const usize quote_at = skip_backslashes(text, value);
      if (quote_at < text.size() && (text[quote_at] == '"' || text[quote_at] == '\''))
      {
        const usize backslashes = quote_at - value;
        value = quote_at + 1;
        at = end_of_quoted_value(text, value, text[quote_at], backslashes);
      }
      else
      {
        // An Authorization header may have any scheme, and parts with spaces and commas.
        at = end_of_plain_value(text, value, key.find("authorization") != String::npos);
      }
      out += text.substr(copied, value - copied);
      out += REDACTED;
      copied = at;
    }
    out += text.substr(copied);
    if (message.size() > MAX_LOG_BYTES)
    {
      out += " <TRUNCATED>";
    }
    return out;
  }

  auto parse_console_line(StringView request) -> ConsoleLine
  {
    const String line = first_string_argument(request);
    const usize tab = line.find('\t');
    if (tab == String::npos)
    {
      return ConsoleLine{.level = ConsoleLevel::Info, .text = redact_secrets(line)};
    }
    const StringView level = line.substr(0, tab);
    return ConsoleLine{.level = level == "error"  ? ConsoleLevel::Error
                                : level == "warn" ? ConsoleLevel::Warning
                                                  : ConsoleLevel::Info,
                       .text = redact_secrets(line.substr(tab + 1))};
  }
} // namespace LaVista::_internal
