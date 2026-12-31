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

#include <map> // S5 fullscreen saved-state (TU-local, keyed by HWND)
#include <windows.h>
#include <windowsx.h>

#include <uxtheme.h> // MARGINS (used by DwmExtendFrameIntoClientArea below)
#include <dwmapi.h>

#include <chrono>
#include <cstring>
#include <mutex>  // guards the pending native drag-out payload
#include <string> // std::wstring (CF_HDROP path list)

#include <objbase.h>
#include <ole2.h>      // DoDragDrop / OleInitialize (native drag-out source)
#include <shellapi.h>  // ShellExecuteW / SHFileOperationW (shell-integration op family)
#include <shlobj.h>    // DROPFILES, CFSTR_PREFERREDDROPEFFECT, SHCreateStdEnumFmtEtc

#if defined(__clang__)
#  ifndef interface
#    define interface struct
#  endif
#endif

#include <WebView2.h>

#define WEBVIEW_HEADER
#include <webview/webview.h>
#undef WEBVIEW_HEADER

#include <utility>

module lavista.internal;

AU_PROFILE(trusted, "the Windows API and COM have raw handles, and call back on the main thread");

namespace lavista::_internal
{
  namespace
  {
    /* put_Bounds on top of MoveWindow double-applies layout and caused a visible gap; only MoveWindow the child
     * HWNDs. After moving, tell WebView2 the parent (re)positioned so hit-testing and drags match the widget. */
    static auto win64_notify_webview_parent_moved(webview_t w) -> void
    {
      if (w == nullptr)
      {
        return;
      }
      void *const raw = webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
      if (raw == nullptr)
      {
        return;
      }
      auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
      (void) controller->NotifyParentWindowPositionChanged();
    }

    static auto win64_create_color_dib32(const u8 *rgba, int width, int height) -> HBITMAP
    {
      BITMAPINFO bmi{};
      bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bmi.bmiHeader.biWidth = width;
      bmi.bmiHeader.biHeight = -height;
      bmi.bmiHeader.biPlanes = 1;
      bmi.bmiHeader.biBitCount = 32;
      bmi.bmiHeader.biCompression = BI_RGB;
      void *bits = nullptr;
      HDC hdc = GetDC(nullptr);
      HBITMAP const hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
      ReleaseDC(nullptr, hdc);
      if (hbmp == nullptr || bits == nullptr)
      {
        return nullptr;
      }
      auto *const px = static_cast<u8 *>(bits);
      for (int y = 0; y < height; ++y)
      {
        for (int x = 0; x < width; ++x)
        {
          const u8 *const s = rgba + (static_cast<usize>(y * width + x) * 4);
          u8 *const d = px + (static_cast<usize>(y * width + x) * 4);
          d[0] = s[2];
          d[1] = s[1];
          d[2] = s[0];
          d[3] = s[3];
        }
      }
      return hbmp;
    }

    static auto win64_create_and_mask_bitmap(const u8 *rgba, int width, int height) -> HBITMAP
    {
      const int row_bytes = ((width + 31) / 32) * 4;
      Vec<u8> bits(static_cast<usize>(row_bytes * height), 0);
      for (int y = 0; y < height; ++y)
      {
        for (int x = 0; x < width; ++x)
        {
          const u8 a = rgba[static_cast<usize>((y * width + x) * 4 + 3)];
          if (a == 0)
          {
            bits[static_cast<usize>(y * row_bytes + x / 8)] |= static_cast<u8>(1 << (7 - (x % 8)));
          }
        }
      }
      return CreateBitmap(width, height, 1, 1, bits.data());
    }

    static auto win64_create_hicon_from_rgba(const u8 *rgba, int width, int height) -> HICON
    {
      HBITMAP const color = win64_create_color_dib32(rgba, width, height);
      if (color == nullptr)
      {
        return nullptr;
      }
      HBITMAP const mask = win64_create_and_mask_bitmap(rgba, width, height);
      if (mask == nullptr)
      {
        DeleteObject(color);
        return nullptr;
      }
      ICONINFO ii{};
      ii.fIcon = TRUE;
      ii.xHotspot = 0;
      ii.yHotspot = 0;
      ii.hbmMask = mask;
      ii.hbmColor = color;
      HICON const icon = CreateIconIndirect(&ii);
      DeleteObject(mask);
      DeleteObject(color);
      return icon;
    }

    // ------------------------------------------------------------------------
    // Native drag-OUT source (CF_HDROP).
    //
    // The DownloadURL route in webview_management_win64.cpp covers exactly one
    // regular file: `DownloadURL` names ONE filename and ONE url, so Chromium
    // cannot express a directory or a multi-selection on it at all. Dragging a
    // folder or two files to the desktop therefore did nothing.
    //
    // So for those drags the SPA cancels Chromium's dragstart and hands the
    // paths here instead, and the host becomes the OLE drag source itself:
    // an IDataObject carrying CF_HDROP (which the shell handles natively --
    // directories are copied with their contents, every selected item lands)
    // plus CFSTR_PREFERREDDROPEFFECT = DROPEFFECT_COPY, driven by DoDragDrop.
    //
    // COPY ONLY, deliberately, in three independent places: the preferred-effect
    // format, the `dwOKEffects` passed to DoDragDrop, and the effect reported to
    // GiveFeedback. A MOVE negotiation on this path would let a drop RELOCATE
    // the user's file out of the workspace, which is exactly the accident this
    // lane must never repeat.
    constexpr UINT WM_LAVISTA_BEGIN_FILE_DRAG = WM_APP + 0x60;

    std::mutex g_file_drag_mutex;
    Vec<std::wstring> g_pending_file_drag; // payload for the next WM_LAVISTA_BEGIN_FILE_DRAG
    bool g_file_drag_running = false;      // DoDragDrop pumps messages; do not re-enter it

    static auto win64_clone_hglobal(HGLOBAL src) -> HGLOBAL
    {
      if (src == nullptr)
      {
        return nullptr;
      }
      const SIZE_T size = GlobalSize(src);
      HGLOBAL const dst = GlobalAlloc(GHND, size);
      if (dst == nullptr)
      {
        return nullptr;
      }
      void *const s = GlobalLock(src);
      void *const d = GlobalLock(dst);
      if (s != nullptr && d != nullptr)
      {
        std::memcpy(d, s, size);
      }
      if (d != nullptr)
      {
        GlobalUnlock(dst);
      }
      if (s != nullptr)
      {
        GlobalUnlock(src);
      }
      return dst;
    }

    // DROPFILES header followed by the wide paths, each NUL-terminated and the
    // whole list terminated by one more NUL -- the CF_HDROP wire format.
    static auto win64_build_hdrop(const Vec<std::wstring> &paths) -> HGLOBAL
    {
      SIZE_T chars = 1; // the list terminator
      for (const auto &p : paths)
      {
        chars += p.size() + 1;
      }
      const SIZE_T bytes = sizeof(DROPFILES) + (chars * sizeof(wchar_t));
      HGLOBAL const h = GlobalAlloc(GHND, bytes);
      if (h == nullptr)
      {
        return nullptr;
      }
      auto *const df = static_cast<DROPFILES *>(GlobalLock(h));
      if (df == nullptr)
      {
        GlobalFree(h);
        return nullptr;
      }
      df->pFiles = sizeof(DROPFILES);
      df->pt.x = 0;
      df->pt.y = 0;
      df->fNC = FALSE;
      df->fWide = TRUE;
      auto *cursor = reinterpret_cast<wchar_t *>(reinterpret_cast<BYTE *>(df) + sizeof(DROPFILES));
      for (const auto &p : paths)
      {
        std::memcpy(cursor, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        cursor += p.size() + 1;
      }
      *cursor = L'\0';
      GlobalUnlock(h);
      return h;
    }

    static auto win64_build_dword_medium(DWORD value) -> HGLOBAL
    {
      HGLOBAL const h = GlobalAlloc(GHND, sizeof(DWORD));
      if (h == nullptr)
      {
        return nullptr;
      }
      auto *const slot = static_cast<DWORD *>(GlobalLock(h));
      if (slot == nullptr)
      {
        GlobalFree(h);
        return nullptr;
      }
      *slot = value;
      GlobalUnlock(h);
      return h;
    }

    // A plain HGLOBAL-backed IDataObject. SetData is honoured (rather than stubbed) because
    // the shell writes CFSTR_PERFORMEDDROPEFFECT / "Paste Succeeded" back into the source
    // object after a drop, and a data object that rejects those reads as a failed drop to
    // some targets.
    class FileDropDataObject : public IDataObject
    {
      struct Entry
      {
        FORMATETC fmt{};
        STGMEDIUM medium{};
      };

      LONG ref_{1};
      Vec<Entry> entries_;

      auto find(const FORMATETC &fmt) -> Entry *
      {
        for (auto &e : entries_)
        {
          if (e.fmt.cfFormat == fmt.cfFormat && e.fmt.dwAspect == fmt.dwAspect && e.fmt.lindex == fmt.lindex &&
              (e.fmt.tymed & fmt.tymed) != 0)
          {
            return &e;
          }
        }
        return nullptr;
      }

      auto store(CLIPFORMAT cf, HGLOBAL data) -> void
      {
        if (data == nullptr)
        {
          return;
        }
        Entry e{};
        e.fmt.cfFormat = cf;
        e.fmt.dwAspect = DVASPECT_CONTENT;
        e.fmt.lindex = -1;
        e.fmt.tymed = TYMED_HGLOBAL;
        e.medium.tymed = TYMED_HGLOBAL;
        e.medium.hGlobal = data;
        entries_.push_back(e);
      }

    public:
      FileDropDataObject(HGLOBAL hdrop, HGLOBAL preferred_effect)
      {
        store(CF_HDROP, hdrop);
        // The literal, not CFSTR_PREFERREDDROPEFFECT: the SDK defines that macro as
        // TEXT(...) with no W variant, and this TU is not built with UNICODE, so it
        // expands to a narrow string that RegisterClipboardFormatW cannot take. The
        // format NAME is the ABI here and has been "Preferred DropEffect" since Win95.
        const CLIPFORMAT cf_effect =
            static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferred DropEffect"));
        if (cf_effect != 0)
        {
          store(cf_effect, preferred_effect);
        }
        else if (preferred_effect != nullptr)
        {
          GlobalFree(preferred_effect);
        }
      }

      ~FileDropDataObject()
      {
        for (auto &e : entries_)
        {
          ReleaseStgMedium(&e.medium);
        }
      }

      FileDropDataObject(const FileDropDataObject &) = delete;
      auto operator=(const FileDropDataObject &) -> FileDropDataObject & = delete;

      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDataObject)
        {
          *ppv = static_cast<IDataObject *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return InterlockedIncrement(&ref_); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG left = InterlockedDecrement(&ref_);
        if (left == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(left);
      }

      auto STDMETHODCALLTYPE GetData(FORMATETC *fmt, STGMEDIUM *medium) -> HRESULT override
      {
        if (fmt == nullptr || medium == nullptr)
        {
          return E_INVALIDARG;
        }
        *medium = STGMEDIUM{};
        Entry *const e = find(*fmt);
        if (e == nullptr)
        {
          return DV_E_FORMATETC;
        }
        if ((fmt->tymed & TYMED_HGLOBAL) == 0)
        {
          return DV_E_TYMED;
        }
        HGLOBAL const copy = win64_clone_hglobal(e->medium.hGlobal);
        if (copy == nullptr)
        {
          return E_OUTOFMEMORY;
        }
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = copy;
        medium->pUnkForRelease = nullptr;
        return S_OK;
      }

      auto STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) -> HRESULT override { return E_NOTIMPL; }

      auto STDMETHODCALLTYPE QueryGetData(FORMATETC *fmt) -> HRESULT override
      {
        if (fmt == nullptr)
        {
          return E_INVALIDARG;
        }
        return find(*fmt) != nullptr ? S_OK : DV_E_FORMATETC;
      }

      auto STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *, FORMATETC *out) -> HRESULT override
      {
        if (out != nullptr)
        {
          out->ptd = nullptr;
        }
        return E_NOTIMPL;
      }

      auto STDMETHODCALLTYPE SetData(FORMATETC *fmt, STGMEDIUM *medium, BOOL release) -> HRESULT override
      {
        if (fmt == nullptr || medium == nullptr)
        {
          return E_INVALIDARG;
        }
        if (release == FALSE)
        {
          // The caller keeps ownership; this object only ever holds media it owns.
          return E_NOTIMPL;
        }
        if (Entry *const existing = find(*fmt); existing != nullptr)
        {
          ReleaseStgMedium(&existing->medium);
          existing->medium = *medium;
          return S_OK;
        }
        Entry e{};
        e.fmt = *fmt;
        e.medium = *medium;
        entries_.push_back(e);
        return S_OK;
      }

      auto STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC **out) -> HRESULT override
      {
        if (out == nullptr)
        {
          return E_POINTER;
        }
        *out = nullptr;
        if (direction != DATADIR_GET)
        {
          return E_NOTIMPL;
        }
        Vec<FORMATETC> formats;
        formats.reserve(entries_.size());
        for (const auto &e : entries_)
        {
          formats.push_back(e.fmt);
        }
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(formats.size()), formats.data(), out);
      }

      auto STDMETHODCALLTYPE DAdvise(FORMATETC *, DWORD, IAdviseSink *, DWORD *) -> HRESULT override
      {
        return OLE_E_ADVISENOTSUPPORTED;
      }
      auto STDMETHODCALLTYPE DUnadvise(DWORD) -> HRESULT override { return OLE_E_ADVISENOTSUPPORTED; }
      auto STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **) -> HRESULT override
      {
        return OLE_E_ADVISENOTSUPPORTED;
      }
    };

    // Ends the drag on button-up (drop) or Escape (cancel) -- the textbook source, with
    // the default shell cursors.
    class FileDropSource : public IDropSource
    {
      LONG ref_{1};

    public:
      auto STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) -> HRESULT override
      {
        if (ppv == nullptr)
        {
          return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDropSource)
        {
          *ppv = static_cast<IDropSource *>(this);
          AddRef();
          return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
      }
      auto STDMETHODCALLTYPE AddRef() -> ULONG override { return InterlockedIncrement(&ref_); }
      auto STDMETHODCALLTYPE Release() -> ULONG override
      {
        const LONG left = InterlockedDecrement(&ref_);
        if (left == 0)
        {
          delete this;
        }
        return static_cast<ULONG>(left);
      }

      auto STDMETHODCALLTYPE QueryContinueDrag(BOOL escape_pressed, DWORD key_state) -> HRESULT override
      {
        if (escape_pressed != FALSE)
        {
          return DRAGDROP_S_CANCEL;
        }
        if ((key_state & MK_LBUTTON) == 0)
        {
          return DRAGDROP_S_DROP;
        }
        return S_OK;
      }

      auto STDMETHODCALLTYPE GiveFeedback(DWORD) -> HRESULT override { return DRAGDROP_S_USEDEFAULTCURSORS; }
    };

    // WebView2 and DoDragDrop need the calling thread OLE-initialised. Done once, on the UI
    // thread and never torn down: the initialisation must outlive every drag, and there is
    // no safe point to unwind it while WebView2 still holds apartment objects.
    static auto win64_ensure_ole_initialised() -> bool
    {
      static bool ok = [] {
        const HRESULT hr = OleInitialize(nullptr);
        if (FAILED(hr))
        {
          au::auxid::get_thread_logger().warn("OleInitialize failed (hr=0x{:08x})",
                                              static_cast<u32>(hr));
          return false;
        }
        return true;
      }();
      return ok;
    }

    // Runs the OLE drag. Called from the window procedure, i.e. from the normal message
    // loop -- NEVER from a WebView2 event callback: DoDragDrop is a nested modal pump, and
    // the run loop cannot service WebView2's completions from inside one of its callbacks
    // (LaVista 291fa2e, the immortal-popup deadlock). Same deferral rule as
    // WM_LAVISTA_POPUP_CLOSE_REQUESTED.
    static auto win64_run_pending_file_drag(Window window) -> void
    {
      Vec<std::wstring> paths;
      {
        const std::lock_guard<std::mutex> lock(g_file_drag_mutex);
        if (g_file_drag_running)
        {
          return; // DoDragDrop's own pump re-delivered the message; one drag at a time
        }
        paths.swap(g_pending_file_drag);
        if (paths.empty())
        {
          return;
        }
        g_file_drag_running = true;
      }
      // Releases the one-drag-at-a-time latch AND tells the SPA the gesture is over, on
      // EVERY exit below -- including the ones that never reach DoDragDrop. The SPA holds
      // its drag state open until it hears this, so a silent bail would leave that state
      // armed for the next drag; see the dispatch comment for what that would cost.
      struct DragScope
      {
        Window window;
        ~DragScope()
        {
          {
            const std::lock_guard<std::mutex> lock(g_file_drag_mutex);
            g_file_drag_running = false;
          }
          if (is_open(window) && window_ptr(window)->webview != nullptr)
          {
            (void) webview_eval(
                window_ptr(window)->webview,
                "try{window.dispatchEvent(new CustomEvent('lavista-file-drag-end'));}catch(e){}");
          }
        }
      } drag_scope{window};

      // The gesture that asked for this drag must still be live. If the button came up in
      // the window between the SPA's dragstart and this message, DoDragDrop would see
      // "no button" on its first QueryContinueDrag and DROP immediately -- pasting the
      // selection wherever the pointer happens to rest. Refuse instead.
      if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0)
      {
        au::auxid::get_thread_logger().info("[drag-out] mouse button already released; drag not started");
        return;
      }

      if (!win64_ensure_ole_initialised())
      {
        return;
      }

      HGLOBAL const hdrop = win64_build_hdrop(paths);
      if (hdrop == nullptr)
      {
        au::auxid::get_thread_logger().warn("[drag-out] could not allocate CF_HDROP for {} item(s)",
                                            paths.size());
        return;
      }
      auto *const data = new FileDropDataObject(hdrop, win64_build_dword_medium(DROPEFFECT_COPY));
      auto *const source = new FileDropSource();

      DWORD effect = DROPEFFECT_NONE;
      // DROPEFFECT_COPY is the ONLY effect offered: a target cannot negotiate a move,
      // so this lane can never relocate the user's files.
      const HRESULT hr = DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
      data->Release();
      source->Release();

      au::auxid::get_thread_logger().info("[drag-out] DoDragDrop {} item(s) -> hr=0x{:08x} effect={}",
                                          paths.size(), static_cast<u32>(hr), effect);
      // ~DragScope tells the SPA the gesture is over. It has to be told: the page's own
      // dragstart was cancelled, so the DOM never fires `dragend` and the page's
      // in-memory drag state (which may be what makes an in-app drop a MOVE rather than an
      // import) would otherwise stay armed until the next drag --
      // and that next drag could be a genuine drop from Explorer, which would then be read as
      // the stale one.
    }

    static auto ensure_window_class_registered() -> Result<void>
    {
      static bool registered = false;
      if (registered)
      {
        return {};
      }

      WNDCLASSEXW wc{};
      wc.cbSize = sizeof(WNDCLASSEXW);
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"LaVistaWindowClass";
      wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
      wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
      wc.lpfnWndProc = +[](HWND hwnd, UINT msg, WPARAM w_param, LPARAM l_param) -> LRESULT {
        Window state = window_from_argument(reinterpret_cast<const void *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
        switch (msg)
        {
        case WM_ERASEBKGND:
          return 1;
        case WM_LAVISTA_BEGIN_FILE_DRAG:
          // Posted by platform_begin_file_drag so the modal DoDragDrop pump runs here, on
          // the normal message loop, instead of inside the WebView2 binding callback that
          // asked for it. See win64_run_pending_file_drag.
          win64_run_pending_file_drag(state);
          return 0;
        case WM_SIZE: {
          if (is_open(state))
          {
            _internal::platform_layout_webviews(state);
            // S5 3C: surface maximize/restore/minimize transitions to the embedder.
            if (w_param == SIZE_MAXIMIZED || w_param == SIZE_RESTORED || w_param == SIZE_MINIMIZED)
            {
              _internal::notify_window_state_event(state, 0 /* StateChanged */);
            }
          }
          return 0;
        }
        case WM_ACTIVATE: {
          if (is_open(state))
          {
            _internal::notify_window_state_event(state, 0 /* StateChanged (focus) */);
          }
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
        case WM_SETFOCUS: {
          // Windows gives the keyboard to this window when the user comes back to it, or closes a dialog. Without
          // this, the page would not get it before a click.
          if (is_open(state) && window_ptr(state)->webview != nullptr)
          {
            (void) _internal::platform_focus_window_content(state);
          }
          return 0;
        }
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED: {
          if (is_open(state))
          {
            _internal::notify_window_state_event(state, 1 /* DisplayChanged */);
          }
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
        case WM_POWERBROADCAST: {
          if (is_open(state) && w_param == PBT_APMRESUMEAUTOMATIC)
          {
            _internal::notify_window_state_event(state, 2 /* Resumed */);
          }
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
        case WM_SETTINGCHANGE: {
          if (is_open(state) && l_param != 0 &&
              wcscmp(reinterpret_cast<const wchar_t *>(l_param), L"ImmersiveColorSet") == 0)
          {
            _internal::notify_window_state_event(state, 3 /* ColorSchemeChanged */);
          }
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
        case WM_MOVE: {
          if (is_open(state))
          {
            RECT r{};
            if (GetWindowRect(hwnd, &r))
            {
              window_ptr(state)->x = static_cast<i32>(r.left);
              window_ptr(state)->y = static_cast<i32>(r.top);
            }
          }
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
        case WM_CLOSE: {
          // Vetoable-close handshake: if the host bound a before-close callback and the
          // close has not been confirmed yet, defer destruction. Run the callback once
          // (it kicks off the SPA's async shutdown) and swallow the message; the window
          // is torn down later via `Window::confirm_close` or the `Window::update` watchdog.
          if (is_open(state))
          {
            auto *const win = window_ptr(state);
            if (win->before_close_callback_bound && !win->close_confirmed)
            {
              if (!win->close_requested)
              {
                win->close_requested = true;
                win->close_requested_at = std::chrono::steady_clock::now();
                invoke_before_close_callback(*win);
              }
              return 0;
            }
          }
          // Keep the native window and both webview engines alive until the
          // shared binding teardown barrier has drained queued invocations and
          // replies. Window::update() reports false after that barrier, and the
          // host then enters Window::destroy() for the actual native teardown.
          if (is_open(state))
          {
            auto *const win = window_ptr(state);
            win->close_confirmed = true;
            win->close_teardown_requested = true;
          }
          else
          {
            DestroyWindow(hwnd);
          }
          return 0;
        }
        case WM_DESTROY: {
          if (is_open(state))
          {
            window_ptr(state)->running = false;
          }
          return 0;
        }
        case WM_NCCALCSIZE: {
          if (w_param != TRUE)
          {
            return DefWindowProcW(hwnd, msg, w_param, l_param);
          }

          /* Borderless-but-resizable window: keep the OS sizing frame (so the left/right/bottom
           * edges and corners resize natively, and Windows paints its thin window border), but
           * reclaim the top frame so our custom title-bar webview reaches the very top edge
           * instead of leaving a native caption strip there. This is the standard pattern used by
           * Chromium/Windows Terminal for custom title bars. */
          auto *const params = reinterpret_cast<NCCALCSIZE_PARAMS *>(l_param);
          const LONG requested_top = params->rgrc[0].top;

          // Let Windows compute the default client rect (removes caption + all sizing borders).
          const LRESULT ret = DefWindowProcW(hwnd, msg, w_param, l_param);
          if (ret != 0)
          {
            return ret;
          }

          if (IsZoomed(hwnd) != FALSE)
          {
            // Maximized: a thick-frame window is sized to the work area expanded by the frame on
            // every side, so the default client already sits within the work area (taskbar stays
            // visible). Just drop the caption inset by re-adding the frame height to the top.
            params->rgrc[0].top =
                requested_top + GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
          }
          else
          {
            // Restored: reclaim the full top frame so the title bar meets the top edge.
            params->rgrc[0].top = requested_top;
          }
          return 0;
        }
        default:
          return DefWindowProcW(hwnd, msg, w_param, l_param);
        }
      };

      if (RegisterClassExW(&wc) == 0)
      {
        return fail(Status::Failed, "RegisterClassExW() failed");
      }

      registered = true;
      return {};
    }
  } // namespace

  auto platform_apply_post_webview_setup(Window_T &state, i32 width, i32 height) -> Result<void>
  {
    // Deliberately NOT webview_set_size here: webview.h's set_size treats its
    // arguments as a desired CLIENT size and re-applies the window frame via
    // AdjustWindowRect + SetWindowPos, but platform_create_window already sized
    // the native window to the requested OUTER bounds. Passing the outer size
    // back through set_size grew the window by one frame (+16x+39 px at 96 DPI)
    // on every launch, inflating the persisted window-state run over run. The
    // content widgets are laid out to the real client rect below instead.
    (void) width;
    (void) height;
    apply_webview2_default_background(state.webview);
    apply_webview2_native_app_settings(state.webview);
    // D2: observe a renderer/webview content-process death on the content webview and route it to the
    // embedder's renderer-death listener. The host survives it, so this is the only signal of one.
    attach_webview2_process_failed(state.webview, state.handle);
    platform_layout_webviews(state.handle);
    return {};
  }

  auto platform_create_window(Window_T &state, i32 width, i32 height, i32 window_x, i32 window_y, bool start_maximized,
                              bool start_hidden, const String &title, const String &icon_path) -> Result<void>
  {
    (void) title;

    auto register_result = ensure_window_class_registered();
    if (register_result.is_err())
    {
      return fail(std::move(register_result.unwrap_err()));
    }

    // WS_OVERLAPPEDWINDOW (caption + thick frame + min/max boxes + sysmenu) makes the window a normal
    // resizable Windows app: it gets Aero Snap, taskbar integration, and — crucially — maximizes
    // to the monitor *work area* (taskbar stays visible) rather than covering the whole screen the
    // way a WS_POPUP window does. The native caption is removed in WM_NCCALCSIZE so our custom
    // title bar shows instead, while the sizing frame is kept for edge/corner resizing.
    //
    // start_maximized is applied AFTER webview setup by Window::create (via
    // platform_toggle_maximize_window), NOT via an initial WS_MAXIMIZE here: the custom
    // NCCALCSIZE frame does not honor a create-time WS_MAXIMIZE, and maximizing once the
    // webview exists fires a WM_SIZE that re-lays out the content to the maximized client
    // area. The window is created at its normal/restore bounds (width/height/x/y).
    (void) start_maximized;

    // Showing a window happens to initialise COM as well, but one that starts hidden has nobody else to do it.
    if (!win64_ensure_ole_initialised())
      return fail(Status::Failed, "this thread uses COM in a way that windows cannot, see COINIT_APARTMENTTHREADED");

    const DWORD window_style =
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | (start_hidden ? 0 : WS_VISIBLE);
    HWND hwnd =
        CreateWindowExW(0, L"LaVistaWindowClass", L"", window_style, window_x, window_y, static_cast<int>(width),
                        static_cast<int>(height), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hwnd == nullptr)
    {
      return fail(Status::Failed, "CreateWindowExW() failed");
    }

    // Extending the frame a single pixel into the client lets DWM render the window's drop shadow
    // and its thin border around our frameless content, then SWP_FRAMECHANGED forces our new
    // WM_NCCALCSIZE to take effect for the initial frame.
    const MARGINS shadow_margins{0, 0, 1, 0};
    (void) DwmExtendFrameIntoClientArea(hwnd, &shadow_margins);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    {
      auto decode = load_image_rgba_from_file(icon_path);
      if (decode.is_err())
      {
        DestroyWindow(hwnd);
        return fail(std::move(decode.unwrap_err()));
      }
      const RgbaImage icon = std::move(decode).unwrap();
      const RgbaImage icon32 = resize_nearest(icon, 32, 32);
      const RgbaImage icon16 = resize_nearest(icon, 16, 16);
      HICON const sm = win64_create_hicon_from_rgba(icon16.pixels.data(), 16, 16);
      HICON const bg = win64_create_hicon_from_rgba(icon32.pixels.data(), 32, 32);
      if (sm == nullptr || bg == nullptr)
      {
        if (sm != nullptr)
        {
          DestroyIcon(sm);
        }
        if (bg != nullptr)
        {
          DestroyIcon(bg);
        }
        DestroyWindow(hwnd);
        return fail(Status::Failed, "Failed to build window icon (CreateIconIndirect)");
      }
      (void) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sm));
      (void) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bg));
      state.platform.icon_small = sm;
      state.platform.icon_big = bg;
    }

    state.platform.hwnd = hwnd;
    // --edge-webview-foreground-boost-opt-out: the runtime's foreground-boost
    // feature (Controller::BuildBoostData via OnTabProcessesChanged, observed
    // in EmbeddedBrowserWebView.dll 151.0.4129.59) duplicates full-access
    // process handles into the embedder on every tab-process change and never
    // closes them -- ~2-4 handles per window open/close on hosts where the
    // boost engages (Windows Server 2025 / RDP), unbounded over a session.
    // LaVista does not need the priority boost; opt out. Note this assignment
    // runs per window creation and REPLACES the variable, so any switch must
    // live here, not in the caller's environment.
    // IANote: Doesn't seem to stop the leak, but sure reduces it.
    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
                            L"--disk-cache-size=1 --edge-webview-foreground-boost-opt-out");
#if defined(NDEBUG)
    state.webview = webview_create(0, hwnd);
#else
    state.webview = webview_create(1, hwnd);
#endif
    if (state.webview == nullptr)
    {
      if (state.platform.icon_big != nullptr)
      {
        DestroyIcon(state.platform.icon_big);
        state.platform.icon_big = nullptr;
      }
      if (state.platform.icon_small != nullptr)
      {
        DestroyIcon(state.platform.icon_small);
        state.platform.icon_small = nullptr;
      }
      DestroyWindow(hwnd);
      state.platform.hwnd = nullptr;
      return fail(Status::Failed, "webview_create() failed");
    }

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window_to_argument(state.handle)));

    HWND widget = static_cast<HWND>(webview_get_native_handle(state.webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (widget != nullptr)
    {
      RECT r{};
      if (GetClientRect(hwnd, &r))
      {
        MoveWindow(widget, r.left, r.top, r.right - r.left, r.bottom - r.top, TRUE);
      }
    }

    // A maximized launch stays HIDDEN at its normal/restore bounds until the SPA
    // signals readiness; SW_MAXIMIZE only runs at present time. The page
    // therefore did its first layout inside a ~800x600 surface, and anything it sized
    // or saved from that layout was wrong.
    // Pre-size the hidden window to the target monitor's work area so the first
    // layout measures the real maximized client size. platform_show_window puts
    // the normal bounds back right before SW_MAXIMIZE, so the OS still records
    // the true restore rectangle.
    if (start_maximized && start_hidden)
    {
      HMONITOR const monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
      MONITORINFO monitor_info{};
      monitor_info.cbSize = sizeof(monitor_info);
      if (monitor != nullptr && GetMonitorInfoW(monitor, &monitor_info) != FALSE)
      {
        state.present_restore_bounds_valid = true;
        state.present_restore_x = window_x;
        state.present_restore_y = window_y;
        state.present_restore_width = width;
        state.present_restore_height = height;
        const RECT &work = monitor_info.rcWork;
        MoveWindow(hwnd, work.left, work.top, work.right - work.left, work.bottom - work.top, TRUE);
      }
    }
    return {};
  }

  auto platform_show_window(Window window) -> Result<void>
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    if (window_ptr(window)->present_restore_bounds_valid)
    {
      // Undo the hidden pre-size to the work area (see platform_create_window):
      // SW_MAXIMIZE records the CURRENT rect as the restore bounds, so the
      // normal bounds go back first — otherwise un-maximizing would land on a
      // work-area-sized window instead of the user's saved geometry.
      MoveWindow(window_ptr(window)->platform.hwnd, window_ptr(window)->present_restore_x,
                 window_ptr(window)->present_restore_y, window_ptr(window)->present_restore_width,
                 window_ptr(window)->present_restore_height, FALSE);
      window_ptr(window)->present_restore_bounds_valid = false;
    }
    ShowWindow(window_ptr(window)->platform.hwnd,
               window_ptr(window)->show_maximized_on_present ? SW_MAXIMIZE : SW_SHOW);
    window_ptr(window)->show_maximized_on_present = false;
    SetForegroundWindow(window_ptr(window)->platform.hwnd);
    return {};
  }

  auto platform_hide_window(Window window) -> Result<void>
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return fail(Status::InvalidState, "Native window is unavailable");
    }
    ShowWindow(window_ptr(window)->platform.hwnd, SW_HIDE);
    return {};
  }

  auto platform_focus_window_content(Window window) -> Result<void>
  {
    void *const raw =
        webview_get_native_handle(window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return fail(Status::InvalidState, "WebView2 browser controller is unavailable");
    }
    const HRESULT result =
        static_cast<ICoreWebView2Controller *>(raw)->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    if (FAILED(result))
    {
      return fail(Status::Failed, "ICoreWebView2Controller::MoveFocus failed with HRESULT {}", static_cast<unsigned long>(result));
    }
    return {};
  }

  // Close a webview's WebView2 browser controller so it disconnects from its child
  // processes regardless of who else still references it. Release() alone -- which is
  // all webview_destroy does -- is not enough on Windows Server: with UI Automation
  // active (any RDP session), the accessibility tree pins the released controller,
  // keeping its PROCESS_ALL_ACCESS handles to the WebView2 child processes alive in
  // this process forever (~4 per controller). Under window churn that is a per-window
  // process-handle leak (~1600 handles/hour); Win10 does not pin the controller, so
  // Release() suffices there and no leak is seen. Close() forces the disconnect. A
  // no-op if the controller is unavailable or already closed.
  auto win64_close_webview_browser_controller(webview_t view) -> void
  {
    if (view == nullptr)
    {
      return;
    }
    void *const raw = webview_get_native_handle(view, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw != nullptr)
    {
      (void) static_cast<ICoreWebView2Controller *>(raw)->Close();
    }
  }

  auto platform_prepare_content_webview_destroy(Window window) -> void
  {
    // Close the content controller before webview_destroy releases it -- see
    // win64_close_webview_browser_controller for why Release() alone leaks on Server.
    win64_close_webview_browser_controller(window_ptr(window)->webview);
  }

  // The close-handshake watchdog fires only after the content renderer has been silent
  // past its deadline, and the teardown it forces must then never wait on that renderer
  // again. Without this, binding quiescence blocks the whole host: webview_unbind
  // rebuilds the bind user-script, and the vendored add_user_script_impl pumps a nested
  // message loop until AddScriptToExecuteOnDocumentCreated completes -- a completion
  // that queues behind the wedged renderer's never-returning ExecuteScript and so never
  // arrives. A closed controller fails those calls immediately (the pump is only entered
  // on SUCCEEDED), it stops the engine producing new binding invocations, and closing is
  // idempotent with the later platform_prepare_content_webview_destroy. Irreversible,
  // but the window is already condemned.
  auto platform_detach_renderer_for_forced_teardown(Window window) -> void
  {
    win64_close_webview_browser_controller(window_ptr(window)->webview);
    win64_close_webview_browser_controller(window_ptr(window)->titlebar_webview);
  }

  // Close() above is irreversible: if webview_destroy subsequently fails, the
  // retained window keeps a disconnected webview. That trade is deliberate --
  // a rare degraded window beats every closed window leaking child-process
  // handles -- so there is nothing to restore here.
  auto platform_restore_content_webview_after_failed_destroy(Window) -> void
  {
  }

  auto platform_destroy_native(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd))
    {
      HWND const hwnd = window_ptr(window)->platform.hwnd;
      if (window_ptr(window)->platform.icon_small != nullptr || window_ptr(window)->platform.icon_big != nullptr)
      {
        (void) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, 0);
        (void) SendMessageW(hwnd, WM_SETICON, ICON_BIG, 0);
      }
      DestroyWindow(hwnd);
    }
    if (window_ptr(window)->platform.icon_big != nullptr)
    {
      DestroyIcon(window_ptr(window)->platform.icon_big);
      window_ptr(window)->platform.icon_big = nullptr;
    }
    if (window_ptr(window)->platform.icon_small != nullptr)
    {
      DestroyIcon(window_ptr(window)->platform.icon_small);
      window_ptr(window)->platform.icon_small = nullptr;
    }
    window_ptr(window)->platform.hwnd = nullptr;
  }

  auto platform_pump_events(Window window) -> bool
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return false;
    }

    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    return window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd);
  }

  auto platform_native_window_id(Window window) -> u64
  {
    if (!is_open(window))
    {
      return 0;
    }
    return static_cast<u64>(reinterpret_cast<std::uintptr_t>(window_ptr(window)->platform.hwnd));
  }

  auto platform_window_has_input_focus(Window window) -> bool
  {
    return is_open(window) && GetForegroundWindow() == window_ptr(window)->platform.hwnd;
  }

  auto platform_supports(Capability capability) -> bool
  {
    // WebView2 on Windows is the reference platform for the seam: every capability has a
    // real, exercised implementation here. Kept exhaustive (no default) so a newly added
    // Capability forces a deliberate answer on win64 rather than silently defaulting.
    switch (capability)
    {
    case Capability::FileDragOut:         return true;  // staged CF_HDROP + OLE DoDragDrop drag source
    case Capability::BinaryPostTransport: return true;  // WebView2 shared buffer / __lavista_drag__ route
    case Capability::PerWindowFrameTheme: return true;  // DWMWA_USE_IMMERSIVE_DARK_MODE + DWMWA_BORDER_COLOR
    case Capability::OsColorSchemeEvents: return true;  // WM_SETTINGCHANGE ImmersiveColorSet + high-contrast
    case Capability::OsResumeEvents:      return true;  // WM_POWERBROADCAST PBT_APMRESUMEAUTOMATIC
    case Capability::WindowRaise:         return true;  // SetWindowPos HWND_TOP always honoured
    case Capability::EmbeddedBundle:      return true;  // RCDATA "LAVISTA_BUNDLE" resource
    case Capability::InputFocusQuery:     return true;  // foreground HWND comparison
    }
    return false;
  }

  auto platform_query_color_scheme() -> ColorScheme
  {
    // The win64 arm of the portable query op: the theme registry plus the high-contrast
    // setting. It reads the same state WM_SETTINGCHANGE
    // "ImmersiveColorSet" (the raise site in the WndProc) reflects, so query and event agree.
    ColorScheme scheme{};
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS)
    {
      scheme.dark = light == 0;
    }
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) != FALSE)
    {
      scheme.high_contrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return scheme;
  }

  // ---- Shell-integration op family ------------------------------------
  // The win64 arm of the shell-integration family. These run in the process that owns the
  // window, so the spawned Explorer / handler window wins the foreground-activation race. An
  // OS refusal comes back as a failed Result.

  auto platform_reveal_path_in_file_manager(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail(Status::InvalidArgument, "reveal-in-file-manager: empty path");
    }
    // UTF-8 (from the webview) -> UTF-16 for the Win32 shell API.
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (wlen <= 0)
    {
      return fail(Status::InvalidArgument, "reveal-in-file-manager: path is not valid UTF-8");
    }
    std::wstring wpath(static_cast<usize>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), wlen);
    if (!wpath.empty() && wpath.back() == L'\0')
    {
      wpath.pop_back(); // drop the converter's NUL terminator
    }
    for (auto &c : wpath)
    {
      if (c == L'/')
      {
        c = L'\\'; // explorer wants backslashes
      }
    }
    // `explorer.exe /select,"<path>"` opens the containing folder with the item
    // highlighted; quote the path so spaces survive.
    const std::wstring params = L"/select,\"" + wpath + L"\"";
    if (reinterpret_cast<intptr_t>(
            ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL)) > 32)
    {
      return {};
    }
    return fail(Status::Failed, "reveal-in-file-manager: Explorer could not open the containing folder");
  }

  auto platform_open_external_target(const String &target) -> Result<void>
  {
    if (target.empty())
    {
      return fail(Status::InvalidArgument, "open-external: empty target");
    }
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, target.c_str(), -1, nullptr, 0);
    if (wlen <= 0)
    {
      return fail(Status::InvalidArgument, "open-external: target is not valid UTF-8");
    }
    std::wstring wtarget(static_cast<usize>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, target.c_str(), -1, wtarget.data(), wlen);
    if (!wtarget.empty() && wtarget.back() == L'\0')
    {
      wtarget.pop_back();
    }
    if (reinterpret_cast<intptr_t>(
            ShellExecuteW(nullptr, L"open", wtarget.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32)
    {
      return {};
    }
    return fail(Status::Failed, "open-external: no OS default handler accepted the target");
  }

  auto platform_move_to_trash(const String &path) -> Result<void>
  {
    if (path.empty())
    {
      return fail(Status::InvalidArgument, "move-to-trash: empty path");
    }
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (wlen <= 0)
    {
      return fail(Status::InvalidArgument, "move-to-trash: path is not valid UTF-8");
    }
    std::wstring wpath(static_cast<usize>(wlen) + 1, L'\0'); // extra NUL for the double terminator
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), wlen);
    for (auto &c : wpath)
    {
      if (c == L'/')
      {
        c = L'\\';
      }
    }
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = wpath.c_str(); // already double-NUL-terminated (converter NUL + our extra)
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    if (SHFileOperationW(&op) == 0 && op.fAnyOperationsAborted == FALSE)
    {
      return {};
    }
    return fail(Status::Failed, "move-to-trash: the Recycle Bin operation was refused");
  }

  auto platform_wait_events(Window window, u32 timeout_ms) -> void
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return;
    }
    // Block until a message/input arrives or the timeout elapses, so the caller's run
    // loop idles at ~0% CPU instead of busy-spinning PeekMessage. MWMO_INPUTAVAILABLE
    // makes this return immediately if a message slipped into the queue between the
    // pump and here, so no wake-up is missed. The timeout bounds the block so
    // timeout-driven work in Window::update (the close watchdog) still runs at idle.
    MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(timeout_ms), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }

  auto platform_sync_window_frame_from_native(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd))
    {
      RECT r{};
      if (GetWindowRect(window_ptr(window)->platform.hwnd, &r))
      {
        window_ptr(window)->x = static_cast<i32>(r.left);
        window_ptr(window)->y = static_cast<i32>(r.top);
        window_ptr(window)->width = static_cast<i32>(r.right - r.left);
        window_ptr(window)->height = static_cast<i32>(r.bottom - r.top);
      }
    }
  }

  auto platform_get_window_placement(Window window) -> Result<WindowPlacement>
  {
    HWND hwnd = window_ptr(window)->platform.hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd))
    {
      return fail(Status::InvalidState, "Native window handle is not valid");
    }

    // WINDOWPLACEMENT gives the restore ("normal") bounds AND the show state atomically, so the
    // maximized flag and the bounds it would restore to stay consistent even while maximized.
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd, &wp))
    {
      return fail(Status::Failed, "GetWindowPlacement() failed");
    }

    const bool maximized = (wp.showCmd == SW_SHOWMAXIMIZED) || (IsZoomed(hwnd) != FALSE);

    // For a *non*-maximized window use the live GetWindowRect (true screen coordinates). When
    // maximized, rcNormalPosition holds the restore bounds (workspace coordinates — the small
    // taskbar offset is immaterial and the host's off-screen guard clamps anything odd).
    RECT r = wp.rcNormalPosition;
    if (!maximized)
    {
      RECT wr{};
      if (GetWindowRect(hwnd, &wr))
      {
        r = wr;
      }
    }

    WindowPlacement placement;
    placement.x = static_cast<i32>(r.left);
    placement.y = static_cast<i32>(r.top);
    placement.width = static_cast<i32>(r.right - r.left);
    placement.height = static_cast<i32>(r.bottom - r.top);
    placement.maximized = maximized;
    return placement;
  }

  auto platform_set_window_position(Window window, i32 x, i32 y) -> Result<void>
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return fail(Status::InvalidState, "Native window handle is not valid");
    }

    RECT r{};
    if (!GetWindowRect(window_ptr(window)->platform.hwnd, &r))
    {
      return fail(Status::Failed, "GetWindowRect() failed");
    }
    const int width = r.right - r.left;
    const int height = r.bottom - r.top;
    if (!SetWindowPos(window_ptr(window)->platform.hwnd, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER))
    {
      return fail(Status::Failed, "SetWindowPos() failed");
    }
    return {};
  }

  auto platform_set_window_size(Window window, i32 width, i32 height) -> Result<void>
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return fail(Status::InvalidState, "Native window handle is not valid");
    }
    /* Resize the frame once at full dimensions; children are positioned in platform_layout_webviews only. */
    if (SetWindowPos(window_ptr(window)->platform.hwnd, nullptr, 0, 0, static_cast<int>(width),
                     static_cast<int>(height), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) == FALSE)
    {
      return fail(Status::Failed, "SetWindowPos() failed");
    }
    platform_layout_webviews(window);
    return {};
  }

  auto platform_create_titlebar_webview(Window window) -> Result<void>
  {
    if (window_ptr(window)->titlebar_webview != nullptr)
    {
      return {};
    }
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return fail(Status::InvalidState, "Native window handle is not valid");
    }
    window_ptr(window)->titlebar_webview = webview_create(0, window_ptr(window)->platform.hwnd);
    if (window_ptr(window)->titlebar_webview == nullptr)
    {
      return fail(Status::Failed, "titlebar webview_create() failed");
    }
    apply_webview2_default_background(window_ptr(window)->titlebar_webview);
    apply_webview2_no_external_drop(window_ptr(window)->titlebar_webview); // S5 C4-carry
    return {};
  }

  auto platform_destroy_titlebar_webview(Window window) -> Result<void>
  {
    if (window_ptr(window)->titlebar_webview == nullptr)
    {
      return {};
    }
    // Close the titlebar controller before webview_destroy, for the same reason the
    // content path does (win64_close_webview_browser_controller): on Windows Server
    // the accessibility tree pins the released controller and leaks its WebView2
    // child-process handles. This was the missing half of the content-controller
    // handle-leak fix -- the titlebar controller was only ever Release()d, so it
    // leaked ~4 process handles per window open/close on Server 2025.
    win64_close_webview_browser_controller(window_ptr(window)->titlebar_webview);
    auto r =
        webview_error_to_result(webview_destroy(window_ptr(window)->titlebar_webview), "webview_destroy(titlebar)");
    if (r.is_err())
    {
      return fail(std::move(r.unwrap_err()));
    }
    window_ptr(window)->titlebar_webview = nullptr;
    return {};
  }

  namespace
  {
    // WM_NCCALCSIZE gives the top of the sizing frame to the page, so nothing was left there to resize the window by.
    // This child window lies over the first pixels of the page. It draws nothing, and answers as the frame would.
    constexpr const wchar_t *TOP_EDGE_CLASS = L"LaVistaTopEdge";
    constexpr int TOP_EDGE_PX = 5;
    constexpr int TOP_CORNER_PX = 14;

    auto CALLBACK top_edge_proc(HWND hwnd, UINT msg, WPARAM w_param, LPARAM l_param) -> LRESULT
    {
      switch (msg)
      {
      case WM_NCHITTEST: {
        RECT r{};
        GetWindowRect(hwnd, &r);
        const int x = static_cast<short>(LOWORD(l_param));
        const int corner = MulDiv(TOP_CORNER_PX, static_cast<int>(GetDpiForWindow(hwnd)), USER_DEFAULT_SCREEN_DPI);
        return x < r.left + corner ? HTTOPLEFT : x >= r.right - corner ? HTTOPRIGHT : HTTOP;
      }
      case WM_NCLBUTTONDOWN:
      case WM_NCLBUTTONDBLCLK:
        ReleaseCapture();
        return SendMessageW(GetParent(hwnd), msg, w_param, l_param);
      case WM_ERASEBKGND:
        return 1;
      case WM_PAINT:
        ValidateRect(hwnd, nullptr);
        return 0;
      default:
        return DefWindowProcW(hwnd, msg, w_param, l_param);
      }
    }

    auto layout_top_edge(HWND parent, int width) -> void
    {
      static const ATOM window_class = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(WNDCLASSEXW);
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = TOP_EDGE_CLASS;
        wc.lpfnWndProc = top_edge_proc;
        return RegisterClassExW(&wc);
      }();
      HWND edge = FindWindowExW(parent, nullptr, TOP_EDGE_CLASS, nullptr);
      if (edge == nullptr && window_class != 0)
      {
        edge = CreateWindowExW(0, TOP_EDGE_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
      }
      if (edge == nullptr)
      {
        return;
      }
      const bool resizable = (GetWindowLongPtrW(parent, GWL_STYLE) & WS_THICKFRAME) != 0 && IsZoomed(parent) == FALSE;
      const int height = MulDiv(TOP_EDGE_PX, static_cast<int>(GetDpiForWindow(parent)), USER_DEFAULT_SCREEN_DPI);
      SetWindowPos(edge, HWND_TOP, 0, 0, width, height,
                   SWP_NOACTIVATE | (resizable ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
  } // namespace

  auto platform_layout_webviews(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return;
    }
    RECT r{};
    if (!GetClientRect(window_ptr(window)->platform.hwnd, &r))
    {
      return;
    }
    const int total_w = r.right - r.left;
    const int total_h = r.bottom - r.top;
    int tb_h = 0;
    if (window_ptr(window)->titlebar_webview != nullptr && window_ptr(window)->titlebar_height_px > 0)
    {
      tb_h = window_ptr(window)->titlebar_height_px;
    }
    if (tb_h > total_h)
    {
      tb_h = total_h;
    }
    const int content_h = total_h - tb_h;

    if (window_ptr(window)->titlebar_webview != nullptr && tb_h > 0)
    {
      HWND tb_widget = static_cast<HWND>(
          webview_get_native_handle(window_ptr(window)->titlebar_webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
      if (tb_widget != nullptr)
      {
        MoveWindow(tb_widget, 0, 0, total_w, tb_h, TRUE);
      }
      win64_notify_webview_parent_moved(window_ptr(window)->titlebar_webview);
    }

    HWND main_widget =
        static_cast<HWND>(webview_get_native_handle(window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_UI_WIDGET));
    if (main_widget != nullptr)
    {
      MoveWindow(main_widget, 0, tb_h, total_w, content_h > 0 ? content_h : 1, TRUE);
    }
    layout_top_edge(window_ptr(window)->platform.hwnd, total_w);
    win64_notify_webview_parent_moved(window_ptr(window)->webview);
  }

  auto platform_start_window_drag(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return;
    }

    /* WM_SYSCOMMAND/SC_MOVE enters keyboard-driven move mode (arrow keys) and does not follow the mouse, so the
     * titlebar appears unresponsive. The correct pattern for a borderless window is to feign a non-client
     * caption click while the user's mouse button is still held: release whatever capture the WebView2 child took
     * on the preceding mousedown, then NCLBUTTONDOWN/HTCAPTION to kick off the system move loop, which tracks the
     * cursor until the button is released. Forward the current cursor position (GetMessagePos format matches
     * WM_NCLBUTTONDOWN's lParam exactly) so the move loop anchors where the user actually clicked. Post rather
     * than Send to avoid re-entering the WebView2 script thread. */
    ReleaseCapture();
    (void) PostMessageW(window_ptr(window)->platform.hwnd, WM_NCLBUTTONDOWN, HTCAPTION,
                        static_cast<LPARAM>(GetMessagePos()));
  }

  auto platform_minimize_window(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd))
    {
      ShowWindow(window_ptr(window)->platform.hwnd, SW_MINIMIZE);
    }
  }

  auto platform_toggle_maximize_window(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd))
    {
      if (IsZoomed(window_ptr(window)->platform.hwnd) != FALSE)
      {
        ShowWindow(window_ptr(window)->platform.hwnd, SW_RESTORE);
      }
      else
      {
        ShowWindow(window_ptr(window)->platform.hwnd, SW_MAXIMIZE);
      }
    }
  }

  auto platform_window_is_maximized(Window window) -> bool
  {
    if (window_ptr(window)->platform.hwnd == nullptr || !IsWindow(window_ptr(window)->platform.hwnd))
    {
      return false;
    }
    return IsZoomed(window_ptr(window)->platform.hwnd) != FALSE;
  }

  // ---- S5 3C window-state ops -------------------------------------------------------------
  namespace
  {
    // Borderless-fullscreen saved state, TU-local keyed by HWND (no Window_T ABI change).
    // Standard Win32 dance: save style + placement, strip WS_OVERLAPPEDWINDOW, size to the
    // window's monitor; restore both on exit.
    struct FullscreenSaved
    {
      LONG style{0};
      WINDOWPLACEMENT placement{};
    };

    std::map<HWND, FullscreenSaved> g_fullscreen_saved; // UI-thread only

    auto win64_hwnd(Window window) -> HWND
    {
      HWND hwnd = window_ptr(window)->platform.hwnd;
      return (hwnd != nullptr && IsWindow(hwnd)) ? hwnd : nullptr;
    }
  } // namespace

  auto platform_window_is_fullscreen(Window window) -> bool
  {
    const HWND hwnd = win64_hwnd(window);
    return hwnd != nullptr && g_fullscreen_saved.count(hwnd) != 0;
  }

  auto platform_set_fullscreen(Window window, bool fullscreen) -> Result<void>
  {
    const HWND hwnd = win64_hwnd(window);
    if (hwnd == nullptr)
    {
      return fail(Status::InvalidState, "window has no native handle");
    }
    const bool is_fs = g_fullscreen_saved.count(hwnd) != 0;
    if (fullscreen == is_fs)
    {
      return {}; // already in the requested state
    }
    if (fullscreen)
    {
      FullscreenSaved saved;
      saved.style = GetWindowLongW(hwnd, GWL_STYLE);
      saved.placement.length = sizeof(WINDOWPLACEMENT);
      if (GetWindowPlacement(hwnd, &saved.placement) == FALSE)
      {
        return fail(Status::Failed, "GetWindowPlacement failed");
      }
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) == FALSE)
      {
        return fail(Status::Failed, "GetMonitorInfo failed");
      }
      SetWindowLongW(hwnd, GWL_STYLE, saved.style & ~static_cast<LONG>(WS_OVERLAPPEDWINDOW));
      SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                   mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
      g_fullscreen_saved.emplace(hwnd, saved);
    }
    else
    {
      const FullscreenSaved saved = g_fullscreen_saved.at(hwnd);
      g_fullscreen_saved.erase(hwnd);
      SetWindowLongW(hwnd, GWL_STYLE, saved.style);
      SetWindowPlacement(hwnd, &saved.placement);
      SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    platform_layout_webviews(window); // re-fit content + titlebar webviews to the new client area
    notify_window_state_event(window, 0 /* StateChanged: fullscreen transition */);
    return {};
  }

  auto platform_maximize_window(Window window) -> void
  {
    if (const HWND hwnd = win64_hwnd(window); hwnd != nullptr && !platform_window_is_fullscreen(window))
    {
      ShowWindow(hwnd, SW_MAXIMIZE);
    }
  }

  auto platform_unmaximize_window(Window window) -> void
  {
    if (const HWND hwnd = win64_hwnd(window); hwnd != nullptr && !platform_window_is_fullscreen(window))
    {
      ShowWindow(hwnd, SW_RESTORE);
    }
  }

  auto platform_move_window_top(Window window) -> void
  {
    if (const HWND hwnd = win64_hwnd(window); hwnd != nullptr)
    {
      SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
    }
  }

  // ---- S5 3C native window/OS event notification -----------------------------------------
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_window_event_listener; // UI-thread only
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

  // ---- D2 renderer/webview death notification --------------------------------------------
  namespace
  {
    Option<Function<auto(Window, u8)->void>> g_renderer_death_listener; // UI-thread only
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

  auto platform_close_window(Window window) -> void
  {
    if (window_ptr(window)->platform.hwnd != nullptr && IsWindow(window_ptr(window)->platform.hwnd))
    {
      PostMessageW(window_ptr(window)->platform.hwnd, WM_CLOSE, 0, 0);
    }
  }

  namespace
  {
    // Last theme pushed via platform_apply_window_frame_theme, so popup windows created
    // later (see platform_apply_frame_theme_to_native_handle) can match the app frame.
    bool g_frame_theme_valid = false;
    bool g_frame_theme_dark = false;
    u32 g_frame_theme_rgb = 0;
  } // namespace

  auto platform_apply_window_frame_theme(Window window, bool dark, u32 border_rgb) -> void
  {
    g_frame_theme_valid = true;
    g_frame_theme_dark = dark;
    g_frame_theme_rgb = border_rgb;

    HWND const hwnd = window_ptr(window)->platform.hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd))
    {
      return;
    }

    // DWMWA_USE_IMMERSIVE_DARK_MODE (20): swaps the OS-drawn frame border between its light and
    // dark variants. Supported on Windows 10 2004+ and Windows 11; harmlessly ignored on older
    // builds. This is what turns the otherwise-white border dark to match a dark page theme.
    BOOL const dark_flag = dark ? TRUE : FALSE;
    (void) DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_flag, sizeof(dark_flag));

    // DWMWA_BORDER_COLOR (34): exact border colour, Windows 11 22000+ only. Ignored elsewhere, so
    // Windows 10 falls back to the light/dark frame chosen above.
    COLORREF const border = RGB((border_rgb >> 16) & 0xFFu, (border_rgb >> 8) & 0xFFu, border_rgb & 0xFFu);
    (void) DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof(border));

    // Windows 10 does not repaint the immersive frame border when the dark/light mode is changed on
    // an already-visible window — SWP_FRAMECHANGED alone is not enough, only a genuine size change
    // is. When the dark state actually changes (notably the first push after launch, which flips the
    // default white border to the themed one), force a repaint by growing the window 1px and
    // reverting it. Skipped while maximized (no visible border) and when the state is unchanged, so
    // ordinary theme re-pushes don't flicker.
    const int new_dark = dark ? 1 : 0;
    const bool dark_changed = window_ptr(window)->platform.frame_dark != new_dark;
    window_ptr(window)->platform.frame_dark = new_dark;

    constexpr UINT nudge_flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED;
    RECT wr{};
    if (dark_changed && IsZoomed(hwnd) == FALSE && GetWindowRect(hwnd, &wr))
    {
      const int w = wr.right - wr.left;
      const int h = wr.bottom - wr.top;
      SetWindowPos(hwnd, nullptr, 0, 0, w, h + 1, nudge_flags);
      SetWindowPos(hwnd, nullptr, 0, 0, w, h, nudge_flags);
    }
    else
    {
      SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, nudge_flags | SWP_NOSIZE);
    }
  }

  auto platform_apply_frame_theme_to_native_handle(void *hwnd_raw) -> void
  {
    HWND const hwnd = static_cast<HWND>(hwnd_raw);
    if (!g_frame_theme_valid || hwnd == nullptr || !IsWindow(hwnd))
    {
      return;
    }

    // Same attributes as the main frame: immersive dark mode covers Windows 10 (dark
    // caption + frame); the explicit border/caption/text colours refine it on
    // Windows 11 22000+ and are harmlessly ignored elsewhere.
    BOOL const dark_flag = g_frame_theme_dark ? TRUE : FALSE;
    (void) DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_flag, sizeof(dark_flag));

    COLORREF const colour =
        RGB((g_frame_theme_rgb >> 16) & 0xFFu, (g_frame_theme_rgb >> 8) & 0xFFu, g_frame_theme_rgb & 0xFFu);
    (void) DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &colour, sizeof(colour));
    (void) DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &colour, sizeof(colour));

    COLORREF const text = g_frame_theme_dark ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x00, 0x00, 0x00);
    (void) DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/, &text, sizeof(text));

    // Same Windows 10 quirk as platform_apply_window_frame_theme: the frame was already
    // composited (popups are created WS_VISIBLE) before the dark attribute landed, and only a
    // genuine size change repaints it — without this the popup keeps a white border until the
    // user resizes/maximizes it once.
    constexpr UINT nudge_flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED;
    RECT wr{};
    if (IsZoomed(hwnd) == FALSE && GetWindowRect(hwnd, &wr))
    {
      const int w = wr.right - wr.left;
      const int h = wr.bottom - wr.top;
      SetWindowPos(hwnd, nullptr, 0, 0, w, h + 1, nudge_flags);
      SetWindowPos(hwnd, nullptr, 0, 0, w, h, nudge_flags);
    }
  }
} // namespace lavista::_internal

namespace lavista::_internal
{
  auto platform_post_binary_data(Window window, const Span<const u8> &buffer) -> Result<String>
  {
    if (!is_open(window) || window_ptr(window)->webview == nullptr)
    {
      return fail(Status::InvalidState, "Window or webview is null");
    }

    void *const raw =
        webview_get_native_handle(window_ptr(window)->webview, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
    if (raw == nullptr)
    {
      return fail(Status::InvalidState, "WebView2 controller handle unavailable");
    }

    auto *const controller = static_cast<ICoreWebView2Controller *>(raw);
    ICoreWebView2 *core = nullptr;
    if (FAILED(controller->get_CoreWebView2(&core)) || core == nullptr)
    {
      return fail(Status::Failed, "get_CoreWebView2 failed");
    }

    ICoreWebView2_17 *core17 = nullptr;
    if (FAILED(core->QueryInterface(IID_ICoreWebView2_17, reinterpret_cast<void **>(&core17))) || core17 == nullptr)
    {
      core->Release();
      return fail(Status::Unsupported, "ICoreWebView2_17 is not available; update the WebView2 runtime");
    }

    ICoreWebView2_2 *core2 = nullptr;
    if (FAILED(core->QueryInterface(IID_ICoreWebView2_2, reinterpret_cast<void **>(&core2))) || core2 == nullptr)
    {
      core17->Release();
      core->Release();
      return fail(Status::Unsupported, "ICoreWebView2_2 is not available");
    }

    ICoreWebView2Environment *env = nullptr;
    if (FAILED(core2->get_Environment(&env)) || env == nullptr)
    {
      core2->Release();
      core17->Release();
      core->Release();
      return fail(Status::Failed, "get_Environment failed");
    }

    ICoreWebView2Environment12 *env12 = nullptr;
    if (FAILED(env->QueryInterface(IID_ICoreWebView2Environment12, reinterpret_cast<void **>(&env12))) ||
        env12 == nullptr)
    {
      env->Release();
      core2->Release();
      core17->Release();
      core->Release();
      return fail(Status::Unsupported, "ICoreWebView2Environment12 is not available; update the WebView2 runtime");
    }

    ICoreWebView2SharedBuffer *shared_buffer = nullptr;
    if (FAILED(env12->CreateSharedBuffer(buffer.size(), &shared_buffer)) || shared_buffer == nullptr)
    {
      env12->Release();
      env->Release();
      core2->Release();
      core17->Release();
      core->Release();
      return fail(Status::Failed, "CreateSharedBuffer failed");
    }

    BYTE *data = nullptr;
    if (FAILED(shared_buffer->get_Buffer(&data)) || data == nullptr)
    {
      shared_buffer->Release();
      env12->Release();
      env->Release();
      core2->Release();
      core17->Release();
      core->Release();
      return fail(Status::Failed, "get_Buffer failed");
    }

    std::memcpy(data, buffer.data(), buffer.size());

    if (FAILED(core17->PostSharedBufferToScript(shared_buffer, COREWEBVIEW2_SHARED_BUFFER_ACCESS_READ_ONLY, L"\"\"")))
    {
      shared_buffer->Release();
      env12->Release();
      env->Release();
      core2->Release();
      core17->Release();
      core->Release();
      return fail(Status::Failed, "PostSharedBufferToScript failed");
    }

    shared_buffer->Release();
    env12->Release();
    env->Release();
    core2->Release();
    core17->Release();
    core->Release();

    return String{};
  }

  /* platform_stage_file_drag lives in webview_management_win64.cpp: the win64 arm
   * stages the file for the __lavista_drag__ WebResourceRequested route (WebView2
   * promotes DownloadURL into an OLE file source but refuses its file:// URLs, so
   * the SPA points DownloadURL back at the vhost and the handler serves the staged
   * file). The state and the serving handler share that TU. */

  auto platform_begin_file_drag(Window window, StringView paths_utf8) -> Result<void>
  {
    if (!is_open(window))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    HWND const hwnd = window_ptr(window)->platform.hwnd;
    if (hwnd == nullptr)
    {
      return fail(Status::InvalidState, "window has no native handle");
    }

    Vec<std::wstring> paths;
    usize start = 0;
    while (start < paths_utf8.size())
    {
      usize end = start;
      while (end < paths_utf8.size() && paths_utf8[end] != '\n')
      {
        ++end;
      }
      const usize len = end - start;
      if (len > 0)
      {
        const int wlen =
            MultiByteToWideChar(CP_UTF8, 0, paths_utf8.data() + start, static_cast<int>(len), nullptr, 0);
        if (wlen > 0)
        {
          std::wstring candidate(static_cast<usize>(wlen), L'\0');
          MultiByteToWideChar(CP_UTF8, 0, paths_utf8.data() + start, static_cast<int>(len), candidate.data(),
                              wlen);
          while (!candidate.empty() && (candidate.back() == L'\r' || candidate.back() == L'\0'))
          {
            candidate.pop_back();
          }
          // Only items that really exist go on the CF_HDROP: the shell aborts the whole
          // drop when one entry cannot be resolved, so a stale path would take the rest
          // of the selection down with it. Directories are welcome here -- copying them
          // whole is the entire point of this lane.
          if (!candidate.empty() && GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
          {
            paths.push_back(std::move(candidate));
          }
        }
      }
      start = end + 1;
    }

    if (paths.empty())
    {
      return fail(Status::NotFound, "no existing on-disk paths to drag");
    }

    {
      const std::lock_guard<std::mutex> lock(g_file_drag_mutex);
      if (g_file_drag_running)
      {
        return fail(Status::InvalidState, "a native drag is already in progress");
      }
      g_pending_file_drag = std::move(paths);
    }

    // Deferred on purpose: this runs inside a WebView2 binding callback, and DoDragDrop's
    // nested modal pump must not start until that callback is off the stack.
    if (PostMessageW(hwnd, WM_LAVISTA_BEGIN_FILE_DRAG, 0, 0) == FALSE)
    {
      const std::lock_guard<std::mutex> lock(g_file_drag_mutex);
      g_pending_file_drag.clear();
      return fail(Status::Failed, "PostMessage(WM_LAVISTA_BEGIN_FILE_DRAG) failed");
    }
    return {};
  }

  auto platform_write_clipboard_text(Window window, StringView utf8) -> Result<void>
  {
    if (!is_open(window))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    HWND const hwnd = window_ptr(window)->platform.hwnd;

    const int src_len = static_cast<int>(utf8.size());
    const int wlen = src_len > 0 ? MultiByteToWideChar(CP_UTF8, 0, utf8.data(), src_len, nullptr, 0) : 0;
    if (src_len > 0 && wlen <= 0)
    {
      return fail(Status::Failed, "Failed to convert clipboard text to UTF-16");
    }

    // CF_UNICODETEXT wants a NUL-terminated UTF-16 buffer in a moveable global.
    HGLOBAL const hmem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wlen + 1) * sizeof(wchar_t));
    if (hmem == nullptr)
    {
      return fail(Status::Failed, "GlobalAlloc for clipboard failed");
    }
    auto *const dst = static_cast<wchar_t *>(GlobalLock(hmem));
    if (dst == nullptr)
    {
      GlobalFree(hmem);
      return fail(Status::Failed, "GlobalLock for clipboard failed");
    }
    if (wlen > 0)
    {
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), src_len, dst, wlen);
    }
    dst[wlen] = L'\0';
    GlobalUnlock(hmem);

    if (OpenClipboard(hwnd) == 0)
    {
      GlobalFree(hmem);
      return fail(Status::Failed, "OpenClipboard failed");
    }
    EmptyClipboard();
    if (SetClipboardData(CF_UNICODETEXT, hmem) == nullptr)
    {
      CloseClipboard();
      GlobalFree(hmem); // ownership only transfers to the system on success
      return fail(Status::Failed, "SetClipboardData failed");
    }
    CloseClipboard();
    return {};
  }

  auto platform_read_clipboard_text(Window window, String &out_utf8) -> Result<void>
  {
    out_utf8.clear();
    if (!is_open(window))
    {
      return fail(Status::NotFound, "the window does not exist anymore");
    }
    HWND const hwnd = window_ptr(window)->platform.hwnd;

    if (IsClipboardFormatAvailable(CF_UNICODETEXT) == 0)
    {
      return {}; // no unicode text on the clipboard: empty result, not an error
    }
    if (OpenClipboard(hwnd) == 0)
    {
      return fail(Status::Failed, "OpenClipboard failed");
    }
    HANDLE const handle = GetClipboardData(CF_UNICODETEXT);
    if (handle == nullptr)
    {
      CloseClipboard();
      return {};
    }
    auto *const wtext = static_cast<const wchar_t *>(GlobalLock(handle));
    if (wtext == nullptr)
    {
      CloseClipboard();
      return fail(Status::Failed, "GlobalLock for clipboard failed");
    }
    const int u8len = WideCharToMultiByte(CP_UTF8, 0, wtext, -1, nullptr, 0, nullptr, nullptr);
    if (u8len > 1)
    {
      Vec<char> buf;
      buf.resize(static_cast<usize>(u8len));
      WideCharToMultiByte(CP_UTF8, 0, wtext, -1, buf.data(), u8len, nullptr, nullptr);
      out_utf8.assign(StringView(buf.data(), static_cast<usize>(u8len - 1))); // drop the trailing NUL
    }
    GlobalUnlock(handle);
    CloseClipboard();
    return {};
  }
} // namespace lavista::_internal
