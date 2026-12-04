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

#define WEBVIEW_HEADER
#include <cstdlib>
#include <system_error>
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>

module lavista.internal;

namespace
{
    /* Where the SPA server's port is remembered between launches.
   *
   * Beside the app's own data rather than in a temp dir: it has to outlive a reboot for
   * the origin -- and therefore everything in localStorage -- to survive one. One folder per
   * app, named after its executable, so two LaVista apps never share a port (and with it an
   * origin, and each other's localStorage).
   */
  static auto spa_port_record_path() -> std::string
  {
    const char *const home = std::getenv("HOME");
    const char *const app = getprogname();
    if (home == nullptr || *home == '\0' || app == nullptr || *app == '\0')
    {
      return std::string();
    }
    return std::string(home) + "/Library/Application Support/" + app + "/lavista-spa-port";
  }

  static auto remembered_spa_port() -> std::uint16_t
  {
    const std::string path = spa_port_record_path();
    if (path.empty())
    {
      return 0;
    }
    std::ifstream file(path);
    unsigned long value = 0;
    if (!(file >> value))
    {
      return 0;
    }
    // Registered ports only: a remembered 0 means "none", and anything outside the
    // dynamic range is not something we handed out.
    return (value >= 1024 && value <= 65535) ? static_cast<std::uint16_t>(value) : 0;
  }

  static auto remember_spa_port(std::uint16_t port) -> void
  {
    const std::string path = spa_port_record_path();
    if (path.empty() || port == 0)
    {
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream file(path, std::ios::trunc);
    if (file)
    {
      file << port;
    }
  }

class SpaHttpServer
  {
  public:
    explicit SpaHttpServer(std::filesystem::path root) : root_(std::filesystem::weakly_canonical(std::move(root)))
    {
      socket_ = ::socket(AF_INET, SOCK_STREAM, 0);
      if (socket_ < 0)
      {
        return;
      }
      const int yes = 1;
      (void)::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
      (void)::fcntl(socket_, F_SETFD, FD_CLOEXEC);

      /* The port is part of the ORIGIN, so it has to survive a restart.
       *
       * This bound to port 0 -- a fresh ephemeral port every launch -- which made the SPA
       * origin `http://127.0.0.1:<new port>` different each time. localStorage is
       * per-origin, so everything the workbench remembers there was written into a store
       * that never existed again: most visibly the last workspace, which is why darwin
       * always reopened to the welcome page while win32 and linux (stable
       * `lavista-app://bundle`) restored correctly. Reported in 1.0.11 manual QA.
       *
       * So: remember the port and ask for it again next time. If it is taken -- another
       * process grabbed it, or a previous instance is still shutting down -- fall back to
       * an ephemeral one and remember THAT. Losing the origin once is self-healing and no
       * worse than the old behaviour; keeping it is the normal case.
       */
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      const std::uint16_t remembered = remembered_spa_port();
      bool bound = false;
      if (remembered != 0)
      {
        address.sin_port = htons(remembered);
        bound = ::bind(socket_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0;
      }
      if (!bound)
      {
        address.sin_port = 0;
        bound = ::bind(socket_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0;
      }
      if (!bound || ::listen(socket_, 16) != 0)
      {
        ::close(socket_);
        socket_ = -1;
        return;
      }

      socklen_t address_size = sizeof(address);
      if (::getsockname(socket_, reinterpret_cast<sockaddr *>(&address), &address_size) != 0)
      {
        ::close(socket_);
        socket_ = -1;
        return;
      }
      port_ = ntohs(address.sin_port);
      remember_spa_port(port_);
      std::thread([this] { accept_loop(); }).detach();
    }

    [[nodiscard]] auto port() const -> std::uint16_t { return port_; }

  private:
    static auto hex_value(char value) -> int
    {
      if (value >= '0' && value <= '9')
        return value - '0';
      if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;
      if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;
      return -1;
    }

    static auto decode_path(std::string_view encoded) -> std::string
    {
      std::string decoded;
      decoded.reserve(encoded.size());
      for (std::size_t i = 0; i < encoded.size(); ++i)
      {
        if (encoded[i] == '%' && i + 2 < encoded.size())
        {
          const int high = hex_value(encoded[i + 1]);
          const int low = hex_value(encoded[i + 2]);
          if (high >= 0 && low >= 0)
          {
            decoded.push_back(static_cast<char>((high << 4) | low));
            i += 2;
            continue;
          }
        }
        decoded.push_back(encoded[i]);
      }
      return decoded;
    }

    auto resolve_request_path(std::string_view target, std::filesystem::path &result) const -> bool
    {
      const std::size_t query = target.find_first_of("?#");
      if (query != std::string_view::npos)
      {
        target = target.substr(0, query);
      }
      std::string decoded = decode_path(target);
      if (decoded.empty() || decoded == "/")
      {
        decoded = "/index.html";
      }
      while (!decoded.empty() && decoded.front() == '/')
      {
        decoded.erase(decoded.begin());
      }

      std::error_code ec;
      const std::filesystem::path candidate = std::filesystem::weakly_canonical(root_ / decoded, ec);
      if (ec)
      {
        return false;
      }
      auto root_part = root_.begin();
      auto candidate_part = candidate.begin();
      for (; root_part != root_.end(); ++root_part, ++candidate_part)
      {
        if (candidate_part == candidate.end() || *root_part != *candidate_part)
        {
          return false;
        }
      }
      result = candidate;
      return true;
    }

    static auto content_type(const std::filesystem::path &path) -> const char *
    {
      const std::string extension = path.extension().string();
      if (extension == ".html") return "text/html; charset=utf-8";
      if (extension == ".js" || extension == ".mjs") return "text/javascript; charset=utf-8";
      if (extension == ".css") return "text/css; charset=utf-8";
      if (extension == ".json") return "application/json; charset=utf-8";
      if (extension == ".svg") return "image/svg+xml";
      if (extension == ".png") return "image/png";
      if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
      if (extension == ".gif") return "image/gif";
      if (extension == ".webp") return "image/webp";
      if (extension == ".woff") return "font/woff";
      if (extension == ".woff2") return "font/woff2";
      if (extension == ".ttf") return "font/ttf";
      if (extension == ".wasm") return "application/wasm";
      return "application/octet-stream";
    }

    static auto send_all(int client, const char *data, std::size_t size) -> bool
    {
      while (size != 0)
      {
        const ssize_t sent = ::send(client, data, size, 0);
        if (sent < 0 && errno == EINTR)
        {
          continue;
        }
        if (sent <= 0)
        {
          return false;
        }
        data += sent;
        size -= static_cast<std::size_t>(sent);
      }
      return true;
    }

    static void send_error(int client, int code, const char *reason)
    {
      const std::string body = std::to_string(code) + " " + reason + "\n";
      const std::string header = "HTTP/1.1 " + std::to_string(code) + " " + reason +
                                 "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " +
                                 std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
      (void)send_all(client, header.data(), header.size());
      (void)send_all(client, body.data(), body.size());
    }

    void serve(int client) const
    {
#if defined(SO_NOSIGPIPE)
      const int yes = 1;
      (void)::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
      std::string request;
      request.resize(16384);
      const ssize_t received = ::recv(client, request.data(), request.size(), 0);
      if (received <= 0)
      {
        return;
      }
      request.resize(static_cast<std::size_t>(received));
      const std::size_t line_end = request.find("\r\n");
      const std::size_t method_end = request.find(' ');
      if (line_end == std::string::npos || method_end == std::string::npos)
      {
        send_error(client, 400, "Bad Request");
        return;
      }
      const bool head = request.compare(0, method_end, "HEAD") == 0;
      if (!head && request.compare(0, method_end, "GET") != 0)
      {
        send_error(client, 405, "Method Not Allowed");
        return;
      }
      const std::size_t target_end = request.find(' ', method_end + 1);
      if (target_end == std::string::npos || target_end > line_end)
      {
        send_error(client, 400, "Bad Request");
        return;
      }

      std::filesystem::path path;
      if (!resolve_request_path(std::string_view(request).substr(method_end + 1, target_end - method_end - 1), path) ||
          !std::filesystem::is_regular_file(path))
      {
        const std::string_view target = std::string_view(request).substr(method_end + 1, target_end - method_end - 1);
        std::fprintf(stderr, "LaVista SPA server: 404 for %.*s under %s\n", static_cast<int>(target.size()),
                     target.data(), root_.string().c_str());
        send_error(client, 404, "Not Found");
        return;
      }
      std::ifstream input(path, std::ios::binary);
      if (!input)
      {
        send_error(client, 404, "Not Found");
        return;
      }
      input.seekg(0, std::ios::end);
      const std::streamoff file_size = input.tellg();
      input.seekg(0, std::ios::beg);
      if (file_size < 0)
      {
        send_error(client, 500, "Internal Server Error");
        return;
      }
      const std::string header = "HTTP/1.1 200 OK\r\nContent-Type: " + std::string(content_type(path)) +
                                 "\r\nContent-Length: " + std::to_string(file_size) +
                                 "\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n";
      if (!send_all(client, header.data(), header.size()) || head)
      {
        return;
      }
      char buffer[65536];
      while (input)
      {
        input.read(buffer, sizeof(buffer));
        const std::streamsize count = input.gcount();
        if (count > 0 && !send_all(client, buffer, static_cast<std::size_t>(count)))
        {
          return;
        }
      }
    }

    void accept_loop() const
    {
      for (;;)
      {
        const int client = ::accept(socket_, nullptr, nullptr);
        if (client < 0)
        {
          if (errno == EINTR)
          {
            continue;
          }
          return;
        }
        serve(client);
        ::close(client);
      }
    }

    std::filesystem::path root_;
    int socket_{-1};
    std::uint16_t port_{0};
  };

  /* The live SPA loopback-server port, published for the navigation policy.
   *
   * macOS serves the SPA over `http://127.0.0.1:<port>` (see SpaHttpServer), so unlike the
   * scheme-based origins on win64/linux the SPA origin is only known at runtime. The
   * navigation delegate (window_platform_macos.mm) reads this to build its
   * nav_policy::Context; 0 means "not loaded yet", which the delegate treats as
   * allow-everything so it never mistakes the SPA's own not-yet-known origin for external.
   * Written once on the main thread inside load_spa_bundle_into_webview, read on the main
   * thread from the delegate -- atomic anyway so a stray read is well-defined. */
  std::atomic<std::uint16_t> g_macos_spa_port{0};

  auto server_for(const std::filesystem::path &root) -> SpaHttpServer *
  {
    // These process-lifetime objects are intentionally not destroyed: each
    // server owns a detached accept thread, and the OS closes its socket when
    // the process exits. Avoiding static destruction prevents a thread from
    // observing a partially destroyed registry during shutdown.
    static auto *const mutex = new std::mutex();
    static auto *const servers = new std::map<std::string, std::unique_ptr<SpaHttpServer>>();
    const std::string key = std::filesystem::weakly_canonical(root).string();
    std::lock_guard lock(*mutex);
    auto &server = (*servers)[key];
    if (!server)
    {
      server = std::make_unique<SpaHttpServer>(root);
    }
    return server->port() == 0 ? nullptr : server.get();
  }
} // namespace

namespace LaVista::_internal
{
  auto load_spa_bundle_into_webview(Window window, webview_t w, const filesystem::Path &index_html,
                                    const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    (void)window;
    SpaHttpServer *server = server_for(std::filesystem::path(bundle_dir_abs.string().c_str()));
    if (server == nullptr)
    {
      return fail("failed to start the macOS SPA loopback server");
    }
    // Publish the origin's port so the navigation policy can recognise the SPA's own
    // origin (contract Phase 2b). Set before webview_navigate below, so the delegate sees
    // it by the time the initial navigation is decided.
    g_macos_spa_port.store(server->port(), std::memory_order_relaxed);
    const String entry_name(index_html.filename().generic_string().c_str());
    String url = String("http://127.0.0.1:") + String::format("{}", server->port()) + "/" + entry_name;
    if (!spa_query.empty())
    {
      url += spa_query.c_str()[0] == '?' ? spa_query : String("?") + spa_query;
    }
    return webview_error_to_result(webview_navigate(w, url.c_str()), "webview_navigate(spa bundle)");
  }

  auto platform_load_embedded_bundle() -> Result<BundlePackView>
  {
    return fail("embedded Mach-O SPA bundles are not enabled (dev build serves the SPA from disk)");
  }

  // The SPA's stable origin: the live loopback-server origin. Empty ("") until the SPA has
  // been loaded (port unknown), which the shared policy treats as "no SPA origin to match".
  // (Contract Phase 2b.)
  auto platform_spa_origin_prefix() -> String
  {
    const std::uint16_t port = g_macos_spa_port.load(std::memory_order_relaxed);
    if (port == 0)
    {
      return String();
    }
    return String("http://127.0.0.1:") + String::format("{}", port);
  }
} // namespace LaVista::_internal

// C-linkage accessor for the module-free ObjC++ navigation delegate
// (window_platform_macos.mm): the live SPA loopback port, or 0 before the SPA has loaded.
extern "C" unsigned short lavista_macos_spa_port(void)
{
  return g_macos_spa_port.load(std::memory_order_relaxed);
}
