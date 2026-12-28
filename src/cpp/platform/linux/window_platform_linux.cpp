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

#include <functional> // S5 window-event listener

#include <gdk/gdk.h>
#include <gdk/gdkmemorytexture.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <webkit/webkit.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib> // std::getenv (drag-out temp base: XDG_RUNTIME_DIR)
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <sys/types.h> // pid_t (shell-integration op family: fork/exec of xdg-open, gio, dbus-send)
#include <sys/wait.h>  // waitpid
#include <unistd.h>    // fork / execlp / _exit

#if defined(GDK_WINDOWING_WAYLAND)
#  include <gdk/wayland/gdkwayland.h>
#endif
#if defined(GDK_WINDOWING_X11)
#  include <X11/Xlib.h>
#  include <X11/Xutil.h> // XSetClassHint
#  include <gdk/x11/gdkx.h>
#undef Status // X11 has a macro with this name, and we have au::Status.
#endif

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <navigation_policy.hpp> // the single navigation-policy decision

module lavista.internal;

AU_PROFILE(trusted, "GTK, GDK, WebKitGTK and X11 are C libraries with raw handles, which call back on the main "
                    "thread");

namespace lavista::_internal
{
  namespace
  {
    // WebKitWebContext is shared by every webview created through webview.h, and
    // custom URI schemes can only be registered once per context. Keep the
    // callback process/context-wide, then recover the owning LaVista window from
    // the WebKitWebView that issued each request. This also keeps the callback
    // from retaining a Window_T after that window (for example a short-lived
    // startup window) has been destroyed.
    inline constexpr char LAVISTA_WINDOW_STATE_KEY[] = "lavista-window-state";
    inline constexpr char LAVISTA_URI_SCHEMES_REGISTERED_KEY[] = "lavista-uri-schemes-registered";

    struct LinuxClipboardRead
    {
      GMainLoop *loop = nullptr;
      GCancellable *cancellable = nullptr;
      gchar *text = nullptr;
      GError *error = nullptr;
      bool completed = false;
      bool abandoned = false;
    };

    /* How many clipboard reads are on the stack.
     *
     * GDK's read is async, and this file bridges it to the synchronous op the other two
     * platforms implement natively by running a nested main loop. Pumping that loop can
     * re-enter the host, so a second read could begin while the first is still waiting --
     * which used to be refused outright with "already pending", a failure neither win64
     * nor macOS can produce.
     *
     * Nesting main loops is ordinary GLib (it is how modal dialogs work) and each read
     * owns its own loop and state, so the nesting itself is safe. The counter is kept
     * only to bound it: a clipboard read that somehow drives another clipboard read would
     * otherwise recurse until the stack ran out, and a bounded honest failure beats that.
     */
    static int linux_clipboard_read_depth = 0;
    static constexpr int LINUX_CLIPBOARD_MAX_READ_DEPTH = 4;

    static auto linux_clipboard_read_free(LinuxClipboardRead *read) -> void
    {
      if (read->text != nullptr)
      {
        g_free(read->text);
      }
      if (read->error != nullptr)
      {
        g_error_free(read->error);
      }
      g_object_unref(read->cancellable);
      g_main_loop_unref(read->loop);
      delete read;
    }

    static auto linux_clipboard_read_done(GObject *source, GAsyncResult *result, gpointer user_data) -> void
    {
      auto *const read = static_cast<LinuxClipboardRead *>(user_data);
      read->text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, &read->error);
      read->completed = true;
      if (read->abandoned)
      {
        linux_clipboard_read_free(read);
        return;
      }
      g_main_loop_quit(read->loop);
    }

    static auto linux_clipboard_read_timeout(gpointer user_data) -> gboolean
    {
      auto *const read = static_cast<LinuxClipboardRead *>(user_data);
      if (!read->completed)
      {
        g_cancellable_cancel(read->cancellable);
        g_main_loop_quit(read->loop);
      }
      return G_SOURCE_REMOVE;
    }

    static auto linux_bind_webview_to_window(GtkWidget *webview_widget, Window_T &state) -> void
    {
      g_object_set_data(G_OBJECT(webview_widget), LAVISTA_WINDOW_STATE_KEY, window_to_argument(state.handle));
    }

    static auto linux_window_for_uri_request(WebKitURISchemeRequest *request) -> Window_T *
    {
      WebKitWebView *const webview = webkit_uri_scheme_request_get_web_view(request);
      if (webview == nullptr)
      {
        return nullptr;
      }
      return window_ptr(window_from_argument(g_object_get_data(G_OBJECT(webview), LAVISTA_WINDOW_STATE_KEY)));
    }

    // ---- Popup (auxiliary window) host state ---------------------------------------
    //
    // Backs the SPA's window.open('about:blank'). One record per live popup so a theme change can
    // recolour every popup title bar at once and teardown stays ordered; the exact
    // peer of win64's PopupState/g_popups. Everything here runs on the GTK main
    // thread, so no locking.
    struct LinuxPopupState
    {
      GtkWindow *popup_window{nullptr};
      GtkWidget *content_webview{nullptr}; // WebKitWebView; owned by the box/window
      GtkWidget *content_box{nullptr};     // vertical box: titlebar strip + content
      GtkWindow *titlebar_placeholder{nullptr};
      webview_t titlebar_webview{nullptr};
      // Temp HTML file backing the title-bar webview (popups aren't Window_T, so this
      // is tracked here and removed at teardown instead of via Window_T::temp_files).
      filesystem::Path titlebar_temp_html{};
      // The opener; URI-scheme requests from the popup document resolve through it.
      // Nulled by linux_detach_popups_from_window when the opener dies first.
      Window parent_window;
      guint titlebar_idle_id{0};
      guint close_fallback_timer_id{0};
      // Set once a native close (titlebar button / WM close) has asked the page to
      // close via webkit_web_view_try_close; marks the fallback timer live.
      bool close_requested{false};
    };

    // Every live popup. Registered at creation, removed in the GtkWindow "destroy"
    // handler -- all on the UI thread.
    std::vector<LinuxPopupState *> g_linux_popups;

    // Main-window title-bar defaults + last theme colours, recorded so a popup's host
    // title bar is identical to the main window's. See platform_set_popup_titlebar_*
    // (the win64 globals of the same names are the reference).
    String g_popup_titlebar_theme;
    String g_popup_titlebar_icon_path;
    String g_popup_titlebar_bg;
    String g_popup_titlebar_fg;
    String g_popup_titlebar_border;

    // Height (device px) reserved at the top of a popup for the host-drawn title bar,
    // matching the main window's default titlebar_height_px (win64:
    // POPUP_TITLEBAR_HEIGHT_PX). The requested content size sits below this strip.
    inline constexpr int LINUX_POPUP_TITLEBAR_HEIGHT_PX = 40;

    // JSON string literal (quoted + escaped) for embedding text in webview_eval
    // scripts -- the Linux peer of win64_json_escape.
    static auto linux_json_escape(const String &in) -> String
    {
      String out;
      out.push_back('"');
      for (usize i = 0; i < in.size(); ++i)
      {
        const unsigned char c = static_cast<unsigned char>(in.c_str()[i]);
        switch (c)
        {
        case '"':
          out += "\\\"";
          break;
        case '\\':
          out += "\\\\";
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
          if (c < 0x20)
          {
            char buf[8];
            (void) std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
            out += buf;
          }
          else
          {
            out.push_back(static_cast<char>(c));
          }
          break;
        }
      }
      out.push_back('"');
      return out;
    }

    // The opener window is going away: popups keyed to it must not dangle. Their
    // content webviews resolve URI-scheme requests through LAVISTA_WINDOW_STATE_KEY
    // (a nullptr there already answers a clean 404), and nothing may touch the freed
    // Window_T afterwards.
    static auto linux_detach_popups_from_window(Window window) -> void
    {
      if (!is_open(window))
      {
        return;
      }
      for (LinuxPopupState *const st : g_linux_popups)
      {
        if (st != nullptr && st->parent_window == window)
        {
          st->parent_window = {};
          if (st->content_webview != nullptr)
          {
            g_object_set_data(G_OBJECT(st->content_webview), LAVISTA_WINDOW_STATE_KEY, nullptr);
          }
        }
      }
    }

    static auto linux_apply_native_app_webview_settings(GtkWidget *webview_widget) -> void
    {
      WebKitWebView *const webview = WEBKIT_WEB_VIEW(webview_widget);
      const GdkRGBA background{71.0 / 255.0, 85.0 / 255.0, 105.0 / 255.0, 1.0};
      webkit_web_view_set_background_color(webview, &background);
      webkit_web_view_set_zoom_level(webview, 1.0);
      g_signal_connect(webview, "notify::zoom-level",
                       G_CALLBACK(+[](WebKitWebView *view, GParamSpec *, gpointer) {
                         if (webkit_web_view_get_zoom_level(view) != 1.0)
                         {
                           webkit_web_view_set_zoom_level(view, 1.0);
                         }
                       }),
                       nullptr);

      WebKitSettings *const settings = webkit_web_view_get_settings(webview);
      if (settings != nullptr)
      {
        // A page may call window.open('about:blank') from an async continuation,
        // e.g. AFTER a drag gesture ends, and WebKitGTK's "only under a user
        // gesture" default drops such an open before the `create` signal ever
        // fires. WebView2 and WKWebView route every
        // scripted open through the embedder unconditionally; opt WebKitGTK into
        // the same contract. Policy still lives in ONE place: the `create`
        // handler (on_webkit_create) decides what each open becomes.
        webkit_settings_set_javascript_can_open_windows_automatically(settings, TRUE);
#if defined(NDEBUG)
        webkit_settings_set_enable_developer_extras(settings, FALSE);
#else
        webkit_settings_set_enable_developer_extras(settings, TRUE);
#endif
      }

      // The app scheme is backed by the current on-disk build, so browser-style
      // persistent caching only risks serving stale SPA assets after a rebuild.
      if (WebKitWebContext *const context = webkit_web_view_get_context(webview); context != nullptr)
      {
        webkit_web_context_set_cache_model(context, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
      }

      // Navigation policy. WebKitGTK's default action for an uncancelled external file
      // drop is to NAVIGATE the webview to the dropped file:// URI -- which replaces the
      // whole page with a raw file rendering, unrecoverably (Chromium refuses file:
      // top-level navigations from web origins; WebKitGTK has no such rule for our app
      // scheme). The same hole lets any
      // page-initiated navigation escape the app. The decision itself lives in ONE place
      // for all three platforms -- nav_policy::decide; this hook only
      // feeds it the URL and acts on the verdict. NEW_WINDOW_ACTION and RESPONSE decisions
      // fall through untouched so the `create` handler (on_webkit_create) keeps owning
      // popups.
      //
      // Frame scoping: WebKitGTK raises decide-policy NAVIGATION_ACTION for the main frame
      // AND subframes, and this hook governs both. A subframe on the SPA's own origin or
      // about: stays; anything else gets the same verdict a top-level navigation would. The
      // win64/macOS hooks are main-frame-only by engine
      // mechanics, but the POLICY they consult is identical.
      g_signal_connect(webview, "decide-policy",
                       G_CALLBACK(+[](WebKitWebView *, WebKitPolicyDecision *decision,
                                      WebKitPolicyDecisionType type, gpointer) -> gboolean {
                         if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION)
                         {
                           return FALSE; // not ours: new-window and response decisions keep their defaults
                         }
                         WebKitNavigationAction *const action =
                             webkit_navigation_policy_decision_get_navigation_action(
                                 WEBKIT_NAVIGATION_POLICY_DECISION(decision));
                         WebKitURIRequest *const request =
                             action != nullptr ? webkit_navigation_action_get_request(action) : nullptr;
                         const char *const uri = request != nullptr ? webkit_uri_request_get_uri(request) : nullptr;
                         if (uri == nullptr || uri[0] == '\0')
                         {
                           return FALSE;
                         }
                         const String origin = platform_spa_origin_prefix();
                         const nav_policy::Context ctx{std::string_view(origin.c_str(), origin.size())};
                         switch (nav_policy::decide(ctx, nav_policy::NavKind::TopLevel, std::string_view(uri)))
                         {
                         case nav_policy::Verdict::AllowInPlace:
                           return FALSE; // allowed: WebKit proceeds normally
                         case nav_policy::Verdict::OpenOsBrowser:
                           (void) g_app_info_launch_default_for_uri(uri, nullptr, nullptr);
                           webkit_policy_decision_ignore(decision);
                           return TRUE; // handled: the in-app navigation is refused, opened externally
                         case nav_policy::Verdict::Deny:
                         default:
                           webkit_policy_decision_ignore(decision);
                           return TRUE; // handled: the in-app navigation is refused
                         }
                       }),
                       nullptr);
    }

    // MIME type for an SPA bundle file, keyed on extension. WebKit is strict about the
    // content type for module scripts and wasm, so cover everything a page is likely to ship.
    static auto spa_app_mime(const std::string &path) -> const char *
    {
      const auto dot = path.find_last_of('.');
      const std::string ext = (dot == std::string::npos) ? std::string() : path.substr(dot + 1);
      if (ext == "html" || ext == "htm")
        return "text/html";
      if (ext == "js" || ext == "mjs" || ext == "cjs")
        return "text/javascript";
      if (ext == "css")
        return "text/css";
      if (ext == "json" || ext == "map")
        return "application/json";
      if (ext == "wasm")
        return "application/wasm";
      if (ext == "svg")
        return "image/svg+xml";
      if (ext == "png")
        return "image/png";
      if (ext == "jpg" || ext == "jpeg")
        return "image/jpeg";
      if (ext == "gif")
        return "image/gif";
      if (ext == "webp")
        return "image/webp";
      if (ext == "ico")
        return "image/x-icon";
      if (ext == "woff2")
        return "font/woff2";
      if (ext == "woff")
        return "font/woff";
      if (ext == "ttf")
        return "font/ttf";
      if (ext == "otf")
        return "font/otf";
      if (ext == "txt")
        return "text/plain";
      return "application/octet-stream";
    }

    static auto linux_gtk_window_move(GtkWindow *window, int x, int y) -> void
    {
#if defined(GDK_WINDOWING_X11)
      GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window));
      if (surface == nullptr || !GDK_IS_X11_SURFACE(surface))
      {
        return;
      }
      GdkDisplay *const gdk_display = gdk_surface_get_display(surface);
      ::Display *const xdisplay = gdk_x11_display_get_xdisplay(gdk_display);
      const ::Window xwin = gdk_x11_surface_get_xid(surface);
      if (xdisplay == nullptr || xwin == 0)
      {
        return;
      }
      XMoveWindow(xdisplay, xwin, x, y);
#else
      (void) window;
      (void) x;
      (void) y;
#endif
    }

    static auto linux_gtk_window_position(GtkWindow *window, int &x, int &y) -> bool
    {
#if defined(GDK_WINDOWING_X11)
      GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window));
      if (surface == nullptr || !GDK_IS_X11_SURFACE(surface))
      {
        return false;
      }
      GdkDisplay *const gdk_display = gdk_surface_get_display(surface);
      ::Display *const xdisplay = gdk_x11_display_get_xdisplay(gdk_display);
      const ::Window xwin = gdk_x11_surface_get_xid(surface);
      if (xdisplay == nullptr || xwin == 0)
      {
        return false;
      }

      ::Window child = 0;
      int root_x = 0;
      int root_y = 0;
      if (XTranslateCoordinates(xdisplay, xwin, DefaultRootWindow(xdisplay), 0, 0, &root_x, &root_y, &child) == 0)
      {
        return false;
      }
      x = root_x;
      y = root_y;
      return true;
#else
      (void) window;
      (void) x;
      (void) y;
      return false;
#endif
    }

    static auto linux_memory_texture_from_rgba(const Vec<u8> &buf, i32 w, i32 h) -> GdkTexture *
    {
      const gsize n = static_cast<gsize>(w) * static_cast<gsize>(h) * 4;
      if (buf.size() < n)
      {
        return nullptr;
      }
      gpointer const copy = g_malloc(n);
      memcpy(copy, buf.data(), n);
      GBytes *const bytes = g_bytes_new_take(copy, n);
      GdkTexture *const texture = gdk_memory_texture_new(static_cast<int>(w), static_cast<int>(h), GDK_MEMORY_R8G8B8A8,
                                                         bytes, static_cast<gsize>(w) * 4);
      g_bytes_unref(bytes);
      return texture;
    }

    static auto linux_apply_window_icon(GtkWindow *gtk_win, const String &icon_path) -> Result<void>
    {
      const RgbaImage icon = AU_TRY(load_image_rgba_from_file(icon_path));
      GdkTexture *const t32 = linux_memory_texture_from_rgba(resize_nearest(icon, 32, 32).pixels, 32, 32);
      GdkTexture *const t16 = linux_memory_texture_from_rgba(resize_nearest(icon, 16, 16).pixels, 16, 16);
      if (t32 == nullptr || t16 == nullptr)
      {
        if (t32 != nullptr)
        {
          g_object_unref(t32);
        }
        if (t16 != nullptr)
        {
          g_object_unref(t16);
        }
        return fail(Status::Failed, "gdk_memory_texture_new failed for window icon");
      }

      GtkNative *native = GTK_NATIVE(gtk_win);
      GdkSurface *surface = gtk_native_get_surface(native);
      if (surface == nullptr)
      {
        gtk_widget_realize(GTK_WIDGET(gtk_win));
        surface = gtk_native_get_surface(native);
      }
      if (surface == nullptr || !GDK_IS_TOPLEVEL(surface))
      {
        g_object_unref(t32);
        g_object_unref(t16);
        return fail(Status::Failed, "Could not obtain GdkToplevel for window icon");
      }

      GList *list = nullptr;
      list = g_list_append(list, t32);
      list = g_list_append(list, t16);
      gdk_toplevel_set_icon_list(GDK_TOPLEVEL(surface), list);
      g_list_free(list);
      g_object_unref(t32);
      g_object_unref(t16);
      return {};
    }

    /* Sever every native callback that could still reach a webview engine -- or this
     * window -- after the engine has been freed, and run out the callbacks already
     * queued. This is the Linux peer of win64's browser-controller revoke
     * (win64_close_webview_browser_controller), and it exists because the vendored
     * webview.h (0.12.0) leaks its GTK callbacks on teardown:
     *
     *   gtk_webkit_engine's constructor connects `script-message-received::__webview__`
     *   on the WebKitUserContentManager with a heap std::function that captures the
     *   engine (`[this](...){ on_message(r); }`), and ~gtk_webkit_engine() never
     *   disconnects it -- it only calls
     *   g_signal_handlers_disconnect_by_data(GTK_WINDOW(m_window), this), which (a) is
     *   skipped entirely for an embedder-owned window (LaVista's case: m_owns_window is
     *   false) and (b) could not match that closure anyway, since its data is the
     *   std::function, not the engine. WebKit's web-process teardown is asynchronous, so
     *   a script message the renderer already posted is delivered on a LATER
     *   main-context iteration -- ours, in platform_pump_events -- and the trampoline
     *   calls through a freed std::function: SIGSEGV with ip == the fault address
     *   (0x90, 0x50, 0x0 across runs). Close a secondary window while its page is still
     *   talking over the bridge and the whole process dies, every window.
     *
     * Called for BOTH engines a LaVista window owns -- content and titlebar -- each
     * immediately before its own webview_destroy. */
    static auto linux_sever_webview_native_callbacks(webview_t view, Window window) -> void
    {
      if (view == nullptr)
      {
        return;
      }
      auto *const widget =
          static_cast<GtkWidget *>(webview_get_native_handle(view, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
      if (widget == nullptr || !WEBKIT_IS_WEB_VIEW(widget))
      {
        return;
      }
      WebKitWebView *const web_view = WEBKIT_WEB_VIEW(widget);

      /* 1. The crash site. Unregistering the handler name stops WebKit emitting the
       *    signal at all (documented behaviour: it explicitly does NOT disconnect
       *    handlers), and disconnecting the closure runs its own deleter, so the
       *    engine-capturing std::function is freed rather than left armed. Both, in that
       *    order: no emission can find it, and there is nothing left to find. */
      if (WebKitUserContentManager *const manager = webkit_web_view_get_user_content_manager(web_view);
          manager != nullptr)
      {
#if GTK_MAJOR_VERSION >= 4
        webkit_user_content_manager_unregister_script_message_handler(manager, "__webview__", nullptr);
#else
        webkit_user_content_manager_unregister_script_message_handler(manager, "__webview__");
#endif
        const guint signal_id = g_signal_lookup("script-message-received", WEBKIT_TYPE_USER_CONTENT_MANAGER);
        if (signal_id != 0)
        {
          (void) g_signal_handlers_disconnect_matched(
              manager, static_cast<GSignalMatchType>(G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DETAIL), signal_id,
              g_quark_from_static_string("__webview__"), nullptr, nullptr, nullptr);
        }
      }

      /* 2. LaVista's own handlers on this WebKitWebView that carry the Window as their
       *    user data -- `create`, installed by platform_install_new_window_handler. The
       *    widget can outlive Window_T (webview.h only g_object_unref()s it; GTK or
       *    WebKit may hold the last reference), so a `create` emitted by an in-flight
       *    window.open() would dereference freed state. The other handlers this file
       *    installs on the web view -- notify::zoom-level, context-menu, script-dialog --
       *    capture nothing (user data is nullptr) and are widget-lifetime by
       *    construction. */
      if (is_open(window))
      {
        (void) g_signal_handlers_disconnect_matched(web_view, G_SIGNAL_MATCH_DATA, 0, 0, nullptr, nullptr,
                                                    window_to_argument(window));
      }

      /* 3. The back-reference the URI-scheme handlers follow
       *    (linux_window_for_uri_request). Those handlers are registered once on the
       *    shared, process-lifetime WebKitWebContext and therefore outlive every window;
       *    clearing the key makes a late request resolve to nullptr, which both handlers
       *    already answer with a clean 404 instead of touching freed state. */
      g_object_set_data(G_OBJECT(web_view), LAVISTA_WINDOW_STATE_KEY, nullptr);

      /* 4. Callbacks already queued. webview.h's dispatch_impl posts a heap
       *    std::function through g_idle_add_full, and its own terminate_impl posts one
       *    that captures the engine by reference (`[&]{ m_stop_run_loop = true; }`) --
       *    LaVista calls webview_terminate from the GtkWindow "destroy" handler. Run the
       *    queue out while the engine is still alive; non-blocking, and it stops as soon
       *    as the main context has nothing pending. Bounded so a busy context cannot
       *    turn teardown into a spin. */
      constexpr int MAX_TEARDOWN_DRAIN_ITERATIONS = 256;
      for (int i = 0; i < MAX_TEARDOWN_DRAIN_ITERATIONS && g_main_context_iteration(nullptr, FALSE) != FALSE; ++i)
      {
      }
    }

    /* ---- External OS file drop (S4 3B, Linux arm) --------------------------------
     *
     * The win64 arm cannot own the OS drop target (windowed WebView2 hosting puts the
     * Chromium input HWNDs out of reach), so it lets the DOM drop land and recovers the
     * real paths through a WebMessage round-trip. WebKitGTK is the opposite case: the
     * WebKitWebView is a plain GtkWidget in OUR process, so the host CAN own the drop --
     * and must, because WebKit's own default for an uncancelled external file drop is a
     * top-level NAVIGATION to the dropped file:// URI, which replaces the page with
     * a raw file rendering (the reason linux_apply_native_app_webview_settings carries
     * the decide-policy allow-list).
     *
     * So the Linux capture is a GtkDropTarget installed on the content WebKitWebView in
     * the CAPTURE propagation phase. WebKitGTK adds its own GtkDropTargetAsync to the
     * same widget in the default (bubble) phase; GTK4 runs every capture-phase controller
     * from the toplevel down to and including the target widget BEFORE any bubble-phase
     * controller on it (gtk_propagate_event_internal), and a controller that handles an
     * event stops its propagation. Ours is therefore the target that claims GDK_DROP_START:
     * WebKit's own drop target never receives the drop, so it never delivers a DOM `drop`
     * to the page and never runs its file:// navigation default.
     *
     * GDK_DRAG_ENTER/LEAVE are crossing events, which GTK4 hands to every controller
     * regardless of phase, so the page does still observe the drag hovering -- harmless,
     * and it keeps the page's own drag feedback alive. Measured with a genuine
     * cross-process XDND drag: the page records dragenter/dragover but ZERO trusted `drop`,
     * while the same external process dragging plain TEXT to the same point records a
     * trusted `drop` exactly as before. That A/B is the proof the interception is real and
     * confined to file drags.
     *
     * It is deliberately narrow, so nothing else regresses:
     *   - gdk_drop_get_drag() is non-NULL only when the drag SOURCE is this process, i.e.
     *     a WebKit-initiated in-app HTML5 drag. Those are declined here and fall straight through
     *     to WebKit's drop target exactly as before.
     *   - the target's GType is GDK_TYPE_FILE_LIST, so a plain-text drag from another
     *     application does not match its formats and is likewise declined (GTK4
     *     deserializes both text/uri-list and the portal's file-transfer type into a
     *     GdkFileList, so X11 and portal drags are both covered).
     *   - the advertised action set is GDK_ACTION_COPY ONLY. GTK can then never negotiate
     *     MOVE, so dropping a file in can never make the source file manager delete it.
     *
     * From there the flow is byte-identical to win64: raw OS paths ->
     * resolve_and_dispatch_external_drop -> the app's resolver (its own checks and payload)
     * -> one lavista-external-drop CustomEvent to the page. */

    // The app's drop resolver. Registered once at
    // startup through lavista::set_file_drop_resolver; the win64 global of the same
    // name in webview_management_win64.cpp is the reference.
    Option<ExternalFileDropResolver> g_external_file_drop_resolver;

    // Shared tail: run the embedder's resolver over the raw paths and dispatch the resulting
    // payload into `view`'s renderer as one lavista-external-drop CustomEvent. Keyed on the
    // WebKitWebView rather than a Window_T so a popup (which is not a Window_T) routes into ITS
    // OWN document; a page can listen in the main window and in every popup alike.
    static auto linux_dispatch_external_drop(WebKitWebView *view, u32 x, u32 y, Span<const String> paths) -> String
    {
      if (view == nullptr || paths.empty())
      {
        return {};
      }
      if (!g_external_file_drop_resolver)
      {
        au::auxid::get_thread_logger().warn("[external-drop] no resolver registered; dropped {} path(s)",
                                            paths.size());
        return {};
      }
      char win_id[40];
      std::snprintf(win_id, sizeof(win_id), "win-%llx",
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(view)));
      const String payload = (*g_external_file_drop_resolver)(win_id, x, y, paths);
      if (payload.empty())
      {
        return {}; // resolver rejected / host-bug guard (already logged there)
      }

      // Percent-encode + decodeURIComponent, exactly as the win64 arm does, so no path byte
      // can terminate the JS string literal or upset the script's own encoding.
      gchar *const escaped = g_uri_escape_string(payload.c_str(), nullptr, FALSE);
      if (escaped == nullptr)
      {
        return {};
      }
      std::string js("try{window.dispatchEvent(new CustomEvent('lavista-external-drop',{detail:decodeURIComponent('");
      js += escaped;
      js += "')}));}catch(e){}";
      g_free(escaped);
      webkit_web_view_evaluate_javascript(view, js.c_str(), static_cast<gssize>(js.size()), nullptr, nullptr, nullptr,
                                          nullptr, nullptr);

      au::auxid::get_thread_logger().info("[external-drop] dispatched {} path(s) at ({}, {})", paths.size(), x, y);
      return payload;
    }

    /* ---- Drag ended outside: the drag-end the page never receives ----------------
     *
     * Measured with a person dragging an element out to the desktop: the page gets 3
     * dragstart and ZERO dragend. WebKitGTK simply does not deliver dragend when an HTML5
     * drag ends outside the window, so a page that reacts to a drag leaving the window
     * never runs its handler and no coordinate fix can matter.
     *
     * The host can see what the page cannot. An in-app drag is a GdkDrag owned by this
     * process, and GDK reports its outcome directly:
     *   * released over something that took it   -> drop-performed, then dnd-finished
     *   * released over nothing at all           -> cancel(GDK_DRAG_CANCEL_NO_TARGET)
     *   * abandoned with Escape                  -> cancel(GDK_DRAG_CANCEL_USER_CANCELLED)
     * NO_TARGET is precisely a release outside every window, and it is public GDK API rather than
     * anything about WebKit's internals.
     *
     * This pass only LOGS. The premise -- that our capture-phase drop target sees the
     * in-app drag at all, and that NO_TARGET arrives for a desktop release -- is a claim
     * about two libraries' behaviour, and building the renderer half on an unverified
     * claim is how the last fix ended up correct-looking and useless.
     */
    /* Whether the pointer is currently over a given webview, stored ON that webview:
     * a single global would be wrong the moment a second window exists, and the whole
     * point of this signal is to decide which window a drag ended over. */
    static constexpr const char *LAVISTA_POINTER_OVER_KEY = "lavista-drag-pointer-over";
    static constexpr const char *LAVISTA_DRAG_SOURCE_KEY = "lavista-drag-source-webview";

    static auto linux_pointer_is_over(GtkWidget *webview_widget) -> bool
    {
      return webview_widget != nullptr &&
             g_object_get_data(G_OBJECT(webview_widget), LAVISTA_POINTER_OVER_KEY) != nullptr;
    }

    /* Tell the page the thing WebKitGTK never tells it: the drag is over, and it ended
     * somewhere other than this window.
     *
     * The page cannot work this out for itself -- it receives no dragend at all when a
     * drag ends outside the window (measured: 3 dragstart, 0 dragend), so a page that relies
     * on it never sees the drag end on this platform. The renderer half decides what to
     * do with it; the host's only claim is "ended, and not over you".
     */
    static auto linux_notify_drag_ended_outside(GtkWidget *webview_widget) -> void
    {
      if (webview_widget == nullptr || !WEBKIT_IS_WEB_VIEW(webview_widget))
      {
        return;
      }
      static constexpr const char *NOTIFY_JS =
          "(function(){try{if(typeof window.__lavistaHostDragEndedOutside==='function')"
          "{window.__lavistaHostDragEndedOutside();}}catch(e){}})();";
      webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(webview_widget), NOTIFY_JS,
                                          static_cast<gssize>(std::strlen(NOTIFY_JS)), nullptr, nullptr, nullptr,
                                          nullptr, nullptr);
      au::auxid::get_thread_logger().info("[drag-out] drag ended outside this window; notified the page");
    }

    static constexpr const char *LAVISTA_WATCHED_DRAG_KEY = "lavista-watched-drag";

    static auto linux_watch_inapp_drag(GdkDrag *drag, GtkWidget *source_widget) -> void
    {
      if (drag == nullptr)
      {
        return;
      }
      // The window the drag came from is the one that has to handle the drag ending outside,
      // and it is the one whose pointer state decides whether the drag ended elsewhere.
      g_object_set_data(G_OBJECT(drag), LAVISTA_DRAG_SOURCE_KEY, source_widget);
      // One connection per GdkDrag: `accept` is emitted repeatedly while the pointer
      // moves over the widget, so without this the notification would fire once per motion
      // event instead of once per drag.
      if (g_object_get_data(G_OBJECT(drag), LAVISTA_WATCHED_DRAG_KEY) != nullptr)
      {
        return;
      }
      g_object_set_data(G_OBJECT(drag), LAVISTA_WATCHED_DRAG_KEY, GINT_TO_POINTER(1));

      g_signal_connect(drag, "cancel",
                       G_CALLBACK(+[](GdkDrag *cancelled, GdkDragCancelReason reason, gpointer) {
                         auto *const source = static_cast<GtkWidget *>(
                             g_object_get_data(G_OBJECT(cancelled), LAVISTA_DRAG_SOURCE_KEY));
                         const bool over = linux_pointer_is_over(source);
                         // Released over our own window: whatever happened there is the
                         // page's business, and an abandoned drag must not spawn a window.
                         if (over)
                         {
                           return;
                         }
                         // Escape, where the seat bothers to say so. This one is belt and
                         // braces: the RDP/Wayland seat this was measured on reports ERROR
                         // for every cancel, so the reason is often uninformative -- but
                         // where it IS informative, honour it.
                         if (reason == GDK_DRAG_CANCEL_USER_CANCELLED)
                         {
                           return;
                         }
                         linux_notify_drag_ended_outside(source);
                       }),
                       nullptr);
    }

    static auto linux_external_drop_accept(GtkDropTarget *target, GdkDrop *drop, gpointer) -> gboolean
    {
      if (drop == nullptr)
      {
        return FALSE;
      }
      if (GdkDrag *const inapp = gdk_drop_get_drag(drop); inapp != nullptr)
      {
        // Still declined -- WebKit owns this drag's data and its drop entirely. We only
        // note the drag object on the way past, because its completion signal is the one
        // thing the page never learns about.
        linux_watch_inapp_drag(inapp, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target)));
        return FALSE; // in-app WebKit drag: leave every bit of it to WebKit's own drop target
      }
      GdkContentFormats *const offered = gdk_drop_get_formats(drop);
      GdkContentFormats *const wanted = gtk_drop_target_get_formats(target);
      if (offered == nullptr || wanted == nullptr)
      {
        return FALSE;
      }
      // A browser LINK drag also carries text/uri-list -- of an http(s) URI, not a file --
      // and the accept decision has to be made before the data can be read, so claiming it
      // would silently make "drag a link into the page" inert. Both engines tag such a
      // drag with a URL-specific type that no file manager offers; decline on that and the
      // link drag keeps WebKit's native DOM handling, as it does on Windows (where a link
      // arrives as CFSTR_INETURL, never CF_HDROP).
      for (const char *const link_marker : {"_NETSCAPE_URL", "text/x-moz-url"})
      {
        if (gdk_content_formats_contain_mime_type(offered, link_marker) != FALSE)
        {
          return FALSE;
        }
      }
      // Non-file external drags (plain text and friends) offer nothing that deserializes
      // to a GdkFileList; declining lets them keep WebKit's native DOM handling.
      return gdk_content_formats_match(wanted, offered) != FALSE ? TRUE : FALSE;
    }

    static auto linux_external_drop_perform(GtkDropTarget *target, const GValue *value, double x, double y, gpointer)
        -> gboolean
    {
      GtkWidget *const widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target));
      if (widget == nullptr || !WEBKIT_IS_WEB_VIEW(widget) || value == nullptr ||
          !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
      {
        return FALSE;
      }
      auto *const file_list = static_cast<GdkFileList *>(g_value_get_boxed(value));
      if (file_list == nullptr)
      {
        return FALSE;
      }

      Vec<String> paths;
      std::size_t unconvertible = 0;
      GSList *const files = gdk_file_list_get_files(file_list); // list is ours, the GFiles are not
      for (GSList *node = files; node != nullptr; node = node->next)
      {
        auto *const file = static_cast<GFile *>(node->data);
        gchar *const path = file != nullptr ? g_file_get_path(file) : nullptr;
        if (path != nullptr && path[0] != '\0' && g_utf8_validate(path, -1, nullptr) != FALSE)
        {
          paths.push_back(String(path));
        }
        else
        {
          ++unconvertible; // remote (non-local) GFile, or a name that is not valid UTF-8
        }
        if (path != nullptr)
        {
          g_free(path);
        }
      }
      g_slist_free(files);

      if (unconvertible > 0)
      {
        au::auxid::get_thread_logger().warn("[external-drop] {} dropped item(s) had no local UTF-8 path; omitted",
                                            unconvertible);
      }
      if (paths.empty())
      {
        return FALSE;
      }

      // GTK4 widget coordinates are logical (already divided by the surface scale), and the
      // web view fills its own allocation with zoom pinned at 1.0, so widget-relative x/y
      // ARE the page's CSS px -- the same units win64 reads off the DOM drop event.
      const String payload =
          linux_dispatch_external_drop(WEBKIT_WEB_VIEW(widget), static_cast<unsigned>(x < 0.0 ? 0.0 : x),
                                       static_cast<unsigned>(y < 0.0 ? 0.0 : y), paths);
      return payload.empty() ? FALSE : TRUE;
    }

    // Pin the negotiated action to COPY for the whole drag: an external file drop must
    // never turn into a MOVE (that would have the source file manager delete the original).
    static auto linux_external_drop_motion(GtkDropTarget *, double, double, gpointer) -> GdkDragAction
    {
      return GDK_ACTION_COPY;
    }

    /* Round 2 of the measurement.
     *
     * Round 1 established that the host learns every in-app drag's outcome, but that the
     * outcome alone does not identify the gesture: on this seat a desktop release, a drop
     * onto non-accepting window chrome, and an Escape ALL arrive as cancel(ERROR). Acting
     * on cancel alone would notify the page every time a drag is abandoned.
     *
     * Two candidate discriminators, both measured before either is trusted:
     *   * whether the pointer was over our webview when the drag ended -- from the drop
     *     target's own ENTER/LEAVE crossings, which need no global pointer position and
     *     are therefore available on Wayland (where there is none to be had);
     *   * whether Escape reached us at all, which is the only thing that separates
     *     "abandoned" from "dropped outside" when the pointer is outside in both cases.
     */
    /* Round 2 measured zero crossings and zero Escapes, which killed both candidates:
     * a GtkDropTarget that DECLINES a drag is never sent its ENTER/LEAVE, and a
     * widget-level key controller cannot see Escape while GTK's drag machinery holds the
     * keyboard grab. The "pointer was OUTSIDE" those runs reported was not a measurement
     * at all -- it was the initial value of a flag nothing ever wrote, which is exactly
     * the kind of reading that looks like evidence and is not.
     *
     * GtkDropControllerMotion is the controller GTK provides for this: it tracks a drag
     * passing over a widget WITHOUT taking part in the drop negotiation, so it observes
     * in-app drags that our drop target declines. It is also surface-local, so unlike a
     * global pointer query it exists on Wayland.
     */
    static auto linux_drag_motion_enter(GtkDropControllerMotion *controller, double, double, gpointer) -> void
    {
      if (GtkWidget *const widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
          widget != nullptr)
      {
        g_object_set_data(G_OBJECT(widget), LAVISTA_POINTER_OVER_KEY, GINT_TO_POINTER(1));
      }
    }

    static auto linux_drag_motion_leave(GtkDropControllerMotion *controller, gpointer) -> void
    {
      if (GtkWidget *const widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
          widget != nullptr)
      {
        g_object_set_data(G_OBJECT(widget), LAVISTA_POINTER_OVER_KEY, nullptr);
      }
    }

    static auto linux_install_external_drop_target(GtkWidget *webview_widget) -> void
    {
      if (webview_widget == nullptr)
      {
        return;
      }
      GtkDropTarget *const target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
      if (target == nullptr)
      {
        return;
      }
      // See the block comment above: capture phase is what puts this ahead of WebKitGTK's
      // own (bubble-phase) drop target on the very same widget.
      gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(target), GTK_PHASE_CAPTURE);
      g_signal_connect(target, "accept", G_CALLBACK(linux_external_drop_accept), nullptr);
      g_signal_connect(target, "enter", G_CALLBACK(linux_external_drop_motion), nullptr);
      g_signal_connect(target, "motion", G_CALLBACK(linux_external_drop_motion), nullptr);
      g_signal_connect(target, "drop", G_CALLBACK(linux_external_drop_perform), nullptr);
      gtk_widget_add_controller(webview_widget, GTK_EVENT_CONTROLLER(target));

      // Pointer tracking that does not participate in the drop, and therefore still sees
      // the in-app drags the drop target above declines.
      GtkEventController *const drag_motion = gtk_drop_controller_motion_new();
      if (drag_motion != nullptr)
      {
        g_signal_connect(drag_motion, "enter", G_CALLBACK(linux_drag_motion_enter), nullptr);
        g_signal_connect(drag_motion, "leave", G_CALLBACK(linux_drag_motion_leave), nullptr);
        gtk_widget_add_controller(webview_widget, drag_motion);
      }
    }
  } // namespace

  namespace
  {
    // GTK gives an undecorated window no edges to resize it by, so the outermost pixels of the page do that.
    constexpr double LINUX_RESIZE_EDGE_PX = 5.0;
    constexpr double LINUX_RESIZE_CORNER_PX = 14.0;

    struct LinuxResizeEdge
    {
      GdkSurfaceEdge edge;
      const char *cursor;
    };

    auto linux_resize_edge_at(GtkWindow *window, double x, double y) -> const LinuxResizeEdge *
    {
      static constexpr LinuxResizeEdge EDGES[] = {
          {GDK_SURFACE_EDGE_NORTH_WEST, "nw-resize"}, {GDK_SURFACE_EDGE_NORTH, "n-resize"},
          {GDK_SURFACE_EDGE_NORTH_EAST, "ne-resize"}, {GDK_SURFACE_EDGE_WEST, "w-resize"},
          {GDK_SURFACE_EDGE_EAST, "e-resize"},        {GDK_SURFACE_EDGE_SOUTH_WEST, "sw-resize"},
          {GDK_SURFACE_EDGE_SOUTH, "s-resize"},       {GDK_SURFACE_EDGE_SOUTH_EAST, "se-resize"},
      };
      if (!gtk_window_get_resizable(window) || gtk_window_is_maximized(window) || gtk_window_is_fullscreen(window))
        return nullptr;
      const double right = gtk_widget_get_width(GTK_WIDGET(window)) - x;
      const double bottom = gtk_widget_get_height(GTK_WIDGET(window)) - y;
      if (std::min({x, y, right, bottom}) >= LINUX_RESIZE_EDGE_PX)
        return nullptr;
      const bool north = y < LINUX_RESIZE_CORNER_PX;
      const bool south = bottom < LINUX_RESIZE_CORNER_PX;
      const bool west = x < LINUX_RESIZE_CORNER_PX;
      const bool east = right < LINUX_RESIZE_CORNER_PX;
      if (north)
        return &EDGES[west ? 0 : east ? 2 : 1];
      if (south)
        return &EDGES[west ? 5 : east ? 7 : 6];
      return &EDGES[west ? 3 : 4];
    }

    // The desktop finds the name and the icon of a window by its application id: the name of the program, or the id of
    // the Flatpak, as the .desktop file has it. GTK would take it from g_set_prgname, but WebKitGTK names its storage
    // folder after that too, so existing apps would lose what their pages have stored.
    auto linux_set_application_id(GtkWidget *window_widget, gpointer) -> void
    {
      std::string id;
      if (const char *const flatpak_id = g_getenv("FLATPAK_ID"); flatpak_id != nullptr && *flatpak_id != '\0')
      {
        id = flatpak_id;
      }
      else
      {
        std::error_code error;
        id = std::filesystem::read_symlink("/proc/self/exe", error).filename().string();
      }
      GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window_widget));
      if (id.empty() || surface == nullptr)
      {
        return;
      }
#if defined(GDK_WINDOWING_WAYLAND)
      if (GDK_IS_WAYLAND_TOPLEVEL(surface))
      {
        gdk_wayland_toplevel_set_application_id(GDK_TOPLEVEL(surface), id.c_str());
      }
#endif
#if defined(GDK_WINDOWING_X11)
      if (GDK_IS_X11_SURFACE(surface))
      {
        XClassHint hint{id.data(), id.data()};
        XSetClassHint(gdk_x11_display_get_xdisplay(gdk_surface_get_display(surface)), gdk_x11_surface_get_xid(surface),
                      &hint);
      }
#endif
    }

    auto linux_install_resize_edges(GtkWidget *window_widget) -> void
    {
      GtkEventController *const motion = gtk_event_controller_motion_new();
      gtk_event_controller_set_propagation_phase(motion, GTK_PHASE_CAPTURE);
      g_signal_connect(motion, "motion",
                       G_CALLBACK(+[](GtkEventControllerMotion *controller, double x, double y, gpointer) {
                         // The page sets the cursor of its own widget, so this one has to go there too.
                         static constexpr const char *PAGE_CURSOR = "lavista-page-cursor";
                         GtkWidget *const root = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
                         GtkWidget *const under = gtk_widget_pick(root, x, y, GTK_PICK_DEFAULT);
                         if (under == nullptr)
                           return;
                         const LinuxResizeEdge *const edge = linux_resize_edge_at(GTK_WINDOW(root), x, y);
                         const bool changed = g_object_get_data(G_OBJECT(under), PAGE_CURSOR) != nullptr;
                         if (edge != nullptr)
                         {
                           g_object_set_data(G_OBJECT(under), PAGE_CURSOR, GINT_TO_POINTER(1));
                           gtk_widget_set_cursor_from_name(under, edge->cursor);
                         }
                         else if (changed)
                         {
                           g_object_set_data(G_OBJECT(under), PAGE_CURSOR, nullptr);
                           gtk_widget_set_cursor(under, nullptr);
                         }
                       }),
                       nullptr);
      gtk_widget_add_controller(window_widget, motion);

      GtkGesture *const press = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(press), GDK_BUTTON_PRIMARY);
      gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(press), GTK_PHASE_CAPTURE);
      g_signal_connect(press, "pressed", G_CALLBACK(+[](GtkGestureClick *gesture, int, double x, double y, gpointer) {
                         GtkEventController *const controller = GTK_EVENT_CONTROLLER(gesture);
                         GtkWidget *const root = gtk_event_controller_get_widget(controller);
                         const LinuxResizeEdge *const edge = linux_resize_edge_at(GTK_WINDOW(root), x, y);
                         GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(root));
                         if (edge == nullptr || surface == nullptr || !GDK_IS_TOPLEVEL(surface))
                           return;
                         gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
                         double offset_x = 0.0;
                         double offset_y = 0.0;
                         gtk_native_get_surface_transform(GTK_NATIVE(root), &offset_x, &offset_y);
                         gdk_toplevel_begin_resize(GDK_TOPLEVEL(surface), edge->edge,
                                                   gtk_event_controller_get_current_event_device(controller),
                                                   GDK_BUTTON_PRIMARY, x + offset_x, y + offset_y,
                                                   gtk_event_controller_get_current_event_time(controller));
                         gtk_event_controller_reset(controller); // the window manager takes the release
                       }),
                       nullptr);
      gtk_widget_add_controller(window_widget, GTK_EVENT_CONTROLLER(press));
    }
  } // namespace

  auto platform_apply_post_webview_setup(Window_T &state, i32 width, i32 height) -> Result<void>
  {
    /* Upstream webview.h (GTK backend) has a bug where set_size_impl falls through to
     * `return error_info{WEBVIEW_ERROR_INVALID_ARGUMENT, "Invalid hint"};` unconditionally after its if/else chain
     * instead of using an else branch for the unknown-hint case, so every call to webview_set_size() on Linux
     * reports WEBVIEW_ERROR_INVALID_ARGUMENT regardless of hint and prevented the app from starting up. We own
     * the GtkWindow passed into webview_create(), so we size it directly via the GTK API here, which is exactly
     * what webview_set_size() would have done on success. */
    if (state.platform.gtk_window != nullptr)
    {
      linux_install_resize_edges(GTK_WIDGET(state.platform.gtk_window));
      const int w = static_cast<int>(width);
      const int h = static_cast<int>(height);
      // Not gtk_widget_set_size_request: that is a minimum, so the user could never make the window smaller.
      gtk_window_set_default_size(state.platform.gtk_window, w, h);
    }
    platform_layout_webviews(state.handle);
    return {};
  }

  auto platform_get_window_placement(Window window) -> Result<WindowPlacement>
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    platform_sync_window_frame_from_native(window);

    // While maximized, sync deliberately preserves the last restored bounds so
    // these retain the same restore semantics as Win32 WINDOWPLACEMENT.
    WindowPlacement placement;
    placement.x = window_ptr(window)->x;
    placement.y = window_ptr(window)->y;
    placement.width = window_ptr(window)->width;
    placement.height = window_ptr(window)->height;
    placement.maximized = gtk_window_is_maximized(window_ptr(window)->platform.gtk_window) != FALSE;
    return placement;
  }

  // D2 forward declarations: the renderer-death plumbing (and its signal
  // handler) is defined further down with the other event plumbing, but
  // platform_create_window connects `web-process-terminated` right here --
  // above the block that used to hold the only (too-late) declarations.
  auto notify_renderer_death(Window window, u8 reason) -> void;
  static void linux_on_web_process_terminated(WebKitWebView *, WebKitWebProcessTerminationReason reason,
                                              gpointer user_data);

  auto platform_create_window(Window_T &state, i32 width, i32 height, i32 window_x, i32 window_y, bool start_maximized,
                              bool start_hidden, const String &title, const String &icon_path) -> Result<void>
  {
    // The shared Window::create path applies this after both webviews are set up,
    // and Window::show applies it on first presentation for hidden windows.
    (void) start_maximized;
    auto gtk_init_result = ensure_gtk_initialized();
    if (gtk_init_result.is_err())
    {
      return fail(std::move(gtk_init_result.unwrap_err()));
    }

    GtkWidget *window_widget = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(window_widget), width, height);
    gtk_window_set_title(GTK_WINDOW(window_widget), title.c_str());
    gtk_window_set_decorated(GTK_WINDOW(window_widget), FALSE);
    // X11 wants it before the window is on the screen, and GDK takes it for Wayland only afterwards.
    g_signal_connect_after(window_widget, "realize", G_CALLBACK(linux_set_application_id), nullptr);
    g_signal_connect_after(window_widget, "map", G_CALLBACK(linux_set_application_id), nullptr);

    state.platform.gtk_window = GTK_WINDOW(window_widget);

    /* webview_create() on GTK does `gtk_window_set_child(parent, webkit_widget)`, i.e. it overwrites the
     * window's single child slot with its widget. Pass the real window so the widget materialises, then
     * re-parent that widget into a vertical GtkBox so a future title-bar webview can share the window. Using
     * one top-level GtkWindow (rather than a second transient window positioned via X11) is the only approach
     * that works on Wayland, where absolute cross-window positioning is deliberately forbidden. */
    state.webview = webview_create(0, window_widget);
    if (state.webview == nullptr)
    {
      gtk_window_destroy(GTK_WINDOW(window_widget));
      state.platform.gtk_window = nullptr;
      return fail(Status::Failed, "webview_create() failed");
    }

    GtkWidget *const content_widget =
        static_cast<GtkWidget *>(webview_get_native_handle(state.webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (content_widget == nullptr)
    {
      (void) webview_destroy(state.webview);
      state.webview = nullptr;
      gtk_window_destroy(GTK_WINDOW(window_widget));
      state.platform.gtk_window = nullptr;
      return fail(Status::InvalidState, "webview UI widget is null");
    }

    WebKitWebContext *context = webkit_web_view_get_context(WEBKIT_WEB_VIEW(content_widget));
    linux_bind_webview_to_window(content_widget, state);
    linux_apply_native_app_webview_settings(content_widget);
    // S4 3B: the host owns the external OS file drop on this webview (capture phase, ahead of
    // WebKitGTK's own drop target) -- see linux_install_external_drop_target.
    linux_install_external_drop_target(content_widget);

    if (g_object_get_data(G_OBJECT(context), LAVISTA_URI_SCHEMES_REGISTERED_KEY) == nullptr)
    {
      webkit_web_context_register_uri_scheme(
          context, "lavista-bin",
          [](WebKitURISchemeRequest *request, gpointer) {
            Window_T *const window_state = linux_window_for_uri_request(request);
            const char *const uri = webkit_uri_scheme_request_get_uri(request);
            if (window_state == nullptr || uri == nullptr)
            {
              GError *error = g_error_new(G_FILE_ERROR, G_FILE_ERROR_NOENT, "Window or buffer not found");
              webkit_uri_scheme_request_finish_error(request, error);
              g_error_free(error);
              return;
            }
            // The page fetches `lavista-bin://<id>` (liblavista), which puts the id where the host
            // goes and leaves the path empty, so read it from the whole URI: everything after the
            // scheme, without slashes. `lavista-bin:///<id>` works the same way.
            std::string_view rest(uri);
            if (const auto colon = rest.find(':'); colon != std::string_view::npos)
            {
              rest.remove_prefix(colon + 1);
            }
            while (!rest.empty() && rest.front() == '/')
            {
              rest.remove_prefix(1);
            }
            while (!rest.empty() && rest.back() == '/')
            {
              rest.remove_suffix(1);
            }
            const String id(std::string(rest).c_str());
            Vec<u8> *const buf = window_state->pending_binary_buffers.find(id);
            if (buf != nullptr)
            {
              // WebKit may read the stream after this callback returns, so the stream owns a copy
              // of the bytes; the pending buffer can then be dropped straight away.
              GBytes *const bytes = g_bytes_new(buf->data(), buf->size());
              GInputStream *const stream = g_memory_input_stream_new_from_bytes(bytes);
              WebKitURISchemeResponse *const response =
                  webkit_uri_scheme_response_new(stream, static_cast<gint64>(g_bytes_get_size(bytes)));
              webkit_uri_scheme_response_set_content_type(response, "application/octet-stream");
              // The page's origin is lavista-app://, so this fetch is cross-origin.
              SoupMessageHeaders *const headers = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
              soup_message_headers_append(headers, "Access-Control-Allow-Origin", "*");
              webkit_uri_scheme_response_set_http_headers(response, headers); // takes ownership
              webkit_uri_scheme_request_finish_with_response(request, response);
              g_object_unref(response);
              g_object_unref(stream);
              g_bytes_unref(bytes);
              (void) window_state->pending_binary_buffers.erase(id);
            }
            else
            {
              GError *error = g_error_new(G_FILE_ERROR, G_FILE_ERROR_NOENT, "Buffer not found");
              webkit_uri_scheme_request_finish_error(request, error);
              g_error_free(error);
            }
          },
          nullptr, nullptr);

      /* SPA bundle scheme: serve the embedded BundlePack in packaged builds or
       * the window's spa_bundle_dir during development. This keeps one stable
       * secure origin while allowing ?query startup navigation. */
      webkit_web_context_register_uri_scheme(
          context, SPA_APP_SCHEME,
          [](WebKitURISchemeRequest *request, gpointer) {
            Window_T *const window_state = linux_window_for_uri_request(request);
            const char *const raw = webkit_uri_scheme_request_get_path(request);
            std::string rel = (raw != nullptr) ? std::string(raw) : std::string();
            while (!rel.empty() && rel.front() == '/')
            {
              rel.erase(rel.begin());
            }
            if (rel.empty())
            {
              rel = "index.html";
            }
            const auto fail_not_found = [&]() {
              GError *error = g_error_new(G_FILE_ERROR, G_FILE_ERROR_NOENT, "SPA resource not found");
              webkit_uri_scheme_request_finish_error(request, error);
              g_error_free(error);
            };
            // Reject parent-directory traversal and malformed requests before
            // consulting either the embedded or development source.
            if (window_state == nullptr || rel.find("..") != std::string::npos)
            {
              fail_not_found();
              return;
            }

            if (BundlePack *const pack = active_bundle_pack(); pack != nullptr)
            {
              const BundlePackEntry *const entry = pack->lookup(StringView(rel.c_str(), rel.size()));
              if (entry == nullptr)
              {
                fail_not_found();
                return;
              }
              GInputStream *const stream =
                  g_memory_input_stream_new_from_data(entry->data.data(), static_cast<gssize>(entry->data.size()), nullptr);
              const std::string mime(entry->mime.data(), entry->mime.size());
              webkit_uri_scheme_request_finish(request, stream, static_cast<gint64>(entry->data.size()), mime.c_str());
              g_object_unref(stream);
              return;
            }

            if (window_state->spa_bundle_dir.empty())
            {
              fail_not_found();
              return;
            }
            filesystem::Path file_path = window_state->spa_bundle_dir;
            file_path /= rel;
            std::ifstream in(file_path, std::ios::binary);
            if (!in)
            {
              fail_not_found();
              return;
            }
            std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const char *const mime = spa_app_mime(rel);
            // The memory input stream owns the copy and g_free's it once drained.
            gpointer owned = g_memdup2(body.data(), body.size());
            GInputStream *stream =
                g_memory_input_stream_new_from_data(owned, static_cast<gssize>(body.size()), g_free);
            webkit_uri_scheme_request_finish(request, stream, static_cast<gint64>(body.size()), mime);
            g_object_unref(stream);
          },
          nullptr, nullptr);

      g_object_set_data(G_OBJECT(context), LAVISTA_URI_SCHEMES_REGISTERED_KEY, GINT_TO_POINTER(1));
    }

    /* Promote the SPA scheme to a first-class web origin: a secure context (crypto.subtle,
     * service workers) that is CORS-enabled (so the page can fetch/WebSocket local
     * services), matching the WebView2 https virtual host on Windows. */
    if (WebKitSecurityManager *const security_manager = webkit_web_context_get_security_manager(context);
        security_manager != nullptr)
    {
      webkit_security_manager_register_uri_scheme_as_secure(security_manager, SPA_APP_SCHEME);
      webkit_security_manager_register_uri_scheme_as_cors_enabled(security_manager, SPA_APP_SCHEME);
      // post_binary_data's scheme: the secure lavista-app page fetches from it, which WebKit only
      // allows if it is secure (no mixed content) and CORS-enabled too.
      webkit_security_manager_register_uri_scheme_as_secure(security_manager, "lavista-bin");
      webkit_security_manager_register_uri_scheme_as_cors_enabled(security_manager, "lavista-bin");
    }

    /* Native-app feel, mirroring the WebView2 settings on Windows (AreDefaultContextMenusEnabled
     * / beforeunload). WebKitGTK has no settings toggles for these, so we handle the signals:
     *  - context-menu: return TRUE to suppress WebKit's default (browser) menu so only the SPA's
     *    own HTML context menu shows -- otherwise both stack (print/reload/... under the page's).
     *  - script-dialog: auto-confirm the beforeunload prompt so re-navigating the
     *    lavista-app:// SPA (e.g. with a new ?query) doesn't pop a
     *    "Leave this page?" dialog. Other dialog types fall through to the default handler. */
    g_signal_connect(WEBKIT_WEB_VIEW(content_widget), "context-menu",
                     G_CALLBACK(+[](WebKitWebView *, WebKitContextMenu *, WebKitHitTestResult *, gpointer) -> gboolean {
                       return TRUE; // handled -> default context menu suppressed
                     }),
                     nullptr);
    g_signal_connect(WEBKIT_WEB_VIEW(content_widget), "script-dialog",
                     G_CALLBACK(+[](WebKitWebView *, WebKitScriptDialog *dialog, gpointer) -> gboolean {
                       if (webkit_script_dialog_get_dialog_type(dialog) ==
                           WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM)
                       {
                         webkit_script_dialog_confirm_set_confirmed(dialog, TRUE);
                         return TRUE; // leave without prompting (folder-open re-navigation)
                       }
                       return FALSE; // alert/confirm/prompt use the default handler
                     }),
                     nullptr);

    // D2: observe a renderer/webview content-process death (crash / OOM). The host survives it, so
    // this signal is the only notice of one; it is routed to the embedder's renderer-death listener.
    g_signal_connect(WEBKIT_WEB_VIEW(content_widget), "web-process-terminated",
                     G_CALLBACK(linux_on_web_process_terminated), window_to_argument(state.handle));

    /* Lift the widget out of window_widget's child slot before installing our box, otherwise
     * gtk_window_set_child(window_widget, box) would unparent (and potentially destroy) it. */
    g_object_ref(content_widget);
    gtk_window_set_child(GTK_WINDOW(window_widget), nullptr);

    GtkWidget *const box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_vexpand(box, TRUE);
    gtk_window_set_child(GTK_WINDOW(window_widget), box);
    state.platform.content_box = box;

    gtk_widget_set_hexpand(content_widget, TRUE);
    gtk_widget_set_vexpand(content_widget, TRUE);
    gtk_box_append(GTK_BOX(box), content_widget);
    g_object_unref(content_widget);

    gtk_widget_set_visible(window_widget, start_hidden ? FALSE : TRUE);

    {
      auto icon_result = linux_apply_window_icon(GTK_WINDOW(window_widget), icon_path);
      if (icon_result.is_err())
      {
        (void) webview_destroy(state.webview);
        state.webview = nullptr;
        state.platform.content_box = nullptr;
        gtk_window_destroy(GTK_WINDOW(window_widget));
        state.platform.gtk_window = nullptr;
        return fail(std::move(icon_result.unwrap_err()));
      }
    }

    // Keep native destruction in LaVista's explicit Window::destroy path. GTK's
    // default close handler would destroy the GtkWindow before webview_destroy()
    // runs, leaving webview.h's non-owning m_window pointer dangling. Deferring
    // also gives Linux the same vetoable before-close handshake as Win32/macOS.
    g_signal_connect(G_OBJECT(window_widget), "close-request",
                     G_CALLBACK(+[](GtkWindow *, gpointer user_data) -> gboolean {
                       Window_T *const window_state = window_ptr(window_from_argument(user_data));
                       if (window_state == nullptr)
                       {
                         return FALSE;
                       }
                       if (window_state->before_close_callback_bound && !window_state->close_confirmed)
                       {
                         if (!window_state->close_requested)
                         {
                           window_state->close_requested = true;
                           window_state->close_requested_at = std::chrono::steady_clock::now();
                           invoke_before_close_callback(*window_state);
                         }
                         return TRUE;
                       }
                       window_state->close_confirmed = true;
                       window_state->close_teardown_requested = true;
                       return TRUE;
                     }),
                     window_to_argument(state.handle));

    g_signal_connect(G_OBJECT(window_widget), "destroy", G_CALLBACK(+[](GtkWidget *, gpointer user_data) {
                       Window_T *const window_state = window_ptr(window_from_argument(user_data));
                       if (window_state != nullptr)
                       {
                         window_state->running = false;
                         window_state->platform.gtk_window = nullptr;
                         /* GTK destroys the window's child box along with the window here, so our
                          * content_box pointer is now dangling. Null it before any later teardown
                          * (platform_destroy_titlebar_webview) does gtk_box_remove() on it -- that
                          * removal on a freed box is what raised `Gtk-CRITICAL: GTK_IS_BOX failed`. */
                         window_state->platform.content_box = nullptr;
                         if (window_state->titlebar_webview != nullptr)
                         {
                           webview_terminate(window_state->titlebar_webview);
                         }
                         if (window_state->webview != nullptr)
                         {
                           webview_terminate(window_state->webview);
                         }
                       }
                     }),
                     window_to_argument(state.handle));

    linux_gtk_window_move(GTK_WINDOW(window_widget), static_cast<int>(window_x), static_cast<int>(window_y));
    return {};
  }

  // Forward declarations: the notify::state handler is defined with the S5 3C
  // event plumbing further down, but platform_show_window connects it here.
  auto notify_window_state_event(Window window, u8 kind) -> void;
  static void linux_on_toplevel_state_notify(GObject *, GParamSpec *, gpointer user_data);
  static void linux_connect_os_event_sources(Window window, GtkWindow *gtk_window, GdkSurface *surface);
  // D2: defined with the renderer-death plumbing further down, but platform_create_window connects
  // the `web-process-terminated` signal on the content WebKitWebView here.
  auto notify_renderer_death(Window window, u8 reason) -> void;
  static void linux_on_web_process_terminated(WebKitWebView *, WebKitWebProcessTerminationReason reason,
                                              gpointer user_data);

  auto platform_show_window(Window window) -> Result<void>
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    if (window_ptr(window)->show_maximized_on_present)
    {
      gtk_window_maximize(window_ptr(window)->platform.gtk_window);
      window_ptr(window)->show_maximized_on_present = false;
    }
    gtk_window_present(window_ptr(window)->platform.gtk_window);
    // The surface exists once presented; connect the state-change notifier once
    // (D-4). Every later maximize/fullscreen/focus transition the WM applies now
    // raises window.stateChanged with the observed state.
    if (!window_ptr(window)->platform.state_handler_connected)
    {
      GdkSurface *const surface =
          gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
      if (surface != nullptr && GDK_IS_TOPLEVEL(surface))
      {
        g_signal_connect(surface, "notify::state", G_CALLBACK(linux_on_toplevel_state_notify),
                         window_to_argument(window));
        linux_connect_os_event_sources(window, window_ptr(window)->platform.gtk_window, surface);
        window_ptr(window)->platform.state_handler_connected = true;
      }
    }
    return {};
  }

  auto platform_hide_window(Window window) -> Result<void>
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    gtk_widget_set_visible(GTK_WIDGET(window_ptr(window)->platform.gtk_window), FALSE);
    return {};
  }

  auto platform_focus_window_content(Window window) -> Result<void>
  {
    auto *const widget = static_cast<GtkWidget *>(webview_get_native_handle(
        window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (widget == nullptr)
    {
      return fail(Status::InvalidState, "Content webview widget is unavailable");
    }
    if (!gtk_widget_grab_focus(widget))
    {
      return fail(Status::Failed, "The content webview refused keyboard focus");
    }
    return {};
  }

  auto platform_prepare_content_webview_destroy(Window window) -> void
  {
    if (!is_open(window))
    {
      return;
    }

    /* The content engine's own callbacks -- see linux_sever_webview_native_callbacks
     * for the use-after-free this prevents. */
    linux_sever_webview_native_callbacks(window_ptr(window)->webview, window);

    /* Popups this window opened hold its Window_T through LAVISTA_WINDOW_STATE_KEY
     * (URI-scheme resolution); clear those back-references before the state is freed. */
    linux_detach_popups_from_window(window);

    /* The one window-capturing handler that is not on a web view: notify::state on the
     * GdkToplevel, connected by platform_show_window with the Window as its user data.
     * The surface dies with the GtkWindow in platform_destroy_native, but that
     * destruction itself emits state transitions, and the listener they reach expects a
     * live window rather than one mid-teardown. Nothing needs window-state events from
     * here on. */
    if (window_ptr(window)->platform.state_handler_connected &&
        window_ptr(window)->platform.gtk_window != nullptr)
    {
      GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
      if (surface != nullptr)
      {
        (void) g_signal_handlers_disconnect_matched(surface, G_SIGNAL_MATCH_DATA, 0, 0, nullptr, nullptr,
                                                    window_to_argument(window));
      }
      window_ptr(window)->platform.state_handler_connected = false;
    }
  }

  /* Severing is deliberately irreversible, exactly as win64's controller Close() is: if
   * webview_destroy then fails, Window::destroy keeps the window alive with a bridge that
   * no longer delivers script messages. A rare degraded window beats a live
   * use-after-free armed in every closed window, so there is nothing to restore here.
   * (The GtkWindow's own close-request/destroy handlers are untouched by the sever, so
   * such a window can still be closed.) */
  auto platform_restore_content_webview_after_failed_destroy(Window) -> void {}

  /* WebKitGTK's user-script API is synchronous, so binding quiescence cannot block on a
   * wedged renderer here; nothing to detach ahead of a watchdog-forced teardown. */
  auto platform_detach_renderer_for_forced_teardown(Window) -> void {}

  auto platform_destroy_native(Window window) -> void
  {
    if (!is_open(window))
    {
      return;
    }
    if (window_ptr(window)->platform.titlebar_placeholder != nullptr)
    {
      gtk_window_destroy(window_ptr(window)->platform.titlebar_placeholder);
      window_ptr(window)->platform.titlebar_placeholder = nullptr;
    }
    window_ptr(window)->platform.content_box = nullptr;
    if (window_ptr(window)->platform.gtk_window != nullptr)
    {
      GtkWindow *const native_window = window_ptr(window)->platform.gtk_window;
      window_ptr(window)->platform.gtk_window = nullptr;
      gtk_window_destroy(native_window);
    }
  }

  auto platform_pump_events(Window window) -> bool
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return false;
    }
    g_main_context_iteration(nullptr, FALSE);
    return true;
  }

  auto platform_native_window_id(Window window) -> u64
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return 0;
    }
#if defined(GDK_WINDOWING_X11)
    GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
    if (surface == nullptr || !GDK_IS_X11_SURFACE(surface))
    {
      // Wayland: there is deliberately no global window id, and callers must
      // treat 0 as "cannot identify this window" rather than as a valid id.
      return 0;
    }
    // gdk_x11_surface_get_xid is deprecated as of GTK 4.18, but it is the only
    // accessor GTK offers for the XID and there is no replacement; sanctioned
    // use until GTK provides one.
    return static_cast<u64>(gdk_x11_surface_get_xid(surface));
#else
    return 0;
#endif
  }

  auto platform_window_has_input_focus(Window window) -> bool
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return false;
    }
    /* GTK's own answer, which exists on every backend including Wayland (where it comes
     * from the xdg_toplevel activated state). It is the fallback rather than the primary
     * only because the X11 path below was written and verified against a reparenting WM,
     * and this op is load-bearing for the driven gates -- so on X11 the measured path
     * keeps answering, and Wayland stops being told "false" merely because nobody had
     * asked GTK. */
    const auto gtk_answer = [&]() -> bool {
      return gtk_window_is_active(window_ptr(window)->platform.gtk_window) != FALSE;
    };

#if defined(GDK_WINDOWING_X11)
    GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
    if (surface == nullptr || !GDK_IS_X11_SURFACE(surface))
    {
      return gtk_answer(); // Wayland/other backend: GTK can still answer this.
    }
    ::Display *const xdisplay = gdk_x11_display_get_xdisplay(gdk_surface_get_display(surface));
    if (xdisplay == nullptr)
    {
      return false;
    }
    const ::Window target = gdk_x11_surface_get_xid(surface);
    ::Window focus = 0;
    int revert_to = 0;
    if (XGetInputFocus(xdisplay, &focus, &revert_to) == 0 || focus == None || focus == PointerRoot)
    {
      return false;
    }
    // Walk the input-focus window up its ancestor chain: if the target's GDK
    // surface is anywhere on that path, this window holds focus. This is
    // invariant under a reparenting WM (which inserts a frame between root and
    // the surface), where comparing ids at a fixed tree level fails.
    const ::Window root = DefaultRootWindow(xdisplay);
    ::Window current = focus;
    for (int depth = 0; depth < 64 && current != 0; ++depth)
    {
      if (current == target)
      {
        return true;
      }
      if (current == root)
      {
        break;
      }
      ::Window returned_root = 0, parent = 0, *children = nullptr;
      unsigned int child_count = 0;
      if (XQueryTree(xdisplay, current, &returned_root, &parent, &children, &child_count) == 0)
      {
        break;
      }
      if (children != nullptr)
      {
        XFree(children);
      }
      if (parent == 0 || parent == current)
      {
        break;
      }
      current = parent;
    }
    return false;
#else
    // No X11 backend compiled in at all: GTK's answer is the only one there is, and it
    // is a real answer rather than the blanket false this used to return.
    return gtk_answer();
#endif
  }

  auto platform_wait_events(Window window, u32 timeout_ms) -> void
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return;
    }
    // Block on the GLib main context until an event is ready, bounded by a one-shot
    // timeout so the caller's loop idles at ~0% CPU yet still wakes for timeout-driven
    // work (the close watchdog). The timeout source firing counts as an event, ending
    // the otherwise-indefinite blocking iteration; remove it if real input woke us first.
    const guint timeout_id = g_timeout_add(
        static_cast<guint>(timeout_ms), [](gpointer) -> gboolean { return G_SOURCE_REMOVE; }, nullptr);
    g_main_context_iteration(nullptr, TRUE);
    if (g_main_context_find_source_by_id(nullptr, timeout_id) != nullptr)
    {
      g_source_remove(timeout_id);
    }
  }

  auto platform_sync_window_frame_from_native(Window window) -> void
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return;
    }

    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window_is_maximized(gtk_window))
    {
      return; // retain the restored bounds while maximized
    }

    GtkWidget *const widget = GTK_WIDGET(gtk_window);
    const int width = gtk_widget_get_width(widget);
    const int height = gtk_widget_get_height(widget);
    if (width > 0 && height > 0)
    {
      window_ptr(window)->width = static_cast<i32>(width);
      window_ptr(window)->height = static_cast<i32>(height);
    }

    // Wayland intentionally does not expose global window coordinates. X11 can
    // round-trip them; on Wayland preserve the last requested/compositor-neutral
    // values while still keeping size and maximized state accurate.
    int x = 0;
    int y = 0;
    if (linux_gtk_window_position(gtk_window, x, y))
    {
      window_ptr(window)->x = static_cast<i32>(x);
      window_ptr(window)->y = static_cast<i32>(y);
    }
  }

  auto platform_set_window_position(Window window, i32 x, i32 y) -> Result<void>
  {
    if (window_ptr(window)->platform.gtk_window != nullptr)
    {
      linux_gtk_window_move(window_ptr(window)->platform.gtk_window, x, y);
      platform_layout_webviews(window);
    }
    return {};
  }

  auto platform_set_window_size(Window window, i32 width, i32 height) -> Result<void>
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is null");
    }
    {
      const int w = static_cast<int>(width);
      const int h = static_cast<int>(height);
      gtk_window_set_default_size(window_ptr(window)->platform.gtk_window, w, h);
      gtk_widget_queue_allocate(GTK_WIDGET(window_ptr(window)->platform.gtk_window));
    }
    platform_layout_webviews(window);
    return {};
  }

  auto platform_start_window_drag(Window window) -> void
  {
    if (window_ptr(window)->platform.gtk_window != nullptr)
    {
      GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
      GdkDisplay *display = gtk_widget_get_display(GTK_WIDGET(window_ptr(window)->platform.gtk_window));
      GdkSeat *seat = display != nullptr ? gdk_display_get_default_seat(display) : nullptr;
      GdkDevice *pointer = seat != nullptr ? gdk_seat_get_pointer(seat) : nullptr;
      double px = 0.0;
      double py = 0.0;
      if (surface != nullptr && pointer != nullptr && GDK_IS_TOPLEVEL(surface))
      {
        gdk_surface_get_device_position(surface, pointer, &px, &py, nullptr);
        gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), pointer, 1, px, py, GDK_CURRENT_TIME);
      }
    }
  }

  auto platform_minimize_window(Window window) -> void
  {
    if (window_ptr(window)->platform.gtk_window == nullptr)
    {
      return;
    }
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window_ptr(window)->platform.gtk_window));
    if (surface != nullptr && GDK_IS_TOPLEVEL(surface))
    {
      gdk_toplevel_minimize(GDK_TOPLEVEL(surface));
    }
  }

  // The live GdkToplevel state bitmask (maximized/fullscreen/focused/...), read
  // from the surface -- the WM's observed truth, not a value we cached from a
  // request. 0 when there is no toplevel surface (not yet realized, or Wayland
  // headless quirk); callers read that as "no state bits", never as an error.
  static auto linux_toplevel_state(GtkWindow *gtk_window) -> GdkToplevelState
  {
    if (gtk_window == nullptr)
    {
      return static_cast<GdkToplevelState>(0);
    }
    GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(gtk_window));
    if (surface == nullptr || !GDK_IS_TOPLEVEL(surface))
    {
      return static_cast<GdkToplevelState>(0);
    }
    return gdk_toplevel_get_state(GDK_TOPLEVEL(surface));
  }

  // Pump the GLib main context (non-blocking) until the observed toplevel state
  // matches `want_set` for `mask`, or the deadline passes. Under a reparenting
  // WM gtk_window_maximize/fullscreen are async: the WM applies the change on a
  // later configure event, so reading the state immediately returns the PRE-op
  // value (defect D-3b). Waiting for the observed transition makes the state we
  // then report the real one. Bounded so a WM that refuses the request (or none
  // at all, under bare Xvfb) returns promptly rather than hanging.
  static auto linux_wait_for_toplevel_state(GtkWindow *gtk_window, GdkToplevelState mask,
                                            bool want_set, int timeout_ms) -> bool
  {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;)
    {
      const bool is_set = (linux_toplevel_state(gtk_window) & mask) != 0;
      if (is_set == want_set)
      {
        return true;
      }
      if (std::chrono::steady_clock::now() >= deadline)
      {
        return false;
      }
      (void) g_main_context_iteration(nullptr, FALSE); // process ready events, do not block
      g_usleep(2000);
    }
  }

  auto platform_window_is_maximized(Window window) -> bool
  {
    return (linux_toplevel_state(window_ptr(window)->platform.gtk_window) &
            GDK_TOPLEVEL_STATE_MAXIMIZED) != 0;
  }

  auto platform_window_is_fullscreen(Window window) -> bool
  {
    return (linux_toplevel_state(window_ptr(window)->platform.gtk_window) &
            GDK_TOPLEVEL_STATE_FULLSCREEN) != 0;
  }

  auto platform_toggle_maximize_window(Window window) -> void
  {
    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window == nullptr)
    {
      return;
    }
    const bool maxed = platform_window_is_maximized(window);
    if (maxed)
    {
      gtk_window_unmaximize(gtk_window);
    }
    else
    {
      gtk_window_maximize(gtk_window);
    }
    linux_wait_for_toplevel_state(gtk_window, GDK_TOPLEVEL_STATE_MAXIMIZED, !maxed, 1000);
  }

  auto platform_maximize_window(Window window) -> void
  {
    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window == nullptr)
    {
      return;
    }
    gtk_window_maximize(gtk_window);
    linux_wait_for_toplevel_state(gtk_window, GDK_TOPLEVEL_STATE_MAXIMIZED, true, 1000);
  }

  auto platform_unmaximize_window(Window window) -> void
  {
    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window == nullptr)
    {
      return;
    }
    gtk_window_unmaximize(gtk_window);
    linux_wait_for_toplevel_state(gtk_window, GDK_TOPLEVEL_STATE_MAXIMIZED, false, 1000);
  }

  auto platform_supports(Capability capability) -> bool
  {
    switch (capability)
    {
    case Capability::FileDragOut:         return true;  // stage_file_drag copies into a per-drag temp dir; SPA points text/uri-list there (a MOVE relocates only the disposable copy)
    case Capability::BinaryPostTransport: return true;  // lavista-bin custom URI scheme handler
    case Capability::PerWindowFrameTheme: return false; // GTK offers only an app-wide dark preference, no per-window border
    case Capability::OsColorSchemeEvents: return true;  // org.freedesktop.appearance portal: SettingChanged raise + Read query (GtkSettings fallback)
    case Capability::OsResumeEvents:      return true;  // logind PrepareForSleep(false); degrades where the bus is unreachable
    case Capability::EmbeddedBundle:      return true;  // ELF-embedded bundle image
    case Capability::InputFocusQuery:     return true;  // X11 focus-chain (primary) + xdg activated state on Wayland
    case Capability::WindowRaise:
    {
      // Window::move_to_top is gtk_window_present() everywhere; an X11 WM honours the raise,
      // but a Wayland compositor may decline an unsolicited one (focus-stealing
      // prevention). Report the capability by the live session backend so the host branches
      // on capability, not OS. gdk_display_get_default() needs GTK up; ensure it first.
      (void) ensure_gtk_initialized();
#if defined(GDK_WINDOWING_X11)
      GdkDisplay *const display = gdk_display_get_default();
      if (display != nullptr && GDK_IS_X11_DISPLAY(display))
      {
        return true;
      }
#endif
      return false; // Wayland / no display backend: the raise is not guaranteed
    }
    }
    return false;
  }

  // Reads one uint32 key from the org.freedesktop.appearance namespace of the settings
  // portal on the session bus. Returns true iff the portal answered (so the caller knows
  // whether to fall back to GtkSettings). Handles the older portal versions that double-wrap
  // the value in a second variant. color-scheme: 0 no-preference, 1 prefer-dark, 2
  // prefer-light. contrast: 0 normal, 1 high (a newer key -- absent leaves *out untouched).
  static bool linux_portal_read_appearance_uint(GDBusConnection *bus, const char *key, guint32 *out)
  {
    GError *error = nullptr;
    GVariant *const reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings", "Read",
        g_variant_new("(ss)", "org.freedesktop.appearance", key), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 1000 /* ms */, nullptr, &error);
    if (reply == nullptr)
    {
      if (error != nullptr)
      {
        g_error_free(error);
      }
      return false;
    }
    GVariant *value = nullptr;
    g_variant_get(reply, "(v)", &value);
    while (value != nullptr && g_variant_is_of_type(value, G_VARIANT_TYPE_VARIANT))
    {
      GVariant *const inner = g_variant_get_variant(value);
      g_variant_unref(value);
      value = inner;
    }
    bool ok = false;
    if (value != nullptr && g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32))
    {
      *out = g_variant_get_uint32(value);
      ok = true;
    }
    if (value != nullptr)
    {
      g_variant_unref(value);
    }
    g_variant_unref(reply);
    return ok;
  }

  auto platform_query_color_scheme() -> ColorScheme
  {
    // Query half of ColorSchemeChanged. Reads the SAME source the raise
    // site (linux_connect_os_event_sources below) watches, so an event and the value the host
    // re-reads for it cannot disagree: the org.freedesktop.appearance settings portal where it
    // is reachable, GtkSettings otherwise. A portal-less session degrades honestly the way
    // Resumed does when the system bus is absent -- see supports(OsColorSchemeEvents).
    ColorScheme scheme{};
    GError *bus_error = nullptr;
    if (GDBusConnection *const bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &bus_error); bus != nullptr)
    {
      guint32 color = 0;
      if (linux_portal_read_appearance_uint(bus, "color-scheme", &color))
      {
        scheme.dark = (color == 1); // 1 = prefer-dark; 0/2 = no-preference/prefer-light
        guint32 contrast = 0;
        if (linux_portal_read_appearance_uint(bus, "contrast", &contrast))
        {
          scheme.high_contrast = (contrast == 1);
        }
        g_object_unref(bus);
        return scheme; // the portal answered -- the aligned modern source
      }
      g_object_unref(bus);
    }
    else if (bus_error != nullptr)
    {
      g_error_free(bus_error);
    }

    // Fallback: no portal reachable. GtkSettings is the documented fallback -- the dark
    // preference plus the theme NAME, which is how the high-contrast themes announce
    // themselves. (gtk-application-prefer-dark-theme is also written by
    // platform_apply_window_frame_theme, so a portal-less session reflects the app's own
    // theme choice; that is the least-bad answer where the OS exposes no portal, and the
    // raise site drops to the same GtkSettings source so the two still agree.)
    if (GtkSettings *const settings = gtk_settings_get_default(); settings != nullptr)
    {
      gboolean prefer_dark = FALSE;
      gchar *theme_name = nullptr;
      g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer_dark, "gtk-theme-name", &theme_name, nullptr);
      scheme.dark = (prefer_dark != FALSE);
      if (theme_name != nullptr)
      {
        scheme.high_contrast =
            (g_strrstr(theme_name, "HighContrast") != nullptr) || (g_strrstr(theme_name, "highcontrast") != nullptr);
        g_free(theme_name);
      }
    }
    return scheme;
  }

  // ---- Shell-integration op family ------------------------------------
  // The linux arm of the shell-integration family (freedesktop verbs). These run in the process
  // that owns the window, so the spawned file-manager / handler window wins the
  // foreground-activation race. An absent tool comes back as a failed Result.

  auto platform_reveal_path_in_file_manager(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail(Status::InvalidArgument, "reveal-in-file-manager: empty path");
    }
    // FileManager1.ShowItems(as uris, s startup_id). Build the file:// URI arg for
    // dbus-send before forking so the child inherits it copy-on-write.
    const String uri_arg = String("array:string:file://") + path;

    const pid_t pid = fork();
    if (pid == 0)
    {
      // Double-fork so the grandchild (dbus-send) is reparented to init -- no zombie
      // for the host to reap, and it outlives this transient child.
      if (fork() == 0)
      {
        execlp("dbus-send", "dbus-send", "--session", "--dest=org.freedesktop.FileManager1", "--type=method_call",
               "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1.ShowItems", uri_arg.c_str(),
               "string:", static_cast<char *>(nullptr));
        _exit(127); // dbus-send unavailable
      }
      _exit(0);
    }
    if (pid > 0)
    {
      waitpid(pid, nullptr, 0); // reap the transient intermediate child immediately
      return {};                // best-effort hand-off, like the Windows Explorer path
    }
    return fail(Status::Failed, "reveal-in-file-manager: could not fork to invoke the file manager");
  }

  auto platform_open_external_target(const String &target) -> Result<void>
  {
    if (target.empty())
    {
      return fail(Status::InvalidArgument, "open-external: empty target");
    }
    const pid_t pid = fork();
    if (pid == 0)
    {
      // Double-fork so the grandchild (xdg-open) reparents to init -- no zombie to reap.
      if (fork() == 0)
      {
        execlp("xdg-open", "xdg-open", target.c_str(), static_cast<char *>(nullptr));
        _exit(127); // xdg-open unavailable
      }
      _exit(0);
    }
    if (pid > 0)
    {
      waitpid(pid, nullptr, 0); // reap the transient intermediate child
      return {};                // true means "handed off", not "handler ran" (best-effort)
    }
    return fail(Status::Failed, "open-external: could not fork to invoke xdg-open");
  }

  auto platform_move_to_trash(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail(Status::InvalidArgument, "move-to-trash: empty path");
    }
    const pid_t pid = fork();
    if (pid == 0)
    {
      execlp("gio", "gio", "trash", "--", path.c_str(), static_cast<char *>(nullptr));
      _exit(127); // gio unavailable
    }
    if (pid <= 0)
    {
      return fail(Status::Failed, "move-to-trash: could not fork to invoke gio trash");
    }
    int status = 0;
    if (waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0)
    {
      return {};
    }
    return fail(Status::InvalidState, "move-to-trash: `gio trash` is unavailable or refused the path");
  }

  auto platform_move_window_top(Window window) -> void
  {
    /* The frontend exposes a `moveTop` verb, and on linux it silently did nothing --
     * a request that looks honoured and is not. gtk_window_present() is the toolkit's
     * raise-and-focus, and it is the same call GTK itself makes for this.
     *
     * Wayland compositors may decline to raise a window that has no recent user
     * interaction (focus-stealing prevention). That refusal belongs to the compositor
     * and is the same behaviour a user gets from any GTK app; what matters here is that
     * the request is actually made rather than dropped on the floor. The op returns void
     * on every platform, so there is no channel to report a compositor's refusal
     * through, and inventing one would be a bigger change than this gap warrants. */
    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window != nullptr)
    {
      gtk_window_present(gtk_window);
    }
  }

  auto platform_set_fullscreen(Window window, bool fullscreen) -> Result<void>
  {
    GtkWindow *const gtk_window = window_ptr(window)->platform.gtk_window;
    if (gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    if (fullscreen)
    {
      gtk_window_fullscreen(gtk_window);
    }
    else
    {
      gtk_window_unfullscreen(gtk_window);
    }
    linux_wait_for_toplevel_state(gtk_window, GDK_TOPLEVEL_STATE_FULLSCREEN, fullscreen, 1000);
    return {};
  }

  // S5 3C native window/OS event notification (listener stored per platform TU; only the
  // platform that raises events calls notify, but the setter must link everywhere).
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_window_event_listener;
  }

  // GdkToplevel::state changed -- the WM applied a maximize/fullscreen/focus
  // transition. Raise ONE StateChanged so the embedder rebuilds the validated
  // window.stateChanged envelope from live state (D-4). The same notify path
  // feeds the event and the query answers: one observed source of truth.
  static void linux_on_toplevel_state_notify(GObject *, GParamSpec *, gpointer user_data)
  {
    notify_window_state_event(window_from_argument(user_data), 0 /* StateChanged */);
  }

  /* ---- ColorSchemeChanged, Resumed and DisplayChanged on linux ---------------------
   *
   * win64 raises all four event kinds from its WndProc; on linux StateChanged comes from
   * the window, and these three need their own sources.
   *
   * Lifetime is the whole difficulty. GtkSettings is app-wide and the monitor list is
   * display-wide: both outlive any window, so a plain g_signal_connect would keep firing
   * into a freed Window after that window closed. Every connection below is made with
   * g_signal_connect_object against the GtkWindow, which disconnects the handler when the
   * window is finalized; the Window itself is recovered FROM the GtkWindow rather than
   * captured, so no raw pointer outlives the thing it points at.
   */
  static constexpr const char *LAVISTA_GTK_WINDOW_OWNER_KEY = "lavista-window-owner";
  static constexpr const char *LAVISTA_SLEEP_SUBSCRIPTION_KEY = "lavista-sleep-subscription";
  static constexpr const char *LAVISTA_APPEARANCE_SUBSCRIPTION_KEY = "lavista-appearance-subscription";

  static auto linux_window_from_gtk(gpointer gtk_window) -> Window
  {
    if (gtk_window == nullptr)
    {
      return {};
    }
    return window_from_argument(g_object_get_data(G_OBJECT(gtk_window), LAVISTA_GTK_WINDOW_OWNER_KEY));
  }

  static void linux_raise_for_gtk_window(gpointer gtk_window, u8 kind)
  {
    if (Window const window = linux_window_from_gtk(gtk_window); is_open(window))
    {
      notify_window_state_event(window, kind);
    }
  }

  // Monitor topology changed: a display plugged, unplugged or reconfigured.
  static void linux_on_monitors_changed(GListModel *, guint, guint, guint, gpointer gtk_window)
  {
    linux_raise_for_gtk_window(gtk_window, 1 /* DisplayChanged */);
  }

  // This window's scale factor changed -- a DPI change affecting it, which win64 folds
  // into the same event kind.
  static void linux_on_scale_factor_notify(GObject *, GParamSpec *, gpointer gtk_window)
  {
    linux_raise_for_gtk_window(gtk_window, 1 /* DisplayChanged */);
  }

  static void linux_on_prepare_for_sleep(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                                         const gchar *, GVariant *parameters, gpointer gtk_window)
  {
    // PrepareForSleep(true) is "about to suspend"; the resume edge is the false one.
    gboolean going_to_sleep = TRUE;
    if (parameters != nullptr && g_variant_is_of_type(parameters, G_VARIANT_TYPE("(b)")))
    {
      g_variant_get(parameters, "(b)", &going_to_sleep);
    }
    if (going_to_sleep == FALSE)
    {
      linux_raise_for_gtk_window(gtk_window, 2 /* Resumed */);
    }
  }

  // The desktop's colour-scheme preference moved. The host re-queries the whole scheme
  // (light/dark + high-contrast) on any ColorSchemeChanged, so both the settings-portal path
  // and the GtkSettings fallback funnel through this one raise.
  static void linux_on_color_scheme_changed(gpointer gtk_window)
  {
    linux_raise_for_gtk_window(gtk_window, 3 /* ColorSchemeChanged */);
  }

  // Portal SettingChanged(namespace, key, value). The subscription is already filtered to the
  // org.freedesktop.appearance namespace via arg0; guard the key so an unrelated appearance
  // setting does not spuriously raise ColorSchemeChanged. This is the source the query
  // (platform_query_color_scheme) prefers, so the pair reads identically.
  static void linux_on_portal_setting_changed(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                                              const gchar *, GVariant *parameters, gpointer gtk_window)
  {
    const gchar *ns = nullptr;
    const gchar *key = nullptr;
    if (parameters != nullptr && g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssv)")))
    {
      g_variant_get_child(parameters, 0, "&s", &ns);
      g_variant_get_child(parameters, 1, "&s", &key);
    }
    if (ns != nullptr && key != nullptr && g_strcmp0(ns, "org.freedesktop.appearance") == 0 &&
        (g_strcmp0(key, "color-scheme") == 0 || g_strcmp0(key, "contrast") == 0))
    {
      linux_on_color_scheme_changed(gtk_window);
    }
  }

  // GtkSettings fallback (no portal): a portal-less session's only colour-scheme signal. Both
  // properties matter -- the dark preference and the theme NAME (how high-contrast themes
  // announce themselves), the same two the query's fallback reads.
  static void linux_on_theme_settings_notify(GObject *, GParamSpec *, gpointer gtk_window)
  {
    linux_on_color_scheme_changed(gtk_window);
  }

  // A session-bus subscription (logind PrepareForSleep, the portal SettingChanged) is not tied
  // to any GObject, so it must be explicitly unsubscribed when its window is finalized.
  struct LinuxBusSubscription
  {
    GDBusConnection *bus{nullptr};
    guint id{0};
  };

  static void linux_connect_os_event_sources(Window window, GtkWindow *gtk_window, GdkSurface *surface)
  {
    if (gtk_window == nullptr)
    {
      return;
    }
    g_object_set_data(G_OBJECT(gtk_window), LAVISTA_GTK_WINDOW_OWNER_KEY, window_to_argument(window));

    if (surface != nullptr)
    {
      g_signal_connect_object(surface, "notify::scale-factor", G_CALLBACK(linux_on_scale_factor_notify),
                              G_OBJECT(gtk_window), G_CONNECT_DEFAULT);
      if (GdkDisplay *const display = gdk_surface_get_display(surface); display != nullptr)
      {
        if (GListModel *const monitors = gdk_display_get_monitors(display); monitors != nullptr)
        {
          g_signal_connect_object(monitors, "items-changed", G_CALLBACK(linux_on_monitors_changed),
                                  G_OBJECT(gtk_window), G_CONNECT_DEFAULT);
        }
      }
    }

    /* ColorSchemeChanged. The query
     * (platform_query_color_scheme) and this raise read the SAME source, so an event and the
     * value the host re-reads for it cannot disagree: the org.freedesktop.appearance settings
     * portal where a session bus + portal is reachable, GtkSettings otherwise. A portal-less
     * session degrades to "ColorSchemeChanged is never raised", the same honest-absence
     * posture Resumed takes where the system bus is unreachable. */
    bool appearance_wired = false;
    {
      GError *appearance_error = nullptr;
      GDBusConnection *const session_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &appearance_error);
      if (session_bus != nullptr)
      {
        // arg0 == the appearance namespace: the bus filters to that namespace's SettingChanged
        // signals before they ever reach the handler.
        const guint sub_id = g_dbus_connection_signal_subscribe(
            session_bus, "org.freedesktop.portal.Desktop", "org.freedesktop.portal.Settings", "SettingChanged",
            "/org/freedesktop/portal/desktop", "org.freedesktop.appearance", G_DBUS_SIGNAL_FLAGS_NONE,
            linux_on_portal_setting_changed, static_cast<gpointer>(gtk_window), nullptr);
        if (sub_id != 0)
        {
          auto *const held = new LinuxBusSubscription{session_bus, sub_id};
          g_object_set_data_full(G_OBJECT(gtk_window), LAVISTA_APPEARANCE_SUBSCRIPTION_KEY, held,
                                 +[](gpointer data) {
                                   auto *const owned = static_cast<LinuxBusSubscription *>(data);
                                   g_dbus_connection_signal_unsubscribe(owned->bus, owned->id);
                                   g_object_unref(owned->bus);
                                   delete owned;
                                 });
          appearance_wired = true;
        }
        else
        {
          g_object_unref(session_bus);
        }
      }
      else if (appearance_error != nullptr)
      {
        g_error_free(appearance_error);
      }
    }

    if (!appearance_wired)
    {
      /* No portal reachable: GtkSettings is the fallback the query also drops to. Both
       * properties matter -- a portal-aware session flips the dark preference, and the theme
       * NAME is how the high-contrast themes announce themselves. g_signal_connect_object
       * disconnects the handler when the window is finalized, so the app-wide settings object
       * does not fire into a freed Window. */
      if (GtkSettings *const settings = gtk_settings_get_default(); settings != nullptr)
      {
        g_signal_connect_object(settings, "notify::gtk-application-prefer-dark-theme",
                                G_CALLBACK(linux_on_theme_settings_notify), G_OBJECT(gtk_window),
                                G_CONNECT_DEFAULT);
        g_signal_connect_object(settings, "notify::gtk-theme-name", G_CALLBACK(linux_on_theme_settings_notify),
                                G_OBJECT(gtk_window), G_CONNECT_DEFAULT);
      }
    }

    /* Wake-from-sleep has no GTK signal; logind is the portable source. The system bus is
     * not always reachable (a sandbox need not expose it), so this degrades to "Resumed is
     * never raised" rather than failing the window -- the same honest-absence posture this
     * file already takes for capabilities a session does not offer. */
    GError *bus_error = nullptr;
    GDBusConnection *const system_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &bus_error);
    if (system_bus == nullptr)
    {
      if (bus_error != nullptr)
      {
        g_error_free(bus_error);
      }
      return;
    }
    auto *const held = new LinuxBusSubscription{
        system_bus,
        g_dbus_connection_signal_subscribe(system_bus, "org.freedesktop.login1",
                                           "org.freedesktop.login1.Manager", "PrepareForSleep",
                                           "/org/freedesktop/login1", nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
                                           linux_on_prepare_for_sleep, static_cast<gpointer>(gtk_window),
                                           nullptr)};
    // Unlike the signal connections above, a bus subscription is not tied to any GObject:
    // without this, a closed window's slot keeps receiving suspend/resume traffic for the
    // rest of the process lifetime.
    g_object_set_data_full(G_OBJECT(gtk_window), LAVISTA_SLEEP_SUBSCRIPTION_KEY, held,
                           +[](gpointer data) {
                             auto *const owned = static_cast<LinuxBusSubscription *>(data);
                             g_dbus_connection_signal_unsubscribe(owned->bus, owned->id);
                             g_object_unref(owned->bus);
                             delete owned;
                           });
  }
  auto set_window_event_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void
  {
    g_window_event_listener = std::move(listener);
  }
  auto notify_window_state_event(Window window, u8 kind) -> void
  {
    if (g_window_event_listener && is_open(window))
    {
      (*g_window_event_listener)(window, kind);
    }
  }

  // D2 renderer/webview death notification (listener stored per platform TU; only the platform that
  // raises the signal calls notify, but the setter must link everywhere). Peer of the window-event
  // plumbing above.
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_renderer_death_listener;
  }
  auto set_renderer_death_listener_internal(Option<Function<auto(Window, u8)->void>> listener) -> void
  {
    g_renderer_death_listener = std::move(listener);
  }
  auto notify_renderer_death(Window window, u8 reason) -> void
  {
    if (g_renderer_death_listener && is_open(window))
    {
      (*g_renderer_death_listener)(window, reason);
    }
  }

  // WebKitGTK 6.0 (GTK4) signals a content-process death via `web-process-terminated` with a
  // WebKitWebProcessTerminationReason. Map it to the RendererDeathReason underlying value (0=Crashed
  // 1=KilledByOom 2=Unresponsive) and route it to the embedder listener. A TERMINATED_BY_API stop is
  // a deliberate teardown, not a fault, so it is not reported. (Compiled blind on the Windows source
  // box; needs .42 verification -- see D2-NOTES.)
  static void linux_on_web_process_terminated(WebKitWebView *, WebKitWebProcessTerminationReason reason,
                                              gpointer user_data)
  {
    u8 mapped = 0; // Crashed
    switch (reason)
    {
    case WEBKIT_WEB_PROCESS_EXCEEDED_MEMORY_LIMIT:
      mapped = 1; // KilledByOom
      break;
    case WEBKIT_WEB_PROCESS_TERMINATED_BY_API:
      return; // deliberate teardown -- not a death worth reporting
    case WEBKIT_WEB_PROCESS_CRASHED:
    default:
      mapped = 0; // Crashed
      break;
    }
    notify_renderer_death(window_from_argument(user_data), mapped);
  }

  auto platform_close_window(Window window) -> void
  {
    if (window_ptr(window)->platform.gtk_window != nullptr)
    {
      gtk_window_close(window_ptr(window)->platform.gtk_window);
    }
  }

  auto platform_apply_window_frame_theme(Window window, bool dark, u32) -> void
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return;
    }

    // LaVista draws its own titlebar inside WebKit, so GTK has no native border
    // equivalent to Windows' per-window DWMWA_BORDER_COLOR. GTK-owned surfaces
    // (dialogs, popovers, and any compositor-drawn CSD), however, should follow
    // the page's light/dark choice. GtkSettings is display/application-wide
    // rather than per-window; this is GTK's supported preference mechanism and
    // matches the app-wide theme contract used by LaVista's popup windows.
    GtkSettings *const settings = gtk_widget_get_settings(GTK_WIDGET(window_ptr(window)->platform.gtk_window));
    if (settings != nullptr)
    {
      g_object_set(settings, "gtk-application-prefer-dark-theme", dark ? TRUE : FALSE, nullptr);
    }
  }

  auto platform_apply_frame_theme_to_native_handle(void *) -> void
  {
  }

  auto platform_set_popup_titlebar_defaults(const String &theme, const String &icon_path) -> void
  {
    g_popup_titlebar_theme = theme;
    g_popup_titlebar_icon_path = icon_path;
  }

  auto platform_sync_popup_titlebar_theme(const String &background, const String &foreground, const String &border)
      -> void
  {
    // Record for popups created later (baked into their initial inline style).
    g_popup_titlebar_bg = background;
    g_popup_titlebar_fg = foreground;
    g_popup_titlebar_border = border;

    // Recolour every open popup's title bar live -- the same script set_titlebar_theme
    // evals on the main window's bar, run against each popup's title-bar webview
    // (mirrors the win64 implementation of this function).
    if (g_linux_popups.empty())
    {
      return;
    }
    const String bg = linux_json_escape(background);
    const String fg = linux_json_escape(foreground);
    const String bd = linux_json_escape(border);
    String js;
    js += "(function(){var r=document.querySelector('.lavista-tb-root');if(!r)return;"
          "var s=function(k,v){if(v)r.style.setProperty(k,v);};"
          "s('--tb-bg',";
    js += bg;
    js += ");s('--tb-fg',";
    js += fg;
    js += ");s('--tb-fg-title',";
    js += fg;
    js += ");s('--tb-border',";
    js += bd;
    js += ");})();";
    for (LinuxPopupState *const st : g_linux_popups)
    {
      if (st != nullptr && st->titlebar_webview != nullptr)
      {
        (void) webview_eval(st->titlebar_webview, js.c_str());
      }
    }
  }

  auto platform_create_titlebar_webview(Window window) -> Result<void>
  {
    if (window_ptr(window)->titlebar_webview != nullptr)
    {
      return {};
    }
    if (window_ptr(window)->platform.gtk_window == nullptr || window_ptr(window)->platform.content_box == nullptr)
    {
      return fail(Status::InvalidState, "Native window is null");
    }

    /* Stay-alive placeholder GtkWindow used only to satisfy webview_create()'s GtkWindow-parent requirement. It
     * is never mapped (no gtk_widget_set_visible(TRUE) call). After webview_create() installs the webkit widget
     * as this placeholder's child we steal it into `content_box` alongside the main content webview. */
    GtkWidget *const placeholder = gtk_window_new();
    window_ptr(window)->platform.titlebar_placeholder = GTK_WINDOW(placeholder);

    window_ptr(window)->titlebar_webview = webview_create(0, placeholder);
    if (window_ptr(window)->titlebar_webview == nullptr)
    {
      gtk_window_destroy(GTK_WINDOW(placeholder));
      window_ptr(window)->platform.titlebar_placeholder = nullptr;
      return fail(Status::Failed, "titlebar webview_create() failed");
    }

    GtkWidget *const tb_widget = static_cast<GtkWidget *>(
        webview_get_native_handle(window_ptr(window)->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (tb_widget == nullptr)
    {
      (void) webview_destroy(window_ptr(window)->titlebar_webview);
      window_ptr(window)->titlebar_webview = nullptr;
      gtk_window_destroy(GTK_WINDOW(placeholder));
      window_ptr(window)->platform.titlebar_placeholder = nullptr;
      return fail(Status::InvalidState, "titlebar webview UI widget is null");
    }
    linux_bind_webview_to_window(tb_widget, *window_ptr(window));
    linux_apply_native_app_webview_settings(tb_widget);

    /* Reparent the widget from the placeholder into the shared content box above the main webview. */
    g_object_ref(tb_widget);
    gtk_window_set_child(GTK_WINDOW(placeholder), nullptr);

    gtk_widget_set_hexpand(tb_widget, TRUE);
    gtk_widget_set_vexpand(tb_widget, FALSE);
    const int tb_h = window_ptr(window)->titlebar_height_px > 0 ? static_cast<int>(window_ptr(window)->titlebar_height_px) : 40;
    gtk_widget_set_size_request(tb_widget, -1, tb_h);
    gtk_box_prepend(GTK_BOX(window_ptr(window)->platform.content_box), tb_widget);
    g_object_unref(tb_widget);

    return {};
  }

  auto platform_destroy_titlebar_webview(Window window) -> Result<void>
  {
    if (window_ptr(window)->titlebar_webview == nullptr)
    {
      return {};
    }

    /* The titlebar engine registers `__webview__` on its own UserContentManager exactly
     * as the content engine does, so it carries the identical dangling-closure defect.
     * There is no separate prepare seam for it -- this function is where its
     * webview_destroy lives -- so sever here, before anything else touches the widget. */
    linux_sever_webview_native_callbacks(window_ptr(window)->titlebar_webview, window);

    /* Remove the widget from our box before webview_destroy() unrefs it, otherwise the box would be left
     * holding a dangling pointer. webview.h's non-owning destructor defensively no-ops its remove_child call
     * when its `m_window` (the placeholder) no longer owns the widget. */
    if (window_ptr(window)->platform.content_box != nullptr)
    {
      GtkWidget *const tb_widget = static_cast<GtkWidget *>(
          webview_get_native_handle(window_ptr(window)->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
      if (tb_widget != nullptr &&
          gtk_widget_get_parent(tb_widget) == GTK_WIDGET(window_ptr(window)->platform.content_box))
      {
        gtk_box_remove(GTK_BOX(window_ptr(window)->platform.content_box), tb_widget);
      }
    }

    auto r = webview_error_to_result(webview_destroy(window_ptr(window)->titlebar_webview), "webview_destroy(titlebar)");
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(window)->titlebar_webview = nullptr;

    if (window_ptr(window)->platform.titlebar_placeholder != nullptr)
    {
      gtk_window_destroy(window_ptr(window)->platform.titlebar_placeholder);
      window_ptr(window)->platform.titlebar_placeholder = nullptr;
    }
    return {};
  }

  auto platform_layout_webviews(Window window) -> void
  {
    /* GtkBox handles vertical stacking and distribution automatically; we only need to keep the titlebar
     * widget's requested height in sync with window_ptr(window)->titlebar_height_px when Window::set_titlebar() changes it. */
    if (window_ptr(window)->platform.content_box == nullptr || window_ptr(window)->titlebar_webview == nullptr)
    {
      return;
    }

    GtkWidget *const tb_widget = static_cast<GtkWidget *>(
        webview_get_native_handle(window_ptr(window)->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (tb_widget == nullptr)
    {
      return;
    }
    const int tb_h = window_ptr(window)->titlebar_height_px > 0 ? static_cast<int>(window_ptr(window)->titlebar_height_px) : 0;
    gtk_widget_set_size_request(tb_widget, -1, tb_h);
  }

  auto set_external_drop_resolver(Option<ExternalFileDropResolver> resolver) -> void
  {
    g_external_file_drop_resolver = std::move(resolver);
  }

  // The webview_t-keyed entry the shared layer knows (Window::inject_file_drop, the test
  // adapter's external-drop-inject). Real GTK drops enter the same tail directly from
  // linux_external_drop_perform, so both exercise an identical resolve + dispatch.
  auto resolve_and_dispatch_external_drop(webview_t w, u32 x, u32 y, Span<const String> paths) -> String
  {
    if (w == nullptr)
    {
      return {};
    }
    auto *const widget =
        static_cast<GtkWidget *>(webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (widget == nullptr || !WEBKIT_IS_WEB_VIEW(widget))
    {
      return {};
    }
    return linux_dispatch_external_drop(WEBKIT_WEB_VIEW(widget), x, y, paths);
  }
} // namespace lavista::_internal

#if defined(__linux__) && !defined(__ANDROID__)
namespace lavista::_internal
{
  auto platform_post_binary_data(Window window, const Span<const u8> &buffer) -> Result<String>
  {
    if (!is_open(window))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }

    window_ptr(window)->next_binary_buffer_id++;
    String id = std::to_string(window_ptr(window)->next_binary_buffer_id).c_str();
    Vec<u8> bytes;
    const usize n = static_cast<usize>(buffer.size());
    bytes.resize(n);
    if (n > 0)
    {
      std::memcpy(bytes.data(), buffer.data(), n);
    }
    window_ptr(window)->pending_binary_buffers.insert_or_assign(id, std::move(bytes));

    return id;
  }

  /* ---- Drag-OUT temp-staging lane ---------------------------------
   *
   * A host-side GtkDragSource was built for this and MEASURED not to work: WebKitGTK starts a
   * page-initiated drag inside the web process, so a controller on the content widget never
   * sees the gesture (its `prepare` never fired once). The page's OWN drag does reach the
   * desktop through `text/uri-list`, but a same-filesystem desktop drop picks MOVE and would
   * relocate the user's real file. The way through: hand the OS a URI that is NOT the
   * user's file. This lane COPIES each named path into a per-drag temp directory, and the
   * SPA points `text/uri-list` there; a MOVE then relocates only the disposable copy.
   *
   * Copy, not hardlink: an app that saves in place (truncate, same inode) would silently
   * rewrite a hardlink on a later save; and a drag-out is a
   * snapshot, not a live alias. Directories and cross-filesystem sources copy the same way
   * (directories cannot be hardlinked at all). The temp entry must OUTLIVE an async,
   * possibly out-of-process receiver, so its lifecycle is a reaper (linux_reap_drag_stage,
   * run at startup via platform_drag_stage_dir and before each stage), never delete-on-dragend.
   */
  namespace
  {
    namespace dragfs = std::filesystem;

    // Age past which a leftover per-drag temp dir is reaped. Generous -- a drop's receiver may
    // be async and out of our process, so the entry must outlive the whole gesture -- yet
    // bounded so /tmp does not accrete across sessions.
    constexpr auto kDragStageMaxAge = std::chrono::hours(1);
    constexpr const char *kDragStagePrefix = "lavista-dragout-";

    // Base directory for per-drag staging: $XDG_RUNTIME_DIR when usable (user-private, on
    // tmpfs), else /tmp. Never the workspace filesystem -- the whole point is a path that is
    // NOT the user's file.
    dragfs::path linux_drag_stage_base()
    {
      if (const char *xdg = std::getenv("XDG_RUNTIME_DIR"); xdg != nullptr && xdg[0] == '/')
      {
        std::error_code ec;
        const dragfs::path p(xdg);
        if (dragfs::is_directory(p, ec) && !ec)
        {
          return p;
        }
      }
      return dragfs::path("/tmp");
    }

    // Sweep per-drag temp dirs older than kDragStageMaxAge. Best-effort: any error on one entry
    // is skipped so a single unreadable dir cannot wedge staging or startup.
    void linux_reap_drag_stage(const dragfs::path &base)
    {
      std::error_code ec;
      dragfs::directory_iterator it(base, ec), end;
      if (ec)
      {
        return;
      }
      const auto now = dragfs::file_time_type::clock::now();
      for (; it != end; it.increment(ec))
      {
        if (ec)
        {
          return;
        }
        const dragfs::path entry = it->path();
        if (entry.filename().string().rfind(kDragStagePrefix, 0) != 0)
        {
          continue;
        }
        std::error_code age_ec;
        const auto mtime = dragfs::last_write_time(entry, age_ec);
        if (age_ec || now - mtime < kDragStageMaxAge)
        {
          continue;
        }
        std::error_code rm_ec;
        (void) dragfs::remove_all(entry, rm_ec);
      }
    }
  } // namespace

  auto platform_drag_stage_dir() -> Result<String>
  {
    const dragfs::path base = linux_drag_stage_base();
    linux_reap_drag_stage(base); // startup sweep of a previous session's stale temp dirs
    const std::string s = base.string();
    return String(s.c_str(), s.size());
  }

  /* Payload: `nonce\n<abs path>\n<abs path>...`. The nonce is the SPA-supplied per-drag
   * directory key: the SPA names the same file:// URIs synchronously in dragstart (there is
   * no synchronous JS->host bridge on WebKitGTK to return them), then fires this to populate
   * `<base>/lavista-dragout-<nonce>/<i>/<basename>` before the human completes the drop. Each
   * item is built in an `<i>.tmp` sibling and renamed to `<i>` so the URI target only ever
   * appears complete. Returns the staged absolute paths (newline-separated). */
  auto platform_stage_file_drag(Window, StringView payload) -> Result<String>
  {
    const std::string_view whole(payload.data(), payload.size());
    const size_t first_nl = whole.find('\n');
    if (first_nl == std::string_view::npos)
    {
      return fail(Status::InvalidArgument, "stage_file_drag: payload missing the nonce/paths separator");
    }
    const std::string_view nonce = whole.substr(0, first_nl);
    // A nonce that could escape the base dir is a hard error, not something to sanitize around.
    static constexpr const char *kNonceAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    if (nonce.empty() || nonce.size() > 64 ||
        nonce.find_first_not_of(kNonceAlphabet) != std::string_view::npos)
    {
      return fail(Status::InvalidArgument, "stage_file_drag: nonce must be non-empty [A-Za-z0-9], at most 64 chars");
    }

    const dragfs::path base = linux_drag_stage_base();
    linux_reap_drag_stage(base); // per-drag sweep (in addition to the startup sweep)
    const dragfs::path drag_dir = base / (std::string(kDragStagePrefix) + std::string(nonce));

    std::string staged; // newline-joined staged absolute paths (this op's return)
    size_t index = 0;
    size_t cursor = first_nl + 1;
    while (cursor <= whole.size())
    {
      size_t nl = whole.find('\n', cursor);
      if (nl == std::string_view::npos)
      {
        nl = whole.size();
      }
      std::string_view line = whole.substr(cursor, nl - cursor);
      cursor = nl + 1;
      if (!line.empty() && line.back() == '\r')
      {
        line.remove_suffix(1);
      }
      const size_t this_index = index++;
      if (line.empty())
      {
        continue;
      }

      const std::string line_str(line.data(), line.size());
      const dragfs::path src(line_str);
      std::error_code ec;
      if (!dragfs::exists(src, ec) || ec)
      {
        continue; // index already advanced so the SPA's per-item URIs stay aligned
      }
      const std::string basename = src.filename().string();
      if (basename.empty() || basename == "." || basename == "..")
      {
        continue;
      }

      const dragfs::path final_slot = drag_dir / std::to_string(this_index);
      const dragfs::path tmp_slot = drag_dir / (std::to_string(this_index) + ".tmp");
      (void) dragfs::remove_all(tmp_slot, ec);
      dragfs::create_directories(tmp_slot, ec);
      if (ec)
      {
        continue;
      }
      // Recursive so a directory arrives with its contents; copy_symlinks so an internal
      // symlink cannot send the recursion into a cycle; overwrite so a re-stage is idempotent.
      dragfs::copy(src, tmp_slot / basename,
                   dragfs::copy_options::recursive | dragfs::copy_options::copy_symlinks |
                       dragfs::copy_options::overwrite_existing,
                   ec);
      if (ec)
      {
        (void) dragfs::remove_all(tmp_slot, ec);
        continue;
      }
      (void) dragfs::remove_all(final_slot, ec); // idempotent re-stage under the same nonce/index
      dragfs::rename(tmp_slot, final_slot, ec);
      if (ec)
      {
        (void) dragfs::remove_all(tmp_slot, ec);
        continue;
      }

      const std::string staged_path = (final_slot / basename).string();
      if (!staged.empty())
      {
        staged += '\n';
      }
      staged += staged_path;
    }

    if (staged.empty())
    {
      std::error_code ec;
      (void) dragfs::remove_all(drag_dir, ec);
      return fail(Status::NotFound, "stage_file_drag: no named path could be staged (none existed or all copies failed)");
    }
    return String(staged.c_str(), staged.size());
  }

  /* Fails -- but NOT for darwin's reason, and the difference matters.
   *
   * `begin_file_drag` exists for win64, where the host must take the whole gesture over
   * through OLE because WebView2 gives the page no way to attach CF_HDROP. darwin declines
   * it because it does not need it: its staged-pasteboard lane already carries folders and
   * multi-selections. linux declines it because NO host lane works here at all -- a
   * GtkDragSource never receives the page's drag. Same return value, opposite meanings,
   * and calling them equivalent would suggest linux drag-out is solved when it is open.
   *
   * Failing is still what tells the SPA to leave the page drag alone. */
  auto platform_begin_file_drag(Window, StringView) -> Result<void>
  {
    return fail(Status::Unsupported, "linux has no host drag-source lane (see platform_stage_file_drag)");
  }

  auto platform_write_clipboard_text(Window window, StringView utf8) -> Result<void>
  {
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    GdkDisplay *const display = gtk_widget_get_display(GTK_WIDGET(window_ptr(window)->platform.gtk_window));
    GdkClipboard *const clipboard = display != nullptr ? gdk_display_get_clipboard(display) : nullptr;
    if (clipboard == nullptr)
    {
      return fail(Status::InvalidState, "System clipboard is unavailable");
    }

    const std::string text(utf8.data(), utf8.size());
    gdk_clipboard_set_text(clipboard, text.c_str());
    return {};
  }

  auto platform_read_clipboard_text(Window window, String &out_utf8) -> Result<void>
  {
    out_utf8.clear();
    if (!is_open(window) || window_ptr(window)->platform.gtk_window == nullptr)
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    if (linux_clipboard_read_depth >= LINUX_CLIPBOARD_MAX_READ_DEPTH)
    {
      return fail(Status::LimitExceeded, "Too many clipboard reads are nested; refusing to recurse further");
    }

    GdkDisplay *const display = gtk_widget_get_display(GTK_WIDGET(window_ptr(window)->platform.gtk_window));
    GdkClipboard *const clipboard = display != nullptr ? gdk_display_get_clipboard(display) : nullptr;
    if (clipboard == nullptr)
    {
      return fail(Status::InvalidState, "System clipboard is unavailable");
    }

    auto *const read = new LinuxClipboardRead;
    read->loop = g_main_loop_new(nullptr, FALSE);
    read->cancellable = g_cancellable_new();
    ++linux_clipboard_read_depth;
    gdk_clipboard_read_text_async(clipboard, read->cancellable, linux_clipboard_read_done, read);
    const guint timeout_id = g_timeout_add(500, linux_clipboard_read_timeout, read);
    g_main_loop_run(read->loop);
    --linux_clipboard_read_depth;

    if (g_main_context_find_source_by_id(nullptr, timeout_id) != nullptr)
    {
      g_source_remove(timeout_id);
    }
    if (!read->completed)
    {
      // The callback may still arrive after cancellation; it owns cleanup once
      // marked abandoned, so the synchronous bridge can return without a UAF.
      read->abandoned = true;
      return fail(Status::Timeout, "Clipboard read timed out");
    }
    if (read->error != nullptr)
    {
      const std::string message = read->error->message != nullptr ? read->error->message : "unknown error";
      linux_clipboard_read_free(read);
      return fail(Status::Failed, "Clipboard read failed: {}", message);
    }

    if (read->text != nullptr)
    {
      out_utf8.assign(read->text);
    }
    linux_clipboard_read_free(read);
    return {};
  }

  // ---- Popup (auxiliary window) hosting --------------------------------------------
  //
  // The Linux peer of win64's open_webview2_popup machinery: a frameless GtkWindow
  // holding a vertical box -- host-drawn LaVista title bar strip (a lib webview, like the
  // main window's) on top, the related WebKit content view below.

  // Timeout that force-destroys a popup if the page never answers a native close
  // request (e.g. a hung renderer). Matches win64's POPUP_CLOSE_FALLBACK_TIMEOUT_MS.
  static constexpr guint LINUX_POPUP_CLOSE_FALLBACK_TIMEOUT_MS = 700;

  // A state pointer is only dereferenced while its popup is still registered; the
  // registry check is the GTK peer of win64's GWLP_USERDATA == state comparisons.
  static auto linux_popup_state_alive(LinuxPopupState *state) -> bool
  {
    return state != nullptr &&
           std::find(g_linux_popups.begin(), g_linux_popups.end(), state) != g_linux_popups.end();
  }

  // Quiesce and destroy the popup's host title-bar webview (bindings unbound, native
  // callbacks severed, widget lifted out of the box, temp HTML removed). Safe to call
  // twice; the GtkWindow "destroy" handler runs it as a fallback for teardown paths
  // that bypassed the ordered close.
  static auto linux_popup_teardown_titlebar(LinuxPopupState *state) -> void
  {
    if (state == nullptr)
    {
      return;
    }
    if (state->titlebar_idle_id != 0)
    {
      g_source_remove(state->titlebar_idle_id);
      state->titlebar_idle_id = 0;
    }
    if (state->titlebar_webview != nullptr)
    {
      static constexpr const char *POPUP_BINDINGS[] = {
          "LaVista_Minimize", "LaVista_Maximize", "LaVista_QueryMaximized", "LaVista_Close", "startWindowDrag"};
      for (const char *const name : POPUP_BINDINGS)
      {
        (void) webview_unbind(state->titlebar_webview, name);
      }
      /* Same dangling-closure defect as every lib-created engine (see
       * linux_sever_webview_native_callbacks); no Window_T backs a popup, so only the
       * engine-side severing applies. */
      linux_sever_webview_native_callbacks(state->titlebar_webview, {});
      GtkWidget *const tb_widget = static_cast<GtkWidget *>(
          webview_get_native_handle(state->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
      if (tb_widget != nullptr && state->content_box != nullptr &&
          gtk_widget_get_parent(tb_widget) == state->content_box)
      {
        gtk_box_remove(GTK_BOX(state->content_box), tb_widget);
      }
      (void) webview_destroy(state->titlebar_webview);
      state->titlebar_webview = nullptr;
    }
    if (state->titlebar_placeholder != nullptr)
    {
      gtk_window_destroy(state->titlebar_placeholder);
      state->titlebar_placeholder = nullptr;
    }
    if (!state->titlebar_temp_html.empty())
    {
      std::error_code ec;
      filesystem::fs::remove(state->titlebar_temp_html, ec);
      state->titlebar_temp_html = filesystem::Path{};
    }
  }

  // Destroy the popup's native window after quiescing its title bar. The GtkWindow
  // "destroy" handler releases the LinuxPopupState itself.
  static auto linux_popup_destroy(LinuxPopupState *state) -> void
  {
    if (!linux_popup_state_alive(state))
    {
      return;
    }
    linux_popup_teardown_titlebar(state);
    if (state->popup_window != nullptr)
    {
      GtkWindow *const win = state->popup_window;
      gtk_window_destroy(win); // the "destroy" handler unregisters + frees the state
    }
  }

  // Route a native close (titlebar button / Alt+F4 / WM close) through the page so the
  // popup runs its pagehide/unload lifecycle, exactly as when the page closes itself
  // with window.close() (the win64 WM_CLOSE idiom). webkit_web_view_try_close raises `close` once the page allows it;
  // the fallback timer force-destroys a popup whose renderer never answers.
  static auto linux_popup_request_close(LinuxPopupState *state) -> void
  {
    if (!linux_popup_state_alive(state))
    {
      return;
    }
    if (state->close_requested)
    {
      linux_popup_destroy(state);
      return;
    }
    state->close_requested = true;
    if (state->content_webview != nullptr && WEBKIT_IS_WEB_VIEW(state->content_webview))
    {
      webkit_web_view_try_close(WEBKIT_WEB_VIEW(state->content_webview));
      state->close_fallback_timer_id = g_timeout_add(
          LINUX_POPUP_CLOSE_FALLBACK_TIMEOUT_MS,
          +[](gpointer user_data) -> gboolean {
            auto *const st = static_cast<LinuxPopupState *>(user_data);
            if (linux_popup_state_alive(st))
            {
              st->close_fallback_timer_id = 0;
              linux_popup_destroy(st);
            }
            return G_SOURCE_REMOVE;
          },
          state);
      return;
    }
    linux_popup_destroy(state);
  }

  // Mirror platform_start_window_drag for a popup GtkWindow: hand the gesture to the
  // WM through the toplevel move protocol (works on X11 and Wayland).
  static auto linux_popup_begin_drag(GtkWindow *window) -> void
  {
    if (window == nullptr)
    {
      return;
    }
    GdkSurface *const surface = gtk_native_get_surface(GTK_NATIVE(window));
    GdkDisplay *const display = gtk_widget_get_display(GTK_WIDGET(window));
    GdkSeat *const seat = display != nullptr ? gdk_display_get_default_seat(display) : nullptr;
    GdkDevice *const pointer = seat != nullptr ? gdk_seat_get_pointer(seat) : nullptr;
    double px = 0.0;
    double py = 0.0;
    if (surface != nullptr && pointer != nullptr && GDK_IS_TOPLEVEL(surface))
    {
      gdk_surface_get_device_position(surface, pointer, &px, &py, nullptr);
      gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), pointer, 1, px, py, GDK_CURRENT_TIME);
    }
  }

  // Sets the centred text of a popup's host title bar and the native title (taskbar /
  // alt-tab). Assigned via textContent so the title can't inject markup (mirrors
  // win64's set_popup_titlebar_title).
  static auto linux_popup_set_titlebar_title(LinuxPopupState *state, const char *title) -> void
  {
    if (state == nullptr)
    {
      return;
    }
    if (state->popup_window != nullptr && title != nullptr)
    {
      gtk_window_set_title(state->popup_window, title);
    }
    if (state->titlebar_webview == nullptr)
    {
      return;
    }
    const String esc = linux_json_escape(String(title != nullptr ? title : ""));
    String js = String("(function(){var t=document.querySelector('.lavista-tb-title');if(!t)return;t.textContent=");
    js += esc;
    js += ";})();";
    (void) webview_eval(state->titlebar_webview, js.c_str());
  }

  // The popup's document called (or accepted) window.close().
  static auto on_webkit_popup_close(WebKitWebView *, gpointer user_data) -> void
  {
    auto *const state = static_cast<LinuxPopupState *>(user_data);
    if (!linux_popup_state_alive(state))
    {
      return;
    }
    if (state->close_fallback_timer_id != 0)
    {
      g_source_remove(state->close_fallback_timer_id);
      state->close_fallback_timer_id = 0;
    }
    linux_popup_destroy(state);
  }

  // WebKitGTK asks the embedder to show the popup once its content is ready, rather
  // than showing it itself. Without this the window exists but never appears. The
  // window.open feature-string size also lands here (the win64 WindowFeatures peer):
  // the strip is host chrome, so the requested content size sits below it.
  static auto on_webkit_popup_ready(WebKitWebView *webview, gpointer user_data) -> void
  {
    auto *const state = static_cast<LinuxPopupState *>(user_data);
    if (!linux_popup_state_alive(state) || state->popup_window == nullptr)
    {
      return;
    }
    WebKitWindowProperties *const props = webkit_web_view_get_window_properties(webview);
    if (props != nullptr)
    {
      GdkRectangle geometry{};
      webkit_window_properties_get_geometry(props, &geometry);
      if (geometry.width > 0 && geometry.height > 0)
      {
        gtk_window_set_default_size(state->popup_window, geometry.width,
                                    geometry.height + LINUX_POPUP_TITLEBAR_HEIGHT_PX);
      }
    }
    gtk_window_present(state->popup_window);
  }

  // Creates the host-drawn title bar on a popup: a lib webview (like the main window's
  // title bar) showing the same HTML minus the hamburger, with min/max/close/drag
  // bindings targeting the popup GtkWindow. Runs from an idle source, never inside the
  // WebKit `create` handler: webview_create spins up a second engine and must not
  // re-enter WebKit from one of its own signal callbacks (the GTK analogue of win64's
  // WM_LAVISTA_POPUP_INIT_TITLEBAR rule).
  static auto linux_popup_create_titlebar(LinuxPopupState *state) -> void
  {
    if (!linux_popup_state_alive(state) || state->titlebar_webview != nullptr ||
        state->popup_window == nullptr || state->content_box == nullptr)
    {
      return;
    }

    /* Stay-alive placeholder GtkWindow used only to satisfy webview_create()'s
     * GtkWindow-parent requirement -- never mapped. Same shape as
     * platform_create_titlebar_webview on the main window. */
    GtkWidget *const placeholder = gtk_window_new();
    state->titlebar_placeholder = GTK_WINDOW(placeholder);

    webview_t const tb = webview_create(0, placeholder);
    if (tb == nullptr)
    {
      gtk_window_destroy(GTK_WINDOW(placeholder));
      state->titlebar_placeholder = nullptr;
      return;
    }
    state->titlebar_webview = tb;

    GtkWidget *const tb_widget =
        static_cast<GtkWidget *>(webview_get_native_handle(tb, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (tb_widget == nullptr)
    {
      (void) webview_destroy(tb);
      state->titlebar_webview = nullptr;
      gtk_window_destroy(GTK_WINDOW(placeholder));
      state->titlebar_placeholder = nullptr;
      return;
    }
    linux_apply_native_app_webview_settings(tb_widget);

    /* Reparent the widget from the placeholder into the popup's box, above the content. */
    g_object_ref(tb_widget);
    gtk_window_set_child(GTK_WINDOW(placeholder), nullptr);
    gtk_widget_set_hexpand(tb_widget, TRUE);
    gtk_widget_set_vexpand(tb_widget, FALSE);
    gtk_widget_set_size_request(tb_widget, -1, LINUX_POPUP_TITLEBAR_HEIGHT_PX);
    gtk_box_prepend(GTK_BOX(state->content_box), tb_widget);
    g_object_unref(tb_widget);

    (void) webview_bind(
        tb, "LaVista_Minimize",
        +[](const char *id, const char *, void *arg) {
          auto *const st = static_cast<LinuxPopupState *>(arg);
          if (!linux_popup_state_alive(st))
          {
            return;
          }
          if (st->popup_window != nullptr)
          {
            gtk_window_minimize(st->popup_window);
          }
          if (st->titlebar_webview != nullptr && id != nullptr)
          {
            (void) webview_return(st->titlebar_webview, id, 0, "null");
          }
        },
        state);
    (void) webview_bind(
        tb, "LaVista_Maximize",
        +[](const char *id, const char *, void *arg) {
          auto *const st = static_cast<LinuxPopupState *>(arg);
          if (!linux_popup_state_alive(st))
          {
            return;
          }
          if (st->popup_window != nullptr)
          {
            if (gtk_window_is_maximized(st->popup_window))
            {
              gtk_window_unmaximize(st->popup_window);
            }
            else
            {
              gtk_window_maximize(st->popup_window);
            }
          }
          if (st->titlebar_webview != nullptr && id != nullptr)
          {
            (void) webview_return(st->titlebar_webview, id, 0, "null");
          }
        },
        state);
    (void) webview_bind(
        tb, "LaVista_QueryMaximized",
        +[](const char *id, const char *, void *arg) {
          auto *const st = static_cast<LinuxPopupState *>(arg);
          if (!linux_popup_state_alive(st))
          {
            return;
          }
          const bool maxd = st->popup_window != nullptr && gtk_window_is_maximized(st->popup_window);
          if (st->titlebar_webview != nullptr && id != nullptr)
          {
            (void) webview_return(st->titlebar_webview, id, 0, maxd ? "true" : "false");
          }
        },
        state);
    (void) webview_bind(
        tb, "LaVista_Close",
        +[](const char *id, const char *, void *arg) {
          auto *const st = static_cast<LinuxPopupState *>(arg);
          if (!linux_popup_state_alive(st))
          {
            return;
          }
          if (st->titlebar_webview != nullptr && id != nullptr)
          {
            (void) webview_return(st->titlebar_webview, id, 0, "null");
          }
          // Defer: never tear the titlebar engine down from its own binding stack.
          (void) g_idle_add(
              +[](gpointer user_data) -> gboolean {
                auto *const s = static_cast<LinuxPopupState *>(user_data);
                if (linux_popup_state_alive(s))
                {
                  linux_popup_request_close(s);
                }
                return G_SOURCE_REMOVE;
              },
              st);
        },
        state);
    (void) webview_bind(
        tb, "startWindowDrag",
        +[](const char *id, const char *, void *arg) {
          auto *const st = static_cast<LinuxPopupState *>(arg);
          if (!linux_popup_state_alive(st))
          {
            return;
          }
          if (st->popup_window != nullptr)
          {
            linux_popup_begin_drag(st->popup_window);
          }
          if (st->titlebar_webview != nullptr && id != nullptr)
          {
            (void) webview_return(st->titlebar_webview, id, 0, "null");
          }
        },
        state);

    // No hamburger (popups have no application menu); inline the current theme colours
    // so the bar paints correctly on first frame; empty title -- it arrives via the
    // content view's notify::title.
    auto html_res =
        build_default_titlebar_html(TitlebarLook{.theme = g_popup_titlebar_theme,
                                                   .menu_button = false,
                                                   .background = g_popup_titlebar_bg,
                                                   .text = g_popup_titlebar_fg,
                                                   .border = g_popup_titlebar_border},
                                      g_popup_titlebar_icon_path);
    if (html_res.is_ok())
    {
      // Wrap the fragment in a minimal full document (margin:0 so the bar fills the
      // strip) -- same shell wrap_titlebar_html_body applies for the main window.
      String doc = String("<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
                          "<style>html,body{margin:0;padding:0;width:100%;height:100%;overflow:hidden;}"
                          "</style></head><body>") +
                   std::move(html_res).unwrap() + "</body></html>";
      // window==nullptr: popups aren't Window_T, so the temp path is captured in the
      // popup state and deleted at teardown (Window_T::temp_files can't track it).
      (void) load_inline_html_into_webview({}, tb, doc, &state->titlebar_temp_html);
    }

    // Whole-bar drag region: same mousedown-installer shape the main window builds in
    // configure_movable_drag_strip, hardcoded to the full region {0,0..100,100} since a
    // popup bar is entirely draggable (the button exclusion selector comes free). Keep
    // in sync with the win64 popup DRAG_JS if that changes. init covers the load; eval
    // covers the already-navigated page -- idempotent.
    static constexpr char DRAG_JS[] =
        "(function(){"
        "window.__lavistaDragStrip={sx:0,sy:0,ex:100,ey:100,spx:-1,spy:-1,epx:-1,epy:-1};"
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
    (void) webview_init(tb, DRAG_JS);
    (void) webview_eval(tb, DRAG_JS);

    // Seed the current document title in case the page set it before the bar
    // existed; later changes arrive via notify::title.
    if (state->content_webview != nullptr && WEBKIT_IS_WEB_VIEW(state->content_webview))
    {
      linux_popup_set_titlebar_title(state, webkit_web_view_get_title(WEBKIT_WEB_VIEW(state->content_webview)));
    }
  }

  /* Host a blank popup in a real top-level window.
   *
   * The "related view" relationship is load-bearing and not merely a
   * convenience: the new view must share the opener's web process for
   * `window.opener` to survive, which is what lets the opener script its
   * popups. It is the exact peer of passing WebKit's supplied
   * WKWebViewConfiguration through on darwin. */
  static auto linux_open_blank_popup(WebKitWebView *parent, Window opener) -> GtkWidget *
  {
    if (parent == nullptr)
    {
      return nullptr;
    }
    // WebKitGTK 6.0 (the GTK4 API) REMOVED webkit_web_view_new_with_related_view,
    // the webkit2gtk-4.x convenience constructor. The relationship survives as the
    // construct-only "related-view" property, so it must be set through g_object_new
    // -- it cannot be assigned after the view exists.
    GtkWidget *const child =
        GTK_WIDGET(g_object_new(WEBKIT_TYPE_WEB_VIEW, "related-view", parent, nullptr));
    if (child == nullptr)
    {
      return nullptr;
    }

    GtkWidget *const popup = gtk_window_new();
    if (popup == nullptr)
    {
      return nullptr;
    }

    auto *const state = new LinuxPopupState;
    state->popup_window = GTK_WINDOW(popup);
    state->content_webview = child;
    state->parent_window = opener;
    g_linux_popups.push_back(state); // removed in the "destroy" handler

    // Default content size 1024x768 (feature-string sizes land in ready-to-show); the
    // title-bar strip is host chrome above the content, so the window carries both.
    gtk_window_set_default_size(GTK_WINDOW(popup), 1024, 768 + LINUX_POPUP_TITLEBAR_HEIGHT_PX);
    // Host-drawn chrome: no WM decorations -- the LaVista title bar prepended above the
    // content is the window's caption, exactly like the main window and win64 popups.
    gtk_window_set_decorated(GTK_WINDOW(popup), FALSE);

    /* Same two-webview vertical layout as the main window: title bar strip (fixed
     * height) on top, content expanding below. */
    GtkWidget *const box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_vexpand(box, TRUE);
    gtk_window_set_child(GTK_WINDOW(popup), box);
    state->content_box = box;

    gtk_widget_set_hexpand(child, TRUE);
    gtk_widget_set_vexpand(child, TRUE);
    gtk_box_append(GTK_BOX(box), child);

    /* The same native-app pass as every LaVista webview: background colour, zoom lock,
     * and -- critically -- the decide-policy navigation allow-list, without which an
     * uncancelled external file drop would navigate the popup off its page. */
    linux_apply_native_app_webview_settings(child);

    /* And the host-owned external drop itself, so a file dropped on a popup
     * lands in THAT window instead of being inert -- the peer of win64 installing its WebMessage drop
     * capture from apply_webview2_native_app_settings on popup content views. */
    linux_install_external_drop_target(child);

    /* Native-app signal handlers, mirroring the main window's content view:
     * context-menu suppressed (only the SPA's own HTML menu shows), and the
     * beforeunload prompt auto-confirmed -- webkit_web_view_try_close (native close
     * path below) triggers exactly that dialog type. */
    g_signal_connect(WEBKIT_WEB_VIEW(child), "context-menu",
                     G_CALLBACK(+[](WebKitWebView *, WebKitContextMenu *, WebKitHitTestResult *, gpointer) -> gboolean {
                       return TRUE; // handled -> default context menu suppressed
                     }),
                     nullptr);
    g_signal_connect(WEBKIT_WEB_VIEW(child), "script-dialog",
                     G_CALLBACK(+[](WebKitWebView *, WebKitScriptDialog *dialog, gpointer) -> gboolean {
                       if (webkit_script_dialog_get_dialog_type(dialog) ==
                           WEBKIT_SCRIPT_DIALOG_BEFORE_UNLOAD_CONFIRM)
                       {
                         webkit_script_dialog_confirm_set_confirmed(dialog, TRUE);
                         return TRUE; // close without prompting
                       }
                       return FALSE; // alert/confirm/prompt use the default handler
                     }),
                     nullptr);

    /* URI-scheme requests from the popup document (aux windows clone stylesheets that
     * reference the SPA bundle origin) resolve through the opener's window state;
     * cleared if the opener dies first (linux_detach_popups_from_window). */
    if (is_open(opener))
    {
      g_object_set_data(G_OBJECT(child), LAVISTA_WINDOW_STATE_KEY, window_to_argument(opener));
    }

    g_signal_connect(WEBKIT_WEB_VIEW(child), "ready-to-show", G_CALLBACK(on_webkit_popup_ready), state);
    g_signal_connect(WEBKIT_WEB_VIEW(child), "close", G_CALLBACK(on_webkit_popup_close), state);
    g_signal_connect(WEBKIT_WEB_VIEW(child), "notify::title",
                     G_CALLBACK(+[](GObject *object, GParamSpec *, gpointer user_data) {
                       auto *const st = static_cast<LinuxPopupState *>(user_data);
                       if (!linux_popup_state_alive(st))
                       {
                         return;
                       }
                       linux_popup_set_titlebar_title(st, webkit_web_view_get_title(WEBKIT_WEB_VIEW(object)));
                     }),
                     state);

    // Native close (Alt+F4 / WM close button / xkill-adjacent politeness): route
    // through the page (see linux_popup_request_close). Deferring the destroy also
    // gives popups the same page-first close order as the main window.
    g_signal_connect(GTK_WINDOW(popup), "close-request",
                     G_CALLBACK(+[](GtkWindow *, gpointer user_data) -> gboolean {
                       auto *const st = static_cast<LinuxPopupState *>(user_data);
                       if (!linux_popup_state_alive(st))
                       {
                         return FALSE;
                       }
                       linux_popup_request_close(st);
                       return TRUE; // deferred: the page's unload lifecycle runs first
                     }),
                     state);

    // Native maximize/restore (WM keybinding, edge snap) doesn't click the HTML
    // maximize button, so refresh the max/restore glyph on those transitions (the
    // win64 WM_SIZE idiom).
    g_signal_connect(GTK_WINDOW(popup), "notify::maximized",
                     G_CALLBACK(+[](GObject *, GParamSpec *, gpointer user_data) {
                       auto *const st = static_cast<LinuxPopupState *>(user_data);
                       if (linux_popup_state_alive(st) && st->titlebar_webview != nullptr)
                       {
                         (void) webview_eval(st->titlebar_webview,
                                             "if(window.lavistaSyncMaxIcon)window.lavistaSyncMaxIcon();");
                       }
                     }),
                     state);

    // Final cleanup. GTK frees the box and the content view with the window; the
    // title-bar engine is quiesced here too when a teardown path bypassed the ordered
    // close (best effort, the win64 WM_DESTROY idiom).
    g_signal_connect(GTK_WINDOW(popup), "destroy", G_CALLBACK(+[](GtkWidget *, gpointer user_data) {
                       auto *const st = static_cast<LinuxPopupState *>(user_data);
                       if (st == nullptr)
                       {
                         return;
                       }
                       if (st->content_webview != nullptr)
                       {
                         g_object_set_data(G_OBJECT(st->content_webview), LAVISTA_WINDOW_STATE_KEY, nullptr);
                       }
                       st->content_box = nullptr; // freed with the window; teardown must not touch it
                       st->content_webview = nullptr;
                       st->popup_window = nullptr;
                       if (st->close_fallback_timer_id != 0)
                       {
                         g_source_remove(st->close_fallback_timer_id);
                         st->close_fallback_timer_id = 0;
                       }
                       linux_popup_teardown_titlebar(st); // no-op if the close path already ran it
                       g_linux_popups.erase(std::remove(g_linux_popups.begin(), g_linux_popups.end(), st),
                                            g_linux_popups.end());
                       delete st;
                     }),
                     state);

    // Build the host title bar from an idle source -- after the `create` handler (and
    // WebKit's machinery around it) has fully unwound. See linux_popup_create_titlebar.
    state->titlebar_idle_id = g_idle_add(
        +[](gpointer user_data) -> gboolean {
          auto *const st = static_cast<LinuxPopupState *>(user_data);
          if (linux_popup_state_alive(st))
          {
            st->titlebar_idle_id = 0;
            linux_popup_create_titlebar(st);
          }
          return G_SOURCE_REMOVE;
        },
        state);

    return child;
  }

  // WebKitGTK "create" fires for window.open()/target=_blank. It is this platform's
  // new-window engine hook, and it defers to the one shared decision (nav_policy::decide,
  // NavKind::NewWindow): blank opens (the SPA's
  // window.open('about:blank')) get a real native
  // window; web/mail links go to the OS default handler; everything else is forwarded to
  // the SPA as a `lavista-open-uri` event for the page to handle.
  // Only a bare, unparented popup webview is ever refused.
  static auto on_webkit_create(WebKitWebView *parent, WebKitNavigationAction *navigation_action, gpointer user_data)
      -> GtkWidget *
  {
    Window window = window_from_argument(user_data);
    WebKitURIRequest *const request = webkit_navigation_action_get_request(navigation_action);
    const char *const uri = request != nullptr ? webkit_uri_request_get_uri(request) : nullptr;

    const String origin = platform_spa_origin_prefix();
    const nav_policy::Context ctx{std::string_view(origin.c_str(), origin.size())};
    const std::string_view url_view = uri != nullptr ? std::string_view(uri) : std::string_view();
    switch (nav_policy::decide(ctx, nav_policy::NavKind::NewWindow, url_view))
    {
    case nav_policy::Verdict::OpenNativePopup:
      // A nullptr return here would make window.open() answer null.
      return linux_open_blank_popup(parent, window);
    case nav_policy::Verdict::OpenOsBrowser:
      (void) g_app_info_launch_default_for_uri(uri, nullptr, nullptr); // best-effort, like ShellExecute
      break;
    case nav_policy::Verdict::DispatchOpenUri:
      if (uri != nullptr && is_open(window) && window_ptr(window)->webview != nullptr)
      {
        // Forward to the page via a CustomEvent (URI percent-encoded so the
        // decodeURIComponent on the SPA side reconstructs it), matching the other platforms.
        gchar *const encoded = g_uri_escape_string(uri, nullptr, FALSE);
        if (encoded != nullptr)
        {
          std::string js =
              "try{window.dispatchEvent(new CustomEvent('lavista-open-uri',{detail:decodeURIComponent('";
          js += encoded;
          js += "')}));}catch(e){}";
          (void) webview_eval(window_ptr(window)->webview, js.c_str());
          g_free(encoded);
        }
      }
      break;
    default:
      break;
    }
    return nullptr; // never create a popup webview
  }

  auto platform_install_new_window_handler(Window window) -> void
  {
    if (!is_open(window) || window_ptr(window)->webview == nullptr)
    {
      return;
    }
    GtkWidget *const content_widget = static_cast<GtkWidget *>(
        webview_get_native_handle(window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (content_widget == nullptr)
    {
      return;
    }
    g_signal_connect(WEBKIT_WEB_VIEW(content_widget), "create", G_CALLBACK(on_webkit_create), window_to_argument(window));
  }

  // WebKitGTK engine version (e.g. "2.44.1"), for the host bootstrap's renderer.engineVersion
  // — the Linux peer of the win64 WebView2 runtime-version query. Static: the webkit_get_*_version
  // accessors are compile/runtime library facts and need no webview instance.
  auto platform_webview_runtime_version() -> String
  {
    String out;
    out.assign((std::to_string(webkit_get_major_version()) + "." + std::to_string(webkit_get_minor_version()) +
                "." + std::to_string(webkit_get_micro_version()))
                   .c_str());
    return out;
  }

  // The SPA's stable origin: the registered secure app scheme (with "//"), so the shared
  // navigation policy prefix-matches every "lavista-app://bundle/..." URL.
  auto platform_spa_origin_prefix() -> String
  {
    return String(SPA_APP_SCHEME) + "://";
  }
} // namespace lavista::_internal
#endif
