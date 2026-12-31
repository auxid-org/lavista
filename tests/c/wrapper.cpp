// LaVista: A Modern Platform for C++ Desktop Apps.
//
// Copyright (C) 2026 I-A-S (ias@iasoft.dev)
// Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
//
// This source code is licensed under the Apache License, Version 2.0.
// A copy of this license is included in the LICENSE file at the root of this project,
// and is also available at <https://www.apache.org/licenses/LICENSE-2.0>.

// Uses the C++17 wrapper without Auxid. With a folder of a page in LAVISTA_WINDOW_TEST_PAGE it opens a real window.

// Microsoft's compiler warns about functions of the standard, such as getenv().
#ifndef _CRT_SECURE_NO_WARNINGS
#  define _CRT_SECURE_NO_WARNINGS
#endif

#include <lavista/lavista.hpp>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace
{
  int failures = 0;

  void expect(bool is_right, const char *what)
  {
    if (is_right)
      return;
    ++failures;
    std::printf("FAILED: %s\n", what);
  }

  template<typename T> auto works(const lavista::Result<T> &result, const char *what) -> bool
  {
    if (result.is_err())
      std::printf("%s\n", result.unwrap_err().describe().c_str());
    expect(result.is_ok(), what);
    return result.is_ok();
  }

  void test_without_window()
  {
    expect(lavista::json_escape_for_string_literal("a\"b") == "\"a\\\"b\"", "escape");
    expect(lavista::json_encode_array(std::vector<std::string>{"a", "b"}) == "[\"a\",\"b\"]", "an array of texts");
    expect(lavista::json_encode_array(std::vector<std::int32_t>{1, 2}) == "[1,2]", "an array of numbers");
    expect(lavista::json_encode_array(std::vector<float>{0.5f}) == "[0.5]", "an array of floats");

    const lavista::Window nothing;
    const auto shown = nothing.show();
    expect(shown.is_err() && shown.unwrap_err().status() == lavista::Status::NotFound, "no window");
    expect(nothing.size().is_err() && nothing.title().is_err() && nothing.is_maximized().is_err(), "and no values");
    expect(!nothing.update() && nothing == lavista::Window() && nothing != lavista::Window(1), "a number");

    // What a callback has captured is freed if it cannot be bound.
    const auto captured = std::make_shared<int>(1);
    expect(nothing.bind_menu_button([captured] {}).is_err(), "nowhere to bind it");
    expect(captured.use_count() == 1, "freed after a failure");
    lavista::set_window_event_listener([captured](lavista::Window, lavista::WindowStateEventKind) {});
    expect(captured.use_count() == 2, "kept while it is needed");
    lavista::clear_window_event_listener();
    expect(captured.use_count() == 1, "freed with the listener");
  }

  void test_window(const std::string &folder)
  {
    lavista::WindowOptions options;
    options.title = "LaVista C++17 test";
    options.spa_bundle_path = folder;
    options.icon_path = folder + "/icon.png";
    options.start_hidden = true;
    auto opened = lavista::Window::create(options);
    if (!works(opened, "open a window"))
      return;
    const lavista::Window window = std::move(opened).unwrap();

    std::string reports;
    const auto captured = std::make_shared<int>(1);
    works(window.bind_event("lv_test_report", [&reports](std::string_view text) { reports += text; }), "an event");
    works(window.bind_function("lv_test_add",
                               [captured](std::string_view arguments) {
                                 return arguments == "[2,3]" ? std::string("5") : std::string("null");
                               }),
          "a function");
    works(window.show(), "show it");
    const auto wait_for = [&](const char *text) {
      for (int i = 0; i < 1000 && reports.find(text) == std::string::npos && window.update(); ++i)
        window.wait_for_events(20);
      return reports.find(text) != std::string::npos;
    };
    expect(wait_for("ready") && wait_for("sum\\\":5"), "the page got the reply of a C++ function");
    works(window.dispatch_event("lv-test-ping", "{\"n\":7}"), "send an event");
    expect(wait_for("n\\\":7"), "the page has answered");

    lavista::set_file_drop_resolver(
        [](std::string_view, std::uint32_t, std::uint32_t, const std::vector<std::string> &paths) {
          return "{\"count\":" + std::to_string(paths.size()) + "}";
        });
    auto dropped = window.inject_file_drop(1, 2, {"/a", "/b"});
    expect(works(dropped, "drop files") && std::move(dropped).unwrap() == "{\"count\":2}", "two files");
    lavista::clear_file_drop_resolver();

    works(window.set_title("Renamed"), "rename it");
    auto title = window.title();
    expect(works(title, "read the title") && std::move(title).unwrap() == "Renamed", "the new title");
    auto displays = lavista::list_displays();
    expect(works(displays, "list the displays") && !std::move(displays).unwrap().empty(), "a display");
    if (lavista::supports(lavista::Capability::BinaryPostTransport))
    {
      const std::vector<unsigned char> bytes(4096, 42);
      works(window.post_binary_data(bytes.data(), bytes.size()), "send bytes");
      expect(wait_for("length\\\":4096"), "the page got the bytes");
    }
    works(window.destroy(), "close it");
    expect(captured.use_count() == 1, "the callback went with its window");
    expect(window.size().is_err(), "it is gone");
  }
} // namespace

auto main() -> int
{
  const char *folder = std::getenv("LAVISTA_WINDOW_TEST_PAGE");
  test_without_window();
  if (folder != nullptr)
    test_window(folder);
  if (failures == 0)
    std::printf("passed, %s a window\n", folder != nullptr ? "with" : "without");
  return failures == 0 ? 0 : 1;
}
