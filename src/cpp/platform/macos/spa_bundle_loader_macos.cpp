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

#include <auxid/macros.hpp>

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <new> // See file_dialogs.cpp.
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <system_error>
#include <unistd.h>
#include <utility>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

module lavista.internal;

AU_PROFILE(trusted, "sockets, threads and the webview, which are C interfaces. What a request says is read in "
                    "page_server.cpp");

namespace
{
  using namespace au;

  constexpr usize MAX_REQUEST_BYTES = 16384;
  constexpr usize FILE_PART_BYTES = 65536;

  // Where the port is kept between launches: with the data of the app, because it has to survive a reboot. The folder
  // has the name of the executable, so two apps never share a port, and with it an origin and its localStorage.
  auto spa_port_record_path() -> Option<filesystem::Path>
  {
    const char *const home = std::getenv("HOME");
    const char *const app = getprogname();
    if (home == nullptr || *home == '\0' || app == nullptr || *app == '\0')
    {
      return {};
    }
    return filesystem::Path(home) / "Library/Application Support" / app / "lavista-spa-port";
  }

  // 0 if there is none.
  auto remembered_spa_port() -> u16
  {
    const Option<filesystem::Path> path = spa_port_record_path();
    if (!path.has_value())
    {
      return 0;
    }
    std::ifstream file(*path);
    u32 value = 0;
    if (!(file >> value) || value < 1024 || value > 65535)
    {
      return 0;
    }
    return static_cast<u16>(value);
  }

  auto remember_spa_port(u16 port) -> void
  {
    const Option<filesystem::Path> path = spa_port_record_path();
    if (!path.has_value() || port == 0)
    {
      return;
    }
    std::error_code ec;
    filesystem::fs::create_directories(path->parent_path(), ec);
    std::ofstream file(*path, std::ios::trunc);
    if (file)
    {
      file << port;
    }
  }

  auto send_all(int client, StringView data) -> bool
  {
    while (!data.empty())
    {
      const ssize_t sent = ::send(client, data.data(), data.size(), 0);
      if (sent < 0 && errno == EINTR)
      {
        continue;
      }
      if (sent <= 0)
      {
        return false;
      }
      data = data.substr(static_cast<usize>(sent));
    }
    return true;
  }

  // Everything until the empty line after the headers. Empty if the client sends too much, too little or too slowly.
  auto receive_head(int client) -> String
  {
    String head;
    Vec<char> part(4096);
    while (head.size() < MAX_REQUEST_BYTES)
    {
      const ssize_t received = ::recv(client, part.data(), part.size(), 0);
      if (received < 0 && errno == EINTR)
      {
        continue;
      }
      if (received <= 0)
      {
        return {};
      }
      head.append(StringView(part.data(), static_cast<usize>(received)));
      if (const usize end = head.find("\r\n\r\n"); end != String::npos)
      {
        return String(head.substr(0, end));
      }
    }
    return {};
  }

  // Lives until the process ends, because its threads use it.
  class SpaHttpServer
  {
  public:
    explicit SpaHttpServer(filesystem::Path root) : m_root(std::move(root))
    {
      m_socket = ::socket(AF_INET, SOCK_STREAM, 0);
      if (m_socket < 0)
      {
        return;
      }
      const int yes = 1;
      (void) ::setsockopt(m_socket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
      (void) ::fcntl(m_socket, F_SETFD, FD_CLOEXEC);

      // The port is part of the origin, and localStorage belongs to an origin. So this asks for the port of the last
      // launch again. If somebody else has it, a new one is remembered, and the storage starts empty once.
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      const u16 remembered = remembered_spa_port();
      if (!((remembered != 0 && bind_to(address, remembered)) || bind_to(address, 0)) || ::listen(m_socket, 16) != 0)
      {
        close_socket();
        return;
      }
      socklen_t address_size = sizeof(address);
      if (::getsockname(m_socket, reinterpret_cast<sockaddr *>(&address), &address_size) != 0)
      {
        close_socket();
        return;
      }
      m_port = ntohs(address.sin_port);
      m_host = String::format("127.0.0.1:{}", m_port);

      const auto accept_all = +[](void *server) -> void * {
        static_cast<const SpaHttpServer *>(server)->accept_loop();
        return nullptr;
      };
      if (!start_thread(accept_all, this))
      {
        close_socket();
        m_port = 0;
        return;
      }
      remember_spa_port(m_port);
    }

    SpaHttpServer(const SpaHttpServer &) = delete;
    auto operator=(const SpaHttpServer &) -> SpaHttpServer & = delete;

    // 0 if it could not start.
    [[nodiscard]] auto port() const -> u16
    {
      return m_port;
    }

    [[nodiscard]] auto root() const -> const filesystem::Path &
    {
      return m_root;
    }

  private:
    struct Connection
    {
      const SpaHttpServer *server;
      int client;
    };

    static auto start_thread(void *(*entry)(void *), void *argument) -> bool
    {
      pthread_t thread{};
      if (::pthread_create(&thread, nullptr, entry, argument) != 0)
      {
        return false;
      }
      (void) ::pthread_detach(thread);
      return true;
    }

    auto bind_to(sockaddr_in &address, u16 port) const -> bool
    {
      address.sin_port = htons(port);
      return ::bind(m_socket, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0;
    }

    auto close_socket() -> void
    {
      ::close(m_socket);
      m_socket = -1;
    }

    // The file behind a path, if it is inside the root, also after following links.
    auto find_file(const String &path) const -> Option<filesystem::Path>
    {
      std::error_code ec;
      const filesystem::Path file = filesystem::fs::weakly_canonical(m_root / filesystem::make_path(path), ec);
      if (ec || !filesystem::fs::is_regular_file(file, ec) || ec)
      {
        return {};
      }
      auto part = file.begin();
      for (const filesystem::Path &root_part : m_root)
      {
        if (part == file.end() || *part != root_part)
        {
          return {};
        }
        ++part;
      }
      return file;
    }

    static auto send_error(int client, u16 status, bool head_only) -> void
    {
      const String body = String::format("{}\n", status);
      if (send_all(client, lavista::_internal::page_response_head(status, "text/plain; charset=utf-8", body.size())) &&
          !head_only)
      {
        (void) send_all(client, body);
      }
    }

    auto serve(int client) const -> void
    {
      const int yes = 1;
      (void) ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
      // A browser opens connections that it may never use.
      const timeval patience{.tv_sec = 30, .tv_usec = 0};
      (void) ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));

      const String head = receive_head(client);
      if (head.empty())
      {
        return;
      }
      const lavista::_internal::PageRequest request = lavista::_internal::parse_page_request(head, m_host);
      if (request.status != 200)
      {
        send_error(client, request.status, request.head_only);
        return;
      }
      const Option<filesystem::Path> path = find_file(request.path);
      std::ifstream input;
      std::error_code ec;
      u64 left = 0;
      if (path.has_value())
      {
        input.open(*path, std::ios::binary);
        left = filesystem::fs::file_size(*path, ec);
      }
      if (!path.has_value() || !input || ec)
      {
        // Not the logger of Auxid, which only threads that Auxid started have.
        std::fprintf(stderr, "LaVista SPA server: no file for %s\n", request.path.c_str());
        send_error(client, 404, request.head_only);
        return;
      }

      if (!send_all(client, lavista::_internal::page_response_head(
                                200, lavista::_internal::content_type_of(request.path), left)) ||
          request.head_only)
      {
        return;
      }
      // On the heap: Auxid refuses functions whose variables are larger than the guard page of a stack.
      Vec<char> buffer(FILE_PART_BYTES);
      while (left > 0 && input)
      {
        const u64 wanted = left < FILE_PART_BYTES ? left : FILE_PART_BYTES;
        input.read(buffer.data(), static_cast<std::streamsize>(wanted));
        const auto count = static_cast<usize>(input.gcount());
        if (count == 0 || !send_all(client, StringView(buffer.data(), count)))
        {
          return;
        }
        left -= count;
      }
    }

    // One thread for each connection, so that an idle one holds up nobody.
    auto accept_loop() const -> void
    {
      for (;;)
      {
        const int client = ::accept(m_socket, nullptr, nullptr);
        if (client < 0)
        {
          if (errno == EINTR || errno == ECONNABORTED)
          {
            continue;
          }
          if (errno == EMFILE || errno == ENFILE)
          {
            ::usleep(10'000); // Until some of the open files are closed again.
            continue;
          }
          return;
        }
        (void) ::fcntl(client, F_SETFD, FD_CLOEXEC);

        const auto serve_one = +[](void *argument) -> void * {
          const Box<Connection> connection(static_cast<Connection *>(argument));
          connection->server->serve(connection->client);
          ::close(connection->client);
          return nullptr;
        };
        Connection *const connection = make_box<Connection>(this, client).release();
        if (!start_thread(serve_one, connection))
        {
          (void) serve_one(connection);
        }
      }
    }

    filesystem::Path m_root;
    String m_host;
    int m_socket = -1;
    u16 m_port = 0;
  };

  // The port of the page's origin, or 0 before the first page. The navigation policy needs it, on the main thread.
  std::atomic<u16> g_macos_spa_port{0};

  // For the main thread, like everything that makes windows.
  auto server_for(const filesystem::Path &folder) -> const SpaHttpServer *
  {
    std::error_code ec;
    const filesystem::Path root = filesystem::fs::weakly_canonical(folder, ec);
    if (ec)
    {
      return nullptr;
    }
    // Never destroyed, because the threads of the servers run until the process ends.
    static auto *const servers = make_box<Vec<const SpaHttpServer *>>().release();
    for (const SpaHttpServer *const server : *servers)
    {
      if (server->root() == root)
      {
        return server;
      }
    }
    auto server = make_box<SpaHttpServer>(root);
    if (server->port() == 0)
    {
      return nullptr;
    }
    servers->push_back(server.release());
    return servers->back();
  }
} // namespace

namespace lavista::_internal
{
  auto load_spa_bundle_into_webview(Window window, webview_t w, const filesystem::Path &index_html,
                                    const filesystem::Path &bundle_dir_abs, const String &spa_query) -> Result<void>
  {
    (void) window;
    const SpaHttpServer *const server = server_for(bundle_dir_abs);
    if (server == nullptr)
    {
      return fail(Status::Failed, "failed to start the macOS SPA loopback server");
    }
    // Before navigating, so that the policy already knows the origin of the page.
    g_macos_spa_port.store(server->port(), std::memory_order_relaxed);
    String url = platform_spa_origin_prefix() + "/" + percent_encode_path(utf8_of(index_html.filename()));
    if (!spa_query.empty())
    {
      url += spa_query.starts_with("?") ? spa_query : String("?") + spa_query;
    }
    return webview_error_to_result(webview_navigate(w, url.c_str()), "webview_navigate(spa bundle)");
  }

  auto platform_load_embedded_bundle() -> Result<BundlePackView>
  {
    return fail(Status::Unsupported, "embedded Mach-O SPA bundles are not enabled (dev build serves the SPA from disk)");
  }

  // Empty until the first page, which the policy treats as having no origin to compare with.
  auto platform_spa_origin_prefix() -> String
  {
    const u16 port = g_macos_spa_port.load(std::memory_order_relaxed);
    if (port == 0)
    {
      return String();
    }
    return String("http://127.0.0.1:") + String::format("{}", port);
  }
} // namespace lavista::_internal

// C-linkage accessor for the module-free ObjC++ navigation delegate
// (window_platform_macos.mm): the live SPA loopback port, or 0 before the SPA has loaded.
extern "C" unsigned short lavista_macos_spa_port(void)
{
  return g_macos_spa_port.load(std::memory_order_relaxed);
}
