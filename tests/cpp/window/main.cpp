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

// WindowTests: opens a real window on the system webview and checks the round trips between C++ and
// the page in tests/window-spa/index.html. It needs a desktop session (a display on Linux), so it is
// a separate executable from TestSuite and CI runs it where a display exists.
//
// The page reports every result through the `lv_test_report` event binding as a JSON string with a
// "stage" field. The checks look for exact substrings of that JSON (the page builds it with
// JSON.stringify, so the formatting is fixed) to avoid pulling a JSON parser into the test.

#include <auxid/macros.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

import auxid;
import lavista;

AU_PROFILE(trusted, "uses the C library to print and read, and everything is on the main thread");

using namespace au;

namespace
{
  using Clock = std::chrono::steady_clock;

  struct Harness
  {
    LaVista::Window window;
    std::map<std::string, std::string> reports; // stage -> last JSON seen for it
    int failures{0};
    int checks{0};

    auto check(bool ok, const char *what, const std::string &got = {}) -> bool
    {
      ++checks;
      if (ok)
      {
        std::printf("  ok    %s\n", what);
      }
      else
      {
        ++failures;
        std::printf("  FAIL  %s%s%s\n", what, got.empty() ? "" : "\n        got: ", got.c_str());
      }
      std::fflush(stdout);
      return ok;
    }

    // Pumps the event loop until `done` is true, the window closes, or `seconds` pass.
    auto pump_until(const std::function<bool()> &done, double seconds) -> bool
    {
      const auto deadline = Clock::now() + std::chrono::duration<double>(seconds);
      while (Clock::now() < deadline)
      {
        if (done())
          return true;
        if (!LaVista::update_window(window))
          return done();
        LaVista::wait_for_events(window, 20);
      }
      return done();
    }

    auto wait_for_stage(const std::string &stage, double seconds) -> bool
    {
      return pump_until([&] { return reports.count(stage) != 0; }, seconds);
    }

    [[nodiscard]] auto report(const std::string &stage) const -> std::string
    {
      const auto it = reports.find(stage);
      return it == reports.end() ? std::string("(no report)") : it->second;
    }

    [[nodiscard]] auto report_has(const std::string &stage, const std::string &needle) const -> bool
    {
      const auto it = reports.find(stage);
      return it != reports.end() && it->second.find(needle) != std::string::npos;
    }
  };

  // The binding receives the JavaScript arguments as a JSON array, here `["<report json>"]`. Undo the
  // one level of string escaping so the stored report is the page's own JSON text.
  auto unwrap_single_string_arg(const std::string &args) -> std::string
  {
    const auto open = args.find('"');
    const auto close = args.rfind('"');
    if (open == std::string::npos || close == std::string::npos || close <= open)
      return args;
    std::string out;
    for (std::size_t i = open + 1; i < close; ++i)
    {
      if (args[i] == '\\' && i + 1 < close)
      {
        ++i;
        switch (args[i])
        {
        case 'n':
          out += '\n';
          break;
        case 't':
          out += '\t';
          break;
        default:
          out += args[i]; // \" \\ \/
          break;
        }
        continue;
      }
      out += args[i];
    }
    return out;
  }

  auto stage_of(const std::string &json) -> std::string
  {
    const std::string key = "\"stage\":\"";
    const auto at = json.find(key);
    if (at == std::string::npos)
      return {};
    const auto start = at + key.size();
    const auto end = json.find('"', start);
    return end == std::string::npos ? std::string{} : json.substr(start, end - start);
  }

  auto run(Harness &h) -> Result<void>
  {
    AU_TRY_VAR(exe, env::executable_path());
    const auto spa_dir = exe.parent_path() / "window-test-spa";

    std::printf("LaVista window tests\n  webview runtime: %s\n", LaVista::webview_runtime_version().c_str());

    // The resolver turns dropped paths into the event detail; it echoes the file names back so the
    // page's answer proves the paths made it through.
    LaVista::set_external_file_drop_resolver(
        [](const std::string &, unsigned, unsigned, const std::vector<std::wstring> &paths) -> std::string {
          std::string json = "{\"count\":" + std::to_string(paths.size()) + "}";
          return json;
        });

    LaVista::WindowCreateOptions options;
    options.title = "LaVista window test";
    options.spa_bundle_path = String(spa_dir.string().c_str());
    options.icon_path = String((spa_dir / "icon.png").string().c_str());
    options.width = 700;
    options.height = 500;

    AU_TRY_VAR(window, LaVista::create_window(options));
    h.window = window;
    h.check(window != LaVista::Window(), "create_window returns a window");

    AU_TRY_DISCARD(LaVista::bind_window_event(window, "lv_test_report", [&h](const String &args) {
      const std::string json = unwrap_single_string_arg(std::string(args.c_str()));
      h.reports[stage_of(json)] = json;
    }));
    AU_TRY_DISCARD(LaVista::bind_window_function(window, "lv_test_add", [](const String &args) -> String {
      int a = 0;
      int b = 0;
      if (std::sscanf(args.c_str(), "[%d,%d]", &a, &b) != 2)
        return String("null");
      return String(std::to_string(a + b).c_str());
    }));

    // 1. The page loads, calls a C++ function and gets the reply.
    h.check(h.wait_for_stage("ready", 20.0), "page loads and reports ready", h.report("ready"));
    h.check(h.report_has("call", "\"sum\":5"), "page calls a bound C++ function and gets its reply",
            h.report("call"));

    // 2. C++ sends an event, the page answers it.
    AU_TRY_DISCARD(LaVista::dispatch_window_event(window, "lv-test-ping", "{\"n\":7}"));
    h.wait_for_stage("event", 10.0);
    h.check(h.report_has("event", "\"detail\":{\"n\":7}"), "dispatch_window_event reaches the page with its detail",
            h.report("event"));

    // 3. Script evaluation (a test affordance).
    AU_TRY_DISCARD(LaVista::eval_window_script(
        window, "window.lv_test_report(JSON.stringify({stage:'eval',title:document.title}))"));
    h.wait_for_stage("eval", 10.0);
    h.check(h.report_has("eval", "\"title\":\"LaVista window test\""), "eval_window_script runs in the page",
            h.report("eval"));

    // A function may unbind itself while it runs. What it captured has to live until it returns.
    AU_TRY_DISCARD(LaVista::bind_window_function(
        window, "lv_test_once", [window, text = String("\"a text that is too long to be stored inline\"")](const String &) -> String {
          auto unbound = LaVista::unbind_window_function(window, "lv_test_once");
          return unbound.is_ok() ? String(text) : String("null");
        }));
    AU_TRY_DISCARD(LaVista::eval_window_script(
        window, "window.lv_test_once().then((r) => window.lv_test_report(JSON.stringify({stage:'once',reply:r})))"));
    h.wait_for_stage("once", 10.0);
    h.check(h.report_has("once", "\"reply\":\"a text that is too long to be stored inline\""),
            "a bound function can unbind itself while it runs", h.report("once"));

    // A file that is not there. What the page gets differs, but the app has to live on.
    AU_TRY_DISCARD(LaVista::eval_window_script(
        window, "fetch('/no-such-file.js').then((r) => r.status, () => 404)"
                ".then((s) => window.lv_test_report(JSON.stringify({stage:'missing',status:s})))"));
    h.wait_for_stage("missing", 10.0);
    h.check(h.report_has("missing", "\"status\":404"), "a missing file is not found", h.report("missing"));

    // 4. Title round trip.
    AU_TRY_DISCARD(LaVista::set_window_title(window, "Renamed by the test"));
    AU_TRY_VAR(title, LaVista::get_window_title(window));
    h.check(std::string(title.c_str()) == "Renamed by the test", "set_window_title then get_window_title",
            std::string(title.c_str()));

    // 5. Size round trip. Window managers apply sizes asynchronously, so give it a moment.
    AU_TRY_DISCARD(LaVista::set_window_size(window, 640, 480));
    bool sized = h.pump_until(
        [&] {
          auto size = LaVista::get_window_size(window);
          return size.is_ok() && size.unwrap().first == 640 && size.unwrap().second == 480;
        },
        5.0);
    {
      auto size = LaVista::get_window_size(window);
      std::string got = size.is_ok() ? std::to_string(size.unwrap().first) + "x" + std::to_string(size.unwrap().second)
                                     : std::string("error");
      h.check(sized, "set_window_size then get_window_size is 640x480", got);
    }

    // 6. External file drop, through the same resolve + dispatch path a real OS drop uses.
    {
      const auto drop_file = std::filesystem::temp_directory_path() / "lavista-window-test-drop.txt";
      std::ofstream(drop_file) << "dropped";
      auto payload = LaVista::inject_external_file_drop(window, 100, 100, {drop_file.wstring()});
      h.check(payload.is_ok() && std::string(payload.unwrap().c_str()).find("\"count\":1") != std::string::npos,
              "inject_external_file_drop runs the resolver",
              payload.is_ok() ? std::string(payload.unwrap().c_str()) : std::string(payload.unwrap_err().describe().c_str()));
      h.wait_for_stage("drop", 10.0);
      h.check(h.report_has("drop", "\"detailType\":\"string\",\"detail\":{\"count\":1}"),
              "the drop reaches the page as lavista-external-drop, its detail a JSON string",
              h.report("drop"));
      std::error_code ignored;
      std::filesystem::remove(drop_file, ignored);
    }

#if defined(_WIN32)
    // 6b. Windows: LaVista injects the script that catches an OS file drop on the page and posts the
    // files to the host. A page cannot make a file with a real path, so this drops one made in
    // JavaScript and checks the page side: the script is there, cancels the drop and keeps it from the
    // page's own listeners. (WebView2 refuses to post a file that is not on disk, so nothing reaches the
    // host; a real drag carries real files.)
    {
      AU_TRY_DISCARD(LaVista::eval_window_script(
          window, "let seen = false; const mine = () => { seen = true; };"
                  "window.addEventListener('drop', mine);"
                  "const dt = new DataTransfer(); dt.items.add(new File(['x'], 'made-in-js.txt'));"
                  "const ev = new DragEvent('drop', {bubbles: true, cancelable: true, clientX: 10, clientY: 20,"
                  " dataTransfer: dt});"
                  "document.body.dispatchEvent(ev); window.removeEventListener('drop', mine);"
                  "window.lv_test_report(JSON.stringify({stage: 'capture',"
                  " installed: window.__lavistaDropCapture === true, cancelled: ev.defaultPrevented,"
                  " pageSawIt: seen}));"));
      h.wait_for_stage("capture", 10.0);
      h.check(h.report_has("capture", "\"installed\":true,\"cancelled\":true,\"pageSawIt\":false"),
              "the Windows drop capture is installed and takes file drops before the page", h.report("capture"));
    }
#endif

    // 7. Binary data, where the platform says it has it; elsewhere it must fail rather than drop bytes.
    {
      std::vector<u8> bytes(4096);
      for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<u8>(i & 0xFF);
      bytes.front() = 42;
      bytes.back() = 99;
      auto posted = LaVista::post_binary_data(window, Span<const u8>(bytes.data(), bytes.size()));
      if (LaVista::supports(LaVista::Capability::BinaryPostTransport))
      {
        h.check(posted.is_ok(), "post_binary_data succeeds where supported",
                posted.is_err() ? std::string(posted.unwrap_err().describe().c_str()) : std::string{});
        h.wait_for_stage("binary", 10.0);
        h.check(h.report_has("binary", "\"length\":4096,\"first\":42,\"last\":99"),
                "the page receives the posted bytes intact", h.report("binary"));
      }
      else
      {
        h.check(posted.is_err(), "post_binary_data fails where supports() says it is absent");
      }
    }

    // 8. Clean shutdown.
    auto destroyed = LaVista::destroy_window(window);
    h.check(destroyed.is_ok(), "destroy_window succeeds",
            destroyed.is_err() ? std::string(destroyed.unwrap_err().describe().c_str()) : std::string{});

    // The handle is still here, and names nothing.
    h.check(LaVista::destroy_window(window).is_err() && LaVista::set_window_title(window, "x").is_err() &&
                LaVista::eval_window_script(window, "1").is_err() && LaVista::get_window_size(window).is_err() &&
                !LaVista::update_window(window),
            "a destroyed window cannot be used");
    h.window = {};
    return {};
  }
} // namespace

auto main() -> int
{
  auxid::MainThreadGuard guard;
  Harness h;
  auto result = run(h);
  if (result.is_err())
  {
    std::printf("  FAIL  setup: %s\n", result.unwrap_err().describe().c_str());
    ++h.failures;
  }
  std::printf("%d of %d checks passed\n", h.checks - h.failures, h.checks);
  return h.failures == 0 ? 0 : 1;
}
