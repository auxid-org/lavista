<div align="center">
  <img src="logo.png" alt="LaVista Logo" width="190" style="border-radius: 1.15rem;"/>
  <br/>

  <img src="https://img.shields.io/badge/license-Apache_2.0-darkblue.svg" alt="License"/>
  <img src="https://img.shields.io/badge/standard-C%2B%2B20-darkred.svg" alt="C++ Standard"/>
  <img src="https://img.shields.io/badge/compiler-Clang_21+-darkgreen.svg" alt="Compiler"/>
  <img src="https://img.shields.io/badge/platforms-Windows | macOS | Linux-darkslateblue.svg" alt="Platforms"/>

  <p style="padding-top: 0.2rem;">
    <b>LaVista: A Modern Platform for C++ Desktop Apps.</b>
  </p>
</div>

LaVista is a C++20 library for desktop apps whose window content is a web page. You write the app logic in C++ and the interface as a single-page app (SPA), and LaVista puts the SPA in a native window. It uses the webview the operating system already has, so an app ships without a browser engine of its own. It is built on [Auxid](https://github.com/auxid-org/libauxid), and the API is free functions in the `LaVista` namespace, from `import lavista;`.

<div align="center">
  <img src="example.png" alt="The iavis-cube example on macOS" width="640"/>
  <br/>
  <sub>The iavis-cube example on macOS</sub>
</div>

## Use of AI in LaVista

LaVista is built on [Auxid](https://github.com/auxid-org/libauxid), IASoft's effort to build a platform that lets AI agents write safer and more stable code. **Human engineers make the design and architectural decisions and direct the agents that write the actual code.** As our [AI-Human Map](AI-Human-Map.md) shows, **most of LaVista was written this way: by agents, led by IASoft engineers.**

We're watching with curiosity how AI is shaping our industry. It's already a core part of software engineering, and we seem to be heading towards a future where agents write most production code.

## Status

hello-lavista has been built and run on macOS arm64 (Homebrew LLVM), Windows 10 x64 (Clang 23) and Ubuntu 26.04 x64 (Clang 21). The Windows check ran in a VM without a GPU, so WebGPU drawing there is not yet tested on real hardware.

## Quick start

### Linking

LaVista has three interfaces. Which one you use depends on your compiler:

| Your compiler | Interface | Link with |
| --- | --- | --- |
| Clang 21 or newer (22 on Windows), with C++20 or newer | C++ modules: `import lavista;` | `LaVista` |
| Any other C++ compiler, with C++17 or newer | [lavista.hpp](include/lavista/lavista.hpp), a header-only wrapper in standard C++ | `lavista::lavista` |
| Any C compiler, with C99 or newer | [lavista.h](include/lavista/lavista.h), a plain C header | `lavista::lavista` |

The modules are the first choice, because [Auxid's validator](https://github.com/auxid-org/auxid-cli) can check the code that uses them. Clang builds them together with your program, so both need the same C++ standard.

The two headers use LaVista as a shared library with a C API, so your compiler and C++ standard don't have to match the ones it was built with. Building that library still takes Clang. The C++ wrapper has the names and classes of the modules, and CI tests it with GCC and Microsoft's `cl`. Use either the modules or the wrapper in one file, not both. [C and other compilers](#c-and-other-compilers) shows how to install and use it.

### A first program

In a project made with `auxid new`, `auxid add package lavista` is all it takes. Otherwise:

You need CMake 3.28 or newer and Clang 21 or newer. Other compilers can use the [C API](#c-and-other-compilers). On macOS use Homebrew LLVM (`brew install llvm ninja`), because AppleClang can't build C++20 modules. On Windows, Clang must be version 22 or newer for the VS 2026 standard library; the Clang that ships with Visual Studio is older, so install LLVM separately. On Linux you also need the GTK 4 and WebKitGTK 6.0 development packages (`libgtk-4-dev libwebkitgtk-6.0-dev` on Debian and Ubuntu).

```cmake
cmake_minimum_required(VERSION 3.28)
project(my_app C CXX)
if(APPLE)
  enable_language(OBJC OBJCXX)
endif()

include(FetchContent)

FetchContent_Declare(
  LaVista
  GIT_REPOSITORY https://github.com/auxid-org/lavista.git
  GIT_TAG        main  # pin a commit
)
FetchContent_MakeAvailable(LaVista)

auxid_setup_project()

add_executable(my_app main.cpp)
set_target_properties(my_app PROPERTIES CXX_SCAN_FOR_MODULES ON)
target_link_libraries(my_app PRIVATE LaVista)
```

`main.cpp`, which opens a window on the page in `web/`:

```cpp
#include <auxid/macros.hpp>

import lavista;

using namespace au;

auto run() -> Result<void>
{
  lavista::WindowOptions options;
  options.title = "My App";
  options.spa_bundle_path = "web";  // a folder with index.html, e.g. a Vite or Astro dist/
  options.icon_path = "web/icon.png";
  options.width = 1024;
  options.height = 768;

  AU_TRY_VAR(window, lavista::Window::create(options));

  // Sleep until there is something to do; stop when the window closes.
  while (window.update())
    window.wait_for_events();

  return window.destroy();
}

auto main() -> int
{
  auxid::MainThreadGuard guard;
  auto result = run();
  if (result.is_err())
  {
    auxid::get_thread_logger().error("{}", result.unwrap_err());
    return 1;
  }
  return 0;
}
```

The page is plain HTML, CSS and JavaScript, with no build step needed. LaVista serves the folder to the webview and draws a title bar with the window controls above it. [examples/hello-lavista](examples/hello-lavista) is this program with a small page.

[examples/iavis-cube](examples/iavis-cube) runs [IAVis](https://github.com/auxid-org/iavis)' cube, built to WebAssembly, inside a LaVista window. The page draws with WebGPU where the webview has it, and with WebGL 2 elsewhere. The C++ host passes the page its starting settings (`--no-shadows`) and shows the frame rate the page reports in the window title. Run `examples/iavis-cube/build-iavis-web.sh` once, with emsdk 7.0.1 active, to build the IAVis files; without them the page says what is missing. It has drawn with WebGPU on macOS (WKWebView), and with WebGL 2 on Linux (WebKitGTK). WebView2 on Windows has WebGPU as well, but that has only been tried in a VM without a GPU, before the example had WebGL 2.

## What's in it

### Platforms

| Platform | Webview | Notes |
| --- | --- | --- |
| Windows | WebView2 (Edge's Chromium) | x64. Needs the WebView2 runtime, which Windows 10 and 11 normally have. WebGPU is in the page |
| macOS | WKWebView, through native Cocoa code | arm64. WebGPU works in the page |
| Linux | WebKitGTK 6.0 on GTK 4 | x64. WebGL 2 works in the page. No WebGPU: WebKitGTK 2.52 has a WebGPU setting, but turning it on still gives the page no `navigator.gpu` |

### Features

**Windows.** Create, show, hide, move, resize, maximize, minimize and fullscreen windows, and read their placement. `Window::bind_before_close` lets the app ask before a window closes. `list_displays` lists the monitors, and `WindowOptions.display_index` picks one.

**Title bar.** By default LaVista draws a title bar with the window's icon, title and controls. `Window::set_titlebar` replaces it with your own HTML, and `Window::set_drag_strip` lets part of the page drag the window instead.

**C++ and the page.** `Window::bind_function` makes a C++ function callable from JavaScript, and `Window::bind_event` and `Window::dispatch_event` send events both ways. `Window::eval_script` runs JavaScript in the page. `Window::post_binary_data` sends raw bytes to the page without encoding them as text, and the [liblavista](JavaScript/liblavista) package receives them there.

**Errors.** What can fail returns an `au::Result`. Its error has a sentence and a status that a program can act on: `Status::NotFound` for a window that was destroyed, `Status::Unsupported` for what a platform does not have.

**Desktop.** File and folder dialogs, dragging files into and out of the window, moving files to the trash, showing a file in Finder or Explorer, opening links in the default browser, and the system's light or dark setting.

**Navigation.** The page's own routes stay in the window, `http`, `https` and `mailto` links open in the system browser, and a file dropped on the page never replaces it. Every platform makes that decision in the same code.

**Embedded pages.** `lavista_embed_bundle(<target> DIR <dist-dir>)` packs a built SPA into the executable, and `load_embedded_bundle()` serves it from there, so the app ships as one file. This works on Windows and Linux.

**Asking what works.** `supports(Capability)` says whether the current platform can do something, such as dragging files out or raising a window, so code can branch on it instead of guessing. [docs/CONTRACT.md](docs/CONTRACT.md) has the rules each platform follows.

## C and other compilers

[lavista.h](include/lavista/lavista.h) is the same API for C99, in a shared library that works with every C and C++ compiler. [lavista.hpp](include/lavista/lavista.hpp) wraps it for C++17, header-only, with the names and classes of the modules.

```bash
cmake --install out/build/LaVista-x64-linux --config Release --component lavista --prefix <somewhere>
```

```cmake
find_package(lavista 0.1 REQUIRED)
target_link_libraries(my_app PRIVATE lavista::lavista)
```

```cpp
#include <lavista/lavista.hpp>

#include <cstdio>
#include <utility>

int main()
{
  lavista::WindowOptions options;
  options.title = "My App";
  options.spa_bundle_path = "web"; // a folder with index.html
  auto made = lavista::Window::create(options);
  if (!made)
  {
    std::puts(made.unwrap_err().describe().c_str());
    return 1;
  }

  const lavista::Window window = std::move(made).unwrap();
  while (window.update())
    window.wait_for_events();
  return window.destroy() ? 0 : 1;
}
```

A page that is packed into your program works too: give its bytes to `spa_bundle_pack`. Only `load_embedded_bundle()`, which finds them for you, is left out.

## Building and testing

```bash
cmake --preset LaVista-arm64-darwin
cmake --build --preset LaVista-arm64-darwin --config Release
ctest --preset LaVista-arm64-darwin
```

| Target | Presets |
| --- | --- |
| macOS | `LaVista-arm64-darwin` |
| Linux | `LaVista-x64-linux`, `LaVista-arm64-linux` |
| Windows | `LaVista-x64-windows-clang`, `LaVista-arm64-windows-clang` |

Examples and tests build when LaVista is the top-level project. `TestSuite` holds the tests that need no window (the navigation policy, file-dialog filters, JSON helpers, the embedded-bundle format, the pages and scripts that LaVista writes, and the requests that its macOS page server reads). `WindowTests` opens a real window and checks the round trips between C++ and the page: function calls, events both ways, script evaluation, title and size, file drops and binary data. It needs a desktop session, so configure with `-DLAVISTA_WINDOW_TESTS=ON` to make `ctest` run it; CI does this on every platform, under Xvfb on Linux. `LAVISTA_TEST_AFFORDANCES`, on by default, compiles in the hooks tests use to drive a window, such as running scripts and faking file drops. Turn it off for release builds; the API stays the same.

Code that reads what a page, a file or a bundle says passes the Strict checks of [Auxid](https://github.com/auxid-org/libauxid). The code that talks to the system and the webview is marked as trusted, with the reason, because it works with raw handles that no tool can check. To run the checks, install the [`auxid` command](https://github.com/auxid-org/auxid-cli) and run:

```bash
auxid validate
```

After changing code, commit it and run `python3 tools/authorship_map.py` to update the [AI-Human Map](AI-Human-Map.md). CI checks that it is up to date.

## Dependencies

[webview](https://github.com/webview/webview) and [Native File Dialog Extended](https://github.com/btzy/nativefiledialog-extended) are downloaded at build time and keep their own licenses. `stb_image.h` from [stb](https://github.com/nothings/stb) is copied into [third_party/stb](third_party/stb), under its MIT or public domain license.

## License

Copyright © 2026 IASoft (PVT) LTD. Licensed under the [Apache License, Version 2.0](LICENSE).
