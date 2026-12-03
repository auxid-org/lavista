# LaVista Platform Contract

> **What this is.** The specified, tested contract for LaVista's `platform_*` seam: the
> semantics, error mode, per-platform caveats, and capability class of every op family,
> plus the two cross-cutting guarantees (environment, honest absence) the seam must keep.
> It is the *live* source of truth the Platform Contract Program is building toward;
> `docs/PLATFORM-PARITY.md` (in the Axiom superproject) stays as the historical census —
> the per-op matrix and the reasons each gap is a gap. Where this file and the census
> agree, the census is the evidence; where behaviour has moved since the census, **this
> file is current** and says so.
>
> **Scope.** Contract Phase 1 (docs + additive capability API + conformance skeleton).
> This file is additive: writing it changed no behaviour. Items marked *(Phase 2/2b/2c)*
> are recorded here as the agreed target state and are **not** changed yet.
>
> Sources: `src/modules/lavista.internal.cppm` (the ~44 `platform_*` declarations, each
> with its own contract comment), `src/cpp/platform/{win64,macos,linux,fallback}/`,
> `src/modules/lavista.definitions.cppm` (`Capability`), and the census.

---

## 1. The capability API

Axiom never branches on *platform*; it branches on *capability*. `LaVista::supports(Capability)`
answers, uniformly, what the seam actually does on the running platform/session — so a
consumer writes `if (supports(FileDragOut))`, never `#if _WIN32`. Declared in
`lavista.definitions.cppm` (`enum class Capability`) and `lavista.cppm`
(`auto supports(Capability) -> bool`); implemented per platform as
`_internal::platform_supports` (each platform TU states its own honest values; the
`fallback` TU answers `false` to everything).

**Values reflect current reality, not aspiration.** A capability that is a documented
no-op or a loud failure today returns `false`.

| Capability | win64 | macos | linux | Why (one line) |
|------------|:-----:|:-----:|:-----:|----------------|
| `FileDragOut`         | ✅ | ✅ | ✅ | win: staged `CF_HDROP` + OLE drag source · mac: staged `NSPasteboard` file URLs (folders + multi-select) · linux: Phase 4a temp-copy lane — `stage_file_drag` copies each path into `<base>/axiom-dragout-<nonce>/<i>/<basename>` and the SPA points `text/uri-list` there (a MOVE relocates only the disposable copy) |
| `BinaryPostTransport` | ✅ | ❌ | ✅ | win: WebView2 shared buffer · linux: `lavista-bin` URI scheme · mac: `WKWebViewConfiguration` immutable post-creation → fails loudly (Phase 4b decision) |
| `PerWindowFrameTheme` | ✅ | ✅ | ❌ | win: `DWMWA_USE_IMMERSIVE_DARK_MODE` + `DWMWA_BORDER_COLOR` · mac: `NSWindow.appearance` (per-window) · linux: GTK offers only an app-wide dark preference, no per-window border |
| `OsColorSchemeEvents` | ✅ | ✅ | ✅ | All three raise `ColorSchemeChanged` AND answer the portable `query_color_scheme()` from the same OS source (win: theme registry + `WM_SETTINGCHANGE`; mac: `NSApp.effectiveAppearance` + accessibility options; linux: the `org.freedesktop.appearance` settings portal, GtkSettings fallback). linux degrades to "never raised" where no portal/session bus is reachable — the same honest degradation `OsResumeEvents` takes off the system bus (Phase 3b, both halves landed) |
| `OsResumeEvents`      | ✅ | ✅ | ✅ | win: `WM_POWERBROADCAST` · mac: `NSWorkspaceDidWakeNotification` · linux: logind `PrepareForSleep(false)` (degrades to "never raised" where the system bus is unreachable) |
| `WindowRaise`         | ✅ | ✅ | ⚙️ | `move_window_top` raises · **linux is runtime-gated**: `true` on X11, `false` on Wayland (the compositor may decline an unsolicited raise) |
| `EmbeddedBundle`      | ✅ | ❌ | ✅ | win: RCDATA `LAVISTA_BUNDLE` · linux: ELF-embedded image · mac: SPA served from files inside the `.app`, not an embedded image |
| `InputFocusQuery`     | ✅ | ✅ | ✅ | win: foreground `HWND` · mac: `NSWindow.isKeyWindow` · linux: X11 focus-chain (primary) + `gtk_window_is_active` (xdg activated state) on Wayland |

⚙️ = resolved from the live display backend at runtime (`gdk_display_get_default()` +
`GDK_IS_X11_DISPLAY`); every other value is a compile-time fact of the target.

### Notes on two capabilities the plan flagged as runtime-gated

* **`WindowRaise`** is genuinely runtime-gated on linux. `move_window_top` is
  `gtk_window_present()` on every backend; an X11 WM honours the raise, a Wayland
  compositor may refuse it (focus-stealing prevention). The op returns `void` with no
  channel to report a refusal, so the capability is the only honest signal — and it reads
  the session backend, not the OS.
* **`InputFocusQuery`** the plan listed as *runtime-gated under Wayland*; **current
  reality (this file) is that it is compile-time `true` on linux.** `window_has_input_focus`
  (`window_platform_linux.cpp`) uses the measured X11 focus-chain where X11 is present and
  falls back to `gtk_window_is_active()` — a *real* answer from the `xdg_toplevel`
  activated state — on Wayland and every other backend. The old blanket-`false` Wayland
  path is gone (census update 2026-08-23), so the capability exists on all linux backends
  and no runtime gate is warranted. **Doc-drift to reconcile later (not now):** the public
  doc comment on `window_has_input_focus` in `lavista.cppm` still says "Wayland … return
  false"; the code returns the real value. Correcting that comment is a behaviour-neutral
  edit best folded into a Phase 2/3 pass, not this additive phase.

### How the frontend queries it (Axiom exposure)

The host injects the capability answers into the SPA through the **existing host-bootstrap
payload** — no round-trip, no new protocol field. `main.cpp`'s `assemble_bootstrap` reads
`LaVista::supports(...)` for all eight capabilities and hands them to the bootstrap
builder, which folds them into the bootstrap **`features` map** under stable
`platform<Capability>` keys:

```
features["platformFileDragOut"]         = "supported" | "unsupported"
features["platformBinaryPostTransport"] = …
features["platformPerWindowFrameTheme"] = …
features["platformOsColorSchemeEvents"] = …
features["platformOsResumeEvents"]      = …
features["platformWindowRaise"]         = …
features["platformEmbeddedBundle"]      = …
features["platformInputFocusQuery"]     = …
```

They ride the host-feature-matrix exactly as `isDevAxiom` rides it as a non-domain fact.
This deliberately avoids a protocol-schema change: the protocol is `unknownFields:reject`,
so a *new* top-level field would need the generator + fixtures + both validators changed,
but the `features` field is a `map:enum:AxiomFeatureSupport` whose arbitrary-key contract
already admits these entries. The exposure is confined to `src/cpp`
(`axiom_bootstrap.{hpp,cpp}`, `main.cpp`). **Nothing consumes these keys yet** — additive
by design; Phase 1 is zero behaviour change.

---

## 2. Op-family contracts

Grouped as in the census matrix. For each family: **semantics**, **error mode** (how a
failure surfaces — `Result<>::fail`, a `bool`, or a `void` op with no failure channel),
**per-platform caveats**, and **capability class** (which `Capability` gates it, or
`universal` when every platform implements it for real, or `DESIGN` for an intentional,
documented no-op). Full per-op REAL/PART/STUB/DESIGN marks live in the census; this is the
*contract*, not a re-listing.

### 2.1 Displays & identity — `universal`

`platform_get_displays`, `platform_cursor_screen_point`, `platform_native_window_id`,
`platform_webview_runtime_version`, `platform_query_color_scheme`.

* **Semantics.** Query-only. `cursor_screen_point` answers the one question a web page
  cannot answer for itself (pointer position in virtual-desktop space + the display under
  it), the signal tear-out depends on. `query_color_scheme` (Phase 3b) answers the OS
  light/dark + high-contrast preference as a `ColorScheme{dark, high_contrast}` — the exact
  pair the host's `ColorSchemeChanged` listener forwards to the SPA — reading the same OS
  source the `ColorSchemeChanged` raise site (§2.6) watches, so query and event agree.
* **Error mode.** `Result<>` where a query can fail (`get_displays`, `cursor_screen_point`);
  `native_window_id` returns `0` where the backend has no stable id (Wayland, headless) —
  a documented sentinel, not a failure; `webview_runtime_version` returns `""` on failure
  or where unqueryable. `query_color_scheme` **never fails** — an unreachable preference
  source yields the safe "light, no high contrast" default (win64's longstanding behaviour,
  now portable).
* **Caveats.** mac `native_window_id` (`windowNumber`) is `0` until the window is first
  ordered in. Wayland has no global window id by design → `0`. `query_color_scheme` on linux
  reads the `org.freedesktop.appearance` settings portal, falling back to GtkSettings where
  no portal is reachable (in which case the value reflects the app's own theme preference,
  the least-bad answer with no portal — and the raise site drops to the same fallback, so
  the pair still agree).
* **Capability class.** No capability gate on the queries themselves; all REAL.
  `cursor_screen_point` fails honestly on Wayland (no global pointer query), so callers keep
  their fallback. `query_color_scheme` is always callable; whether the matching *event*
  fires is `supports(OsColorSchemeEvents)`.

### 2.2 Window lifecycle — `universal`

`platform_create_window`, `platform_show_window` / `_hide_window`, `platform_close_window`,
`platform_destroy_native`, `platform_pump_events` / `_wait_events`,
`platform_focus_window_content`, `platform_window_has_input_focus`.

* **Semantics.** Create/show/hide/close/destroy plus the run-loop pump. `close_window`
  routes through the S5 bounded-deadline vetoable-close handshake on every platform.
* **Error mode.** `Result<>` for create/show/hide/focus; `close`/`destroy`/`pump` are
  `void`/`bool` (lifecycle transitions with no user-recoverable failure).
  `window_has_input_focus` is a `bool` and **never fabricates a `true`** (see the
  honest-absence rule).
* **Caveats.** mac/linux ignore `start_maximized` inside `create_window`; the shared layer
  applies it after creation (`show_maximized_on_present`) — verified, not a gap.
* **Capability class.** `window_has_input_focus` ↔ `InputFocusQuery` (true everywhere real
  today). Everything else universal REAL.

### 2.3 Window state & geometry — `universal`, one runtime-gated op

`get_window_placement`, `set_window_position` / `_size`, `start_window_drag`,
`minimize` / `maximize` / `unmaximize` / `toggle_maximize` / `is_maximized`,
`move_window_top`, `window_is_fullscreen` / `set_fullscreen`,
`sync_window_frame_from_native`.

* **Semantics.** Geometry and window-state control. `get_window_placement` captures
  restore bounds + maximized state atomically (Win32 `GetWindowPlacement` semantics), safe
  to persist and feed back into `WindowCreateOptions`.
* **Error mode.** `Result<>` where the OS call can fail (`set_position/size`,
  `set_fullscreen`, `get_placement`); state toggles are `void`; `is_maximized` /
  `is_fullscreen` are `bool`. mac `set_fullscreen` **reports** a failed Space transition
  rather than swallowing it.
* **Caveats.** linux maximize/unmaximize wait on the toplevel-state round-trip (bounded
  1 s). **`move_window_top` on linux is `gtk_window_present()` and a Wayland compositor
  may decline the raise** — the op is `void`, so this refusal has no error channel; query
  `supports(WindowRaise)` instead.
* **Capability class.** `move_window_top` ↔ **`WindowRaise`** (runtime-gated on linux).
  Everything else universal REAL.

### 2.4 Frame & titlebar chrome — mixed

`apply_window_frame_theme`, `apply_frame_theme_to_native_handle`,
create/destroy titlebar webview, `layout_webviews`,
`set_popup_titlebar_defaults` / `sync_popup_titlebar_theme`,
`install_new_window_handler`.

* **Semantics.** Tint the native frame to follow the workbench theme; build/lay out the
  host HTML title bar; intercept `window.open`/`target=_blank` so popups become real
  native windows.
* **Error mode.** `void` (best-effort cosmetic ops; a themable-frame op no-ops where the
  toolkit has no peer). Titlebar webview create/destroy are `Result<>`.
* **Caveats.** `apply_window_frame_theme` is **DESIGN** on linux: GTK offers only an
  app-wide dark preference — there is no per-window peer of `DWMWA_BORDER_COLOR`, a toolkit
  fact, not an unfinished implementation. `apply_frame_theme_to_native_handle` is a
  DWM-only concept (DESIGN on mac/linux). `install_new_window_handler` ships `http(s)`/
  `mailto` to the OS browser and forwards other URIs to the SPA as `lavista-open-uri`.
* **Capability class.** `apply_window_frame_theme` ↔ **`PerWindowFrameTheme`**
  (win/mac true, linux false). The rest universal REAL / documented DESIGN.

### 2.5 Webview teardown & renderer death (S5 / D2) — mixed DESIGN

`prepare_content_webview_destroy`, `detach_renderer_for_forced_teardown`,
`restore_content_webview_after_failed_destroy`, the renderer-death listener seam.

* **Semantics.** Ordered teardown of the content webview and the forced-teardown escape
  hatch for a wedged renderer; a listener the embedder registers to observe renderer/
  webview content-process death.
* **Error mode.** `void`; renderer-death is a push via the registered listener (LaVista
  never calls back into embedder modules otherwise).
* **Caveats.** `detach_renderer_for_forced_teardown` is a **documented no-op** on
  mac/linux — WebKit's user-script APIs are synchronous, so nothing can wedge teardown the
  way WebView2's nested-pump path can. `restore_content_webview_after_failed_destroy` is a
  deliberate no-op on win64 (a degraded window beats leaking child-process handles).
  Renderer-death is now wired on all three (mac maps
  `webViewWebContentProcessDidTerminate:` to the generic `Crashed`).
* **Capability class.** No `supports()` entry (the DESIGN no-ops are contract, documented
  in-source); universal for the observable behaviour.

### 2.6 Native window/OS events (S5 3C) — mixed

`StateChanged`, `DisplayChanged`, `Resumed`, `ColorSchemeChanged`, via
`notify_window_state_event` / `set_window_event_listener`.

* **Semantics.** Coalesced native transitions pushed to the embedder listener. The
  listener queries whatever detail it needs; LaVista attaches no payload.
* **Error mode.** Push model, no failure channel.
* **Caveats.** `StateChanged`, `DisplayChanged`, `Resumed` are raised on all three (mac/
  linux via the platform notifications named in the census). **`ColorSchemeChanged` is now
  raised on all three too (Phase 3b, done 2026-08-23).** Both halves landed together, as
  ruled: the raise site AND the portable `query_color_scheme()` query (§2.1) read the *same*
  OS source on each platform, so the value the host re-reads when an event fires cannot
  disagree with the event — win64 the theme registry (raised on `WM_SETTINGCHANGE`
  "ImmersiveColorSet"), macOS `NSApp.effectiveAppearance` + the accessibility-display-options
  notification (raised via KVO on `effectiveAppearance` + that notification), linux the
  `org.freedesktop.appearance` settings portal (raised on its `SettingChanged`), with a
  GtkSettings fallback used by both halves where no portal is reachable. linux degrades to
  "never raised" without a portal/session bus, exactly as `Resumed` degrades off the system
  bus. The old `#if _WIN32` scheme read in `main.cpp` is deleted; the host now calls the op.
  * **Seam vs. visible follow (embedder note).** The seam's job — raise the event and answer
    `query_color_scheme()` correctly — is done on all three. The embedder (Axiom) then consumes
    it uniformly: as of contract Phase 3b-r (2026-08-23) the workbench's `IHostColorSchemeService`
    is host-backed — it seeds from the bootstrap's initial `query_color_scheme()` value (carried as
    the additive `platformColorSchemeDark`/`platformColorSchemeHighContrast` feature keys) and
    updates from this `ColorSchemeChanged` event, on all three platforms with no platform branch.
    This replaced the earlier webview-`prefers-color-scheme` (matchMedia) source, which tracked the
    OS on WebView2/WKWebView but **not** on WebKitGTK (it does not surface the
    `org.freedesktop.appearance` portal to CSS), so linux never visibly followed. With
    `window.autoDetectColorScheme` on, the workbench now re-themes from this event on every
    platform, linux included; the SPA-side value tracking the flip is gate-proven on win64+linux
    (`contract.color-scheme-spa-follow`), the visible paint remaining the manual real-gesture check.
    The default of `autoDetectColorScheme` is unchanged (off); measured/wired 2026-08-23.
* **Capability class.** `ColorSchemeChanged` ↔ **`OsColorSchemeEvents`** (all three, linux
  portal-gated at runtime); `Resumed` ↔ **`OsResumeEvents`** (all three); the rest universal.

### 2.7 Drag & drop — the sharpest divergence

External drop **IN** (capture + resolve tail), `platform_stage_file_drag`,
`platform_begin_file_drag`.

* **Semantics.** Drop-IN captures an OS file drop, resolves the real paths host-side
  against the security matrix, and dispatches one `shell.externalDrop` payload — one shared
  resolve+dispatch tail behind three platform captures (WebMessage / `NSDraggingDestination`
  / `GtkDropTarget`). Drag-**OUT** stages on-disk paths as the next native drag's payload
  (`stage_file_drag`) or starts a real OS drag source (`begin_file_drag`).
* **Error mode.** Drop-IN resolver returns `""` to reject (nothing dispatched). Drag-out
  ops are `Result<>` and, where a platform has no lane, **`fail(...)` loudly** — the
  failure is what tells the SPA to leave the page drag alone (see honest absence).
* **Caveats.**
  * Drop-**IN** is REAL on all three.
  * `stage_file_drag`: REAL on all three, but by two shapes. win64 (`DownloadURL` →
    `__lavista_drag__` served route) and mac (NSPasteboard file URLs, folders + multi-select)
    stage INTO the native drag WebKit/WebView2 already started, and RETURN their input echoed.
    **linux (Phase 4a) is the temp-copy lane:** the page's own drag reaches the desktop only
    through `text/uri-list`, and no single `effectAllowed` serves both a same-filesystem desktop
    drop (which picks MOVE and would relocate the user's file) and in-app drops. So the op hands
    the OS a URI that is **not** the workspace file: it COPIES each named path into
    `<base>/axiom-dragout-<nonce>/<i>/<basename>` (built in an `<i>.tmp` sibling then renamed, so
    the URI target only ever appears complete) and RETURNS those staged absolute paths; the SPA
    names the same `file:` URIs synchronously (the nonce is SPA-supplied — there is no synchronous
    JS→host bridge on WebKitGTK to return them at drag time) and sets them on `text/uri-list` with
    `effectAllowed` allowing MOVE. A MOVE then relocates only the disposable copy.
    * **Copy, not hardlink (ruling, Phase 4a).** Axiom saves in place (`open('w')` truncate on
      POSIX, `r+`+`ftruncate` on win — non-atomic, same inode), so a hardlinked export would be
      silently rewritten by a later save; and a drag-out is a snapshot, not a live alias. Copy is
      also uniform for same-fs, cross-fs, and directories (which cannot be hardlinked at all). The
      cost is bytes and time; correct-but-slightly-slower is the deliberate trade.
    * **Lifecycle is a reaper, never delete-on-dragend.** The temp entry must outlive an async,
      possibly out-of-process receiver, so `axiom-dragout-*` dirs older than 1h are swept at
      startup (via `drag_stage_dir`) and before each stage — never on dragend.
    * **The copy-vs-drop timing (Fable review, 2026-08-23).** The SPA names the `file:` URIs
      synchronously at `dragstart` while the host copy is fired best-effort and not awaited — so in
      principle a drop could land before the copy finishes. It does not, for realistic sizes, and
      the failure mode is benign either way:
      - **When does the receiver read the files?** GNOME Files (and any GTK target) reads
        `text/uri-list` and copies the *files* at DROP time (the source's `drag-data-get` /
        the target's read fire on release), not at `dragstart` — hundreds of ms to seconds after
        the copy was fired.
      - **When does the copy run?** The copy is fired from `dragstart` and runs on the host UI
        thread. This is **GTK4 / WebKitGTK 6.0**, whose DnD is event-driven — there is no blocking
        nested drag loop, so the GLib main context keeps iterating during the drag and the copy's
        IPC is serviced *within* the drag, not deferred to its end. A KB–MB file copies in
        single-digit ms on tmpfs (`$XDG_RUNTIME_DIR`) — orders of magnitude inside the drag window.
      - **No partial is ever exposed.** Each item is built in an `<i>.tmp` sibling and `rename`d to
        `<i>` (atomic within one filesystem), so the URI target `<i>/<basename>` either does not
        exist yet or is the *complete* copy — never a half-written file.
      - **If the copy somehow is not done at drop** (only reachable by a multi-hundred-MB source
        dragged and dropped faster than it copies): the `file:` path does not exist, the receiver
        lands nothing for that entry, and the workspace original is untouched. A benign no-op, never
        a partial, a corruption, or a moved original.
      - **Envelope.** For ordinary files (source trees, documents — KB to tens of MB) the copy
        completes with a wide margin inside any human drag; the race is not reachable. Only a
        GB-scale source dragged unusually fast can degrade, and only to "nothing lands." A
        synchronous staging channel (the macOS `install_sync_drag_stage` pattern) has **no GTK4
        equivalent for the uri-list case** — WebKitGTK delivers script messages asynchronously, and
        the host cannot write the page's `dataTransfer`; the only synchronous JS→host primitive is a
        blocking XHR, which is a heavier, less-tested mechanism than the atomic-rename guarantee it
        would replace. Ruling: ship the async copy with the atomic-rename floor; the real desktop
        drop is a manual QA check ([contract:drag-out-copy]) that confirms the end-to-end result.
  * `platform_drag_stage_dir`: NEW (Phase 4a). Returns the linux temp base (`$XDG_RUNTIME_DIR`
    or `/tmp`) and runs the reaper; the SPA queries it once at startup and caches it so it can
    name staged URIs synchronously. **win64/mac/fallback fail loudly** (no SPA-visible temp lane).
  * `begin_file_drag`: REAL on win64 (OLE `DoDragDrop`, the only platform that must take
    the whole gesture over because WebView2 gives the page no `CF_HDROP` hook). **DESIGN**
    on mac (staged pasteboard already covers folders/multi-select) and **fails** on linux
    (no host drag-source lane at all — linux uses the `stage_file_drag` temp-copy lane instead)
    — *same return value, opposite meanings*, both documented in-source.
* **Capability class.** Drag-out ↔ **`FileDragOut`** (true on all three since Phase 4a). Flipping
  `supports(FileDragOut)` on linux was the whole delivery — the SPA gates the lane on the
  capability read from the bootstrap, **no Axiom platform branch** for the enable (the uri-list
  mechanism itself is WebKitGTK-specific). This also closes **B4** (the junk
  `Dragged Text-<timestamp>` file): the SPA suppresses `text/plain` on the linux drag-out lane, so
  even a drag that stages nothing writes no junk file.

### 2.8 Clipboard & transport — mixed

`write_clipboard_text` / `read_clipboard_text`, `post_binary_data`.

* **Semantics.** OS clipboard text access; binary post pushes raw bytes to the SPA script
  environment.
* **Error mode.** `Result<>`. Clipboard failures let the SPA fall back to the browser
  clipboard API. `post_binary_data` **fails loudly** where absent.
* **Caveats.** Clipboard REAL on all three (linux: each read owns its own bounded-depth
  nested GLib loop). **`post_binary_data` is a STUB on mac** — it needs a
  `WKURLSchemeHandler` on the `WKWebViewConfiguration`, which is immutable once the view
  exists, and the main window's view is created inside the vendored webview library.
  **Nothing calls it today** — it fails loudly so the first feature built on it fails at
  the call site on mac instead of misbehaving.
* **Capability class.** `post_binary_data` ↔ **`BinaryPostTransport`** (win/linux true, mac
  false). Phase 4b is a *decision* item (fork-pin the webview creation, or contract mac
  absence permanently) — build nothing speculatively; decide when a consumer exists.

### 2.9 SPA bundle — mixed

`load_spa_bundle_into_webview`, `platform_load_embedded_bundle`.

* **Semantics.** Load the SPA into the content webview; optionally from a bundle embedded
  in the executable.
* **Error mode.** `Result<>`; `load_embedded_bundle` errors when no bundle was embedded
  (treat as "use `spa_bundle_path`").
* **Caveats.** `load_embedded_bundle` REAL on win64 (RCDATA) and linux (ELF-embedded);
  **DESIGN on mac** — darwin ships the SPA as files inside the `.app` (a packaging-lane
  choice; "fixing" it would rework mac packaging to no user-visible end).
* **Capability class.** `load_embedded_bundle` ↔ **`EmbeddedBundle`** (win/linux true, mac
  false).

### 2.10 Shell integration — `universal` (Phase 3b, done 2026-08-23)

`platform_reveal_path_in_file_manager`, `platform_open_external_target`,
`platform_move_to_trash`.

* **Semantics.** The three user-facing OS-shell verbs invoked from the SPA host bridge
  (`LaVista_ShowItemInFolder` / `LaVista_OpenExternal` / `LaVista_MoveItemToTrash`, backing
  `INativeHostService.showItemInFolder` / `openExternal` / `trash`): reveal a path in the
  desktop file manager with the item selected, open a URL/file with its OS default handler,
  and move a path to the OS trash. Moved below the seam in Phase 3b from the host's per-platform
  `#if _WIN32 / __APPLE__ / else` block — a uniform native-op family, the exact consolidation
  the seam exists for.
* **Process placement (invariant).** These MUST run in the **foreground host process** — the
  file-manager / handler window otherwise loses Windows' (and the equivalent) foreground-
  activation race to the non-foreground backend, which is why they were never routed through
  the backend. Moving below the seam keeps them in that same process: LaVista is linked into
  the host, so the ops execute in-process at the host bridge's call. Placement unchanged.
* **Error mode.** `Result<void>`. reveal/open are best-effort fire-and-forget (`{}` means
  "handed off to Explorer / the handler / the file manager", not "the handler ran"); a failure
  to even launch (no file manager, no default handler, fork failure) is an honest `fail(...)`.
  `move_to_trash` is the one member whose result the caller reports back to the renderer, so it
  is synchronous and `fail(...)`s when the trash operation is refused.
* **Per-platform.** win64: `explorer /select` · `ShellExecuteW` · `SHFileOperationW(FO_DELETE
  | FOF_ALLOWUNDO)`. macOS: `open -R` · `open` · `-[NSFileManager trashItemAtURL:]` (the Cocoa
  leaf `window_platform_macos.mm`; the reveal/open arms are plain `/usr/bin/open` in the C++
  module TU). linux: `org.freedesktop.FileManager1.ShowItems` (dbus-send, double-forked) ·
  `xdg-open` (double-forked) · `gio trash`. Each is a verbatim move of the host code it
  replaced, with the only change `bool` → `Result<void>`.
* **Capability class.** **`universal`** — every platform implements all three for real, so
  there is **no new `Capability` enum value** and no `supports()` gate: a consumer calls them
  unconditionally and takes the `Result` failure path where the OS declines. (The fallback TU,
  an unshipped unsupported-target stub, `fail(...)`s all three, per §4.)

---

## 3. Environment guarantees

The seam must keep these the same on all three platforms; a difference here is a bug, not
a divergence.

### 3.1 Stable SPA origin across launches

The SPA is served from a **stable origin** so per-workspace storage survives relaunch and
folder-open re-navigations:

* **win64:** WebView2 virtual host `https://lavista.bundle.invalid/` (`SPA_VIRTUAL_HOST_NAME`).
* **linux:** custom secure, CORS-enabled URI scheme `lavista-app://bundle`
  (`SPA_APP_SCHEME` / `SPA_APP_HOST`) — the `file://` inline loader could not carry the
  `?folder=/ws=` query the workbench needs, and its origin is fixed so storage is preserved.
* **macos:** the WKWebView origin must be equally stable across launches.

**Origin evidence / regression armor.** macOS once served the SPA from an **ephemeral**
origin that wiped `localStorage` every launch — an environment guarantee that silently held
on two platforms and not the third. Phase 2a pins this forever with a contract test (same
origin across two launches; a `localStorage` value survives relaunch) on all three
platforms. Not changed here; recorded as the target.

### 3.2 Storage durability

`localStorage` and `sessionStorage` written by the SPA must survive a relaunch on every
platform — a direct consequence of §3.1 (a stable origin is what makes the storage
partition stable). This is the invariant the Phase 2a test asserts.

### 3.3 One navigation-policy model — **implemented** (Phase 2b, done 2026-08-23)

There is now a single navigation-policy decision, `nav_policy::decide` in
`src/cpp/navigation_policy.cpp` (declared in `src/hpp/navigation_policy.hpp`). It maps a
`(url, kind)` pair — `kind` is `TopLevel` (in-place, main-frame navigation) or `NewWindow`
(window.open / target=_blank) — to exactly one `Verdict`:

| Verdict | Meaning |
|---------|---------|
| `AllowInPlace`    | let the engine proceed with the navigation in the current view |
| `OpenNativePopup` | build an auxiliary native window (blank / `about:blank` aux windows) |
| `OpenOsBrowser`   | cancel the in-app nav and hand `http(s)`/`mailto` to the OS default handler |
| `DispatchOpenUri` | forward the URI to the SPA as a `lavista-open-uri` event |
| `Deny`            | refuse (file:// drop navigation, unknown-scheme top-level) |

**Policy content** (the union of the three platforms' previously-correct behaviour):

* **TopLevel:** the SPA's own origin → `AllowInPlace`; `about:` → `AllowInPlace`; the host
  title bar's own temp `file://` document (`lavista-html-*.html`) → `AllowInPlace`; the
  backend's loopback asset routes (127.0.0.1/localhost, path under `/_axiom_webview/` or
  `/_axiom_file/`, any port) → `AllowInPlace` (the media-preview class, LaVista 0c55397);
  external `http(s)`/`mailto` → `OpenOsBrowser`; a dropped `file://` or any other scheme →
  `Deny`.
* **NewWindow:** empty / `about:blank` → `OpenNativePopup`; external `http(s)`/`mailto` →
  `OpenOsBrowser`; anything else → `DispatchOpenUri`.

The SPA origin — the one genuine per-platform input — is `platform_spa_origin_prefix()`
(win64 `https://lavista.bundle.invalid`, linux `lavista-app://`, macOS the live
`http://127.0.0.1:<spa_port>` loopback origin); every engine hook and the QA verdict
binding build their `nav_policy::Context` from it.

**Per-platform engine hooks (all reduced to feeding the shared decision):**

* **win64** — `NewWindowRequestedHandler` (NewWindow) *and*, new in 2b, a
  `NavigationStartingHandler` (TopLevel). Before 2b win64 had no top-level navigation
  policy; it relied on Chromium refusing `file:` from the `https` SPA origin. WebView2
  raises `NavigationStarting` for the main frame only (iframe loads fire
  `FrameNavigationStarting`, deliberately not hooked), so webview/media-preview iframes are
  untouched.
* **linux** (`window_platform_linux.cpp`) — the WebKitGTK `decide-policy` handler (TopLevel)
  and `on_webkit_create` (NewWindow). The old inline allow-list is gone; both now call
  `nav_policy::decide`. WebKitGTK raises `decide-policy` for main frame *and* subframes and
  this hook governs both (unchanged from before 2b) — safe because the shared policy allows
  exactly the origins a legitimate subframe uses (SPA scheme, `about:`, backend loopback
  routes), which is how the media preview keeps working.
* **macos** — `LaVistaWKNavigationDelegate` now implements
  `decidePolicyForNavigationAction` (TopLevel) in addition to
  `webViewWebContentProcessDidTerminate:`; the `LaVistaWKUIDelegate`
  `createWebViewWithConfiguration` arm is the NewWindow hook. **This is the 2b behaviour
  change on macOS:** before 2b WebKit default-allowed every navigation, so a page-initiated
  `location = http(s)://…` replaced the whole workbench; it is now policy-routed to the OS
  browser, matching win64/linux. Frame scoping is explicit and critical:
  `WKNavigationAction.targetFrame` `nil` (new-window → handled by the UI delegate) or
  non-`isMainFrame` (iframe/subframe — VS Code webviews, backend media previews) is allowed
  through untouched; only a real main-frame navigation is governed.

**Conformance.** `contract.nav-policy` (`tests/gates/contract.py`) asserts the verdicts for
a canonical URL matrix (SPA origin, backend loopback route, external https, file://,
about:blank, unknown scheme; both kinds) against `nav_policy::decide` directly via the
QA-only `LaVista_EvaluateNavPolicy` binding — `tail-only`, since the full engine capture
path cannot be driven synthetically. The `real-gesture` capture side stays the manual
`[contract:nav-policy]` check.

### 3.4 Scheme & origin naming per platform

Recorded so the contract test asserts the *right* origin per platform rather than a single
string: win64 `https://lavista.bundle.invalid`, linux `lavista-app://bundle`, macos the
WKWebView app origin. The binary transport scheme is `lavista-bin` (win64/linux).

---

## 4. The honest-absence rule

**An unsupported op fails loudly (`fail(...)`) or is a declared capability gap — never a
silent success.** A stub that returns `{}` (success) while doing nothing is a contract
violation: it tells the caller the work happened. The two honest forms are:

1. **Loud failure** — `Result<>::fail("…")` with a message that names the real reason, so
   the SPA can take its fallback path (e.g. let Chromium's own drag proceed).
2. **Declared capability gap** — `supports(Capability) == false`, so the caller never
   attempts the op in the first place.

**Recorded violator (now resolved by Phase 4a).** The plan named linux `platform_stage_file_drag`
as returning `{}` while staging nothing. It was then corrected to `fail(...)` loudly, and is now a
REAL lane: it copies each named path into `<base>/axiom-dragout-<nonce>/<i>/<basename>` and returns
the staged paths (`window_platform_linux.cpp`), so `supports(FileDragOut) == true` on linux is
honest — a supported op that genuinely stages. When it cannot stage (nothing existed, or every copy
failed) it still `fail`s loudly rather than claiming a phantom success; the contract gate drives
both a real-file success (with an on-disk copy proof) and the reaper.

**Phase 2c sweep — done, 2026-08-23 (fixed).** The whole seam (win64/macos/linux/fallback)
was re-grepped for any *other* silent-success stub the census missed. **None found.** Every
op that backs an absent capability fails loudly: mac `post_binary_data` → `fail(...)`, mac
and linux `begin_file_drag` → `fail(...)`, linux `stage_file_drag` → `fail(...)`, and mac
`load_embedded_bundle` → `fail(...)`. The remaining `void`-returning no-ops
(`detach_renderer_for_forced_teardown` on mac/linux, `restore_content_webview_after_failed_destroy`
on win64/linux, `apply_frame_theme_to_native_handle` on mac/linux) are the documented
by-design no-ops in `docs/PLATFORM-PARITY.md` — they carry no failure channel and promise
no effect, so they are not violators. The specific violator the plan called out
(linux `stage_file_drag`) is **fixed**; the census-review comment nit (a stale
"same shape as darwin" doc-comment on that op) was corrected in the same pass.

The conformance suite (§5) asserts this rule directly: for a capability reported absent, it
asserts the op **fails**, and treats a silent success as a gate failure.

---

## 5. Conformance & the `tail-only` / `real-gesture` tags

The `contract` gate profile (`tests/gates/contract.py`, driven via
`gates-manager.py gate contract`) drives every reachable op on the live platform and
asserts this contract — including that absent capabilities fail honestly. Every check
carries one of two tags:

* **`tail-only`** — the check drives the programmatic *tail* (a JS binding / adapter
  injection → host → OS) but skips any real input *capture*. It proves dispatch and the
  outbound op's OS effect; it can never prove that a real user gesture would be captured
  and routed. This is the `external-drop-inject` lesson (opus5 todo §G): five green ladders
  missed a capture bug because injection enters the same resolve+dispatch tail a real drop
  uses and *only* skips the physical gesture + OS→path hop.
* **`real-gesture`** — the check requires a genuine (or synthesised-and-OS-captured) input
  gesture that exercises the capture path a `tail-only` check cannot fake.

**Checks that cannot be driven synthetically on the current platform are emitted into the
manual-QA checklist generator (`tools/make-manual-qa.py`), never silently skipped.** Win32
has synth-input; linux XTEST cannot drive GTK DND — a `real-gesture` check with no synthetic
driver becomes a tagged item in `docs/MANUAL-QA-CHECKLIST.md` (the generator's single
source of truth), and the gate refuses to pass while an untagged/undocumented one exists.

Phase 1 ships the *skeleton*: the harness, the tags, and an initial passing set on win64.
Full tri-platform runs land at the Wave 2 checkpoint. Phase 5 joins the `contract` profile
to the release ladder (standard → performance → stress → external → **contract** →
licensing → soak-last).

---

## 6. Enforcement (contract Phase 5)

Two automated guards keep the seam airtight, plus the ladder placement above.

### 6.1 The `platform-conditionals` source gate

A static gate (`tests/gates/platform_conditionals.py`, module id `platform-conditionals`,
in the superproject) fails **any new platform conditional above the seam** that is not in a
blessed-list. It scans two scopes:

* **LaVista-linking host TUs** under `src/cpp` — `main.cpp`, `test_adapter.hpp`, and any
  other host TU — for preprocessor directives keyed on `_WIN32` / `__APPLE__` / `__linux__`
  and the like (include-hygiene guards such as `WIN32_LEAN_AND_MEAN` are not conditionals
  and are not counted). The separate helper executables — `crash_watcher/`,
  `axiom_ai_local/`, `axiom_native/`, `axiom_protocol/`, `axiom_backend_main.cpp` — do **not**
  link LaVista (the seam is unreachable from them), so they are blessed **wholesale by path
  prefix** and not scanned.
* **Axiom-owned SPA TypeScript** (basename contains `axiom`/`lavista`, a path under
  `lavistaHost/`, or the `standalone.main.ts` / `workbench.lavista.main.ts` entry seams) for
  branches on `isWindows` / `isMacintosh` / `isLinux` / `process.platform`. Inherited upstream
  VS Code is out of scope.

The gate runs inside the `standard` profile (stage 1 of the ladder) and is registered in the
runner's `SOURCE_GATE_MODULES` allow-list. On a violation it points the author at this file
and at `LaVista::supports(Capability)` — the remedy is to move the op below the seam and
branch on capability, not platform.

### 6.2 The blessed-list, and how to bless a new site

The blessed-list is `tests/gates/platform_conditional_blessed.json`. It is **not** a list of
line numbers (which rot on every edit above them): each entry is keyed by
`(file, normalized-conditional-signature)` with a **count** and a one-line **justification**.
The signature is the whitespace-normalized directive text (`if defined(_WIN32)`) or the SPA
platform identifier (`isWindows`). This makes it robust in both directions:

* **Line drift** — moving a blessed site up or down the file does not change its signature or
  count, so unrelated edits never trip the gate.
* **Material change** — rewriting a blessed conditional (`_WIN32` → `__linux__`, or adding
  `&& defined(NDEBUG)`) changes its signature; the old signature's count drops and the new,
  unblessed one fails. The change is surfaced for review, not waved through.
* **New leak** — the (N+1)th occurrence of a signature, or a brand-new signature/file, has no
  blessed budget and fails.

The baseline is exactly the **(c) blessed host-level** rows of the Phase-3a appendix below
(process/packaging/OS-integration in the host; the QA test-adapter; the two intrinsic-string
SPA sites). To **bless a new site**: add or bump its `(file, signature)` count in the JSON
**with a justification** stating why it is legitimately host-level and not a seam leak. That
edit is visible in the pull request — the same review bar the appendix set. Removing a blessed
site (closing a leak) only lowers a count and never fails the gate.

---

## Appendix: Axiom-side platform-conditional triage (Phase 3a)

> **What this is.** Contract Phase 3a (`.agents/fable/platform-contract-plan.md`): the
> complete enumeration and classification of every platform-conditional site *above the
> LaVista seam* in Axiom's own host and SPA code. Analysis only — no behaviour changed and
> no code moved by writing this; the table is the review artifact that Phase 3b's moves are
> approved against. Each site is exactly one of:
> **(a) move-below-seam** — should become or join a LaVista `platform_*` op;
> **(b) capability-query** — should branch on `LaVista::supports(<Capability>)`;
> **(c) blessed host-level** — process/packaging/OS-integration that legitimately lives in
> the host, kept with a one-line justification.
>
> **HEAD:** Axiom superproject `1d6d5d19e256bec7e3fb271109dce3e8b83f2ed9`. Line numbers are
> from that commit. LaVista submodule is at `de51e4e` (the Phase 1 contract) plus this
> appendix.

### Scope & the boundary drawn

* **`src/cpp/main.cpp`** (the main host TU) and **`src/cpp/test_adapter.hpp`** (the QA
  test-adapter, compiled into the main host under `AXIOM_TEST_ADAPTER`) are listed at
  **per-site** granularity — this is the process that links LaVista and actually consumes
  the seam, so it is the true triage target.
* **Axiom-specific SPA branches** — TypeScript that branches on `isWindows` /
  `isMacintosh` / `isLinux` in **Axiom's own** frontend code. The boundary drawn: a file is
  "Axiom's own" iff its basename contains `axiom`/`lavista` **or** it is an Axiom-authored
  entry/seam (`standalone.main.ts`, `workbench.lavista.main.ts`, `lavistaHost/*`,
  `standalone*` services). Everything else under `axiom/frontend/src/vs/**` is inherited
  upstream VS Code and out of scope. Of ~178 files in the fork that branch on platform,
  exactly **two Axiom-owned files** carry an Axiom-written platform branch
  (`axiomActivate.ts`, `axiomAIWorkspaceContext.ts`). `vs/editor/standalone/browser/
  standaloneServices.ts` matched the name glob but is **upstream Monaco**, not Axiom's
  standalone workbench — excluded. The Axiom drag/drop and host-bridge SPA files
  (`lavistaHostDragOut.ts`, `lavistaExternalDrop*.ts`, `lavistaHostServiceImpl.ts`,
  `axiomBootstrap.ts`) carry **zero** platform branches — they already route through the
  host, which is the intended end state.
* **Separate helper executables / the native addon** — `crash_watcher/*` (standalone
  watcher process), `axiom_ai_local/*` (FIM/embedding worker), `axiom_backend_main.cpp`
  (Node backend host), `axiom_native/*` (the `axiom_native.node` N-API addon in the backend
  process) — **do not link LaVista at all**, so the seam is not even reachable from them and
  every conditional there can only be **(c)**. They are enumerated completely but at
  **per-file** granularity (line ranges given, nothing hidden) rather than per-primitive,
  because per-primitive rows for `CreateFileW`-vs-`open` and CSPRNG/timestamp shims are
  noise for a *seam* triage. This compression is deliberate and is the only place per-site
  rows are collapsed.

### (a) move-below-seam

| File:Line | Snippet gist | Class | Target op / Capability / Justification | Move |
|-----------|--------------|:-----:|----------------------------------------|:----:|
| `src/cpp/main.cpp:5082` | ~~`#if defined(_WIN32)` — `ColorSchemeChanged` case reads registry `AppsUseLightTheme` + `SPI_GETHIGHCONTRAST`; off-Windows answers "light, no high-contrast" unconditionally~~ | a | **✅ MOVED (Phase 3b, 2026-08-23).** The `#if _WIN32` block is deleted; the case now calls `LaVista::query_color_scheme()`. win64 registry read moved verbatim below the seam; linux (`org.freedesktop.appearance` portal, GtkSettings fallback) + macOS (`NSApp.effectiveAppearance` + accessibility options) implemented; the backed-out raise sites restored (linux) / added (mac) in the same LaVista commit. `supports(OsColorSchemeEvents)` now true on all three. | ✅ |
| `src/cpp/main.cpp:2685` | ~~`#if defined(_WIN32)` — `reveal_in_explorer` (`explorer /select`), `open_external_target` (`ShellExecuteW`), `move_target_to_trash` (`SHFileOperation`)~~ | a | **✅ MOVED (Phase 3b, 2026-08-23).** New **shell-integration op family** (`platform_reveal_path_in_file_manager`, `platform_open_external_target`, `platform_move_to_trash`), capability class `universal` (§2.10). Approved (a) at Checkpoint 3a. The host `#if _WIN32 / __APPLE__ / else` block is deleted; the three `LaVista_*` bindings call the seam ops. `bool` → `Result<void>`; process placement unchanged (foreground host). | ✅ |
| `src/cpp/main.cpp:2779` | ~~`#elif defined(__APPLE__)` — mac arm of the same three: reveal via `open -R`, open via `open`, trash via `NSFileManager` (in `host_shell_macos.mm`)~~ | a | **✅ MOVED (Phase 3b, 2026-08-23).** Same family; mac reveal/open moved into `window_platform_macos.cpp` (plain `/usr/bin/open` fork), the NSFileManager trash moved into LaVista's `window_platform_macos.mm` (`lavista_macos_move_to_trash`). The host `host_shell_macos.mm` no longer carries trash — it keeps only the run-loop autorelease-pool bracket (blessed (c)). mac **compile-pending** (Checkpoint-2 Aqua debt), written against the established pattern. | ✅ |
| `src/cpp/main.cpp:6109` | ~~`#if defined(_WIN32)` — test-adapter `focus` verb raises via raw `ShowWindow(SW_RESTORE)`+`SetForegroundWindow`; the POSIX arm already calls `LaVista::show_window`~~ | a | **✅ MOVED (Phase 3b, 2026-08-23).** The raw Win32 block and both `#if`s are deleted; both arms now run the identical seam path `LaVista::show_window` + `focus_window_content`. **Used `show_window` (what the POSIX arm uses), NOT the `move_window_top` this row originally named:** on win64 `platform_show_window` calls `SetForegroundWindow` and so preserves the foreground-activation the driven gates depend on, whereas `move_window_top` is `SetWindowPos(HWND_TOP)` (z-order only, no activation) and would have DROPPED foreground — the executor's foreground caution. Test-adapter-scoped (compiled out of release). | ✅ |
| `src/cpp/main.cpp:3490` | `#if defined(_WIN32)` — `host_user_locale()` via `GetUserDefaultLocaleName`; POSIX else returns `"en-US"` | a | **Borderline/optional.** Propose `platform_query_user_locale()` — a query op parallel to `platform_webview_runtime_version`, so the POSIX stub becomes a real answer. Could defensibly stay (c) as a trivial host query; flagged as low-priority. | S |

### (b) capability-query

| File:Line | Snippet gist | Class | Target op / Capability / Justification | Move |
|-----------|--------------|:-----:|----------------------------------------|:----:|
| `src/cpp/main.cpp:6141` | ~~`#if defined(_WIN32)` — focus-completion JSON: POSIX appends `compositorConfirmed` from `window_has_input_focus`, Win32 omits it~~ | b | **✅ MOVED (Phase 3b, 2026-08-23).** Folded into the `:6109` unification: `compositorConfirmed` is now emitted on every platform, gated by `supports(InputFocusQuery)` (universally-real today) rather than by `#if` — the seam's first real `supports()` consumer. Test-adapter-scoped. | ✅ |

### (c) blessed host-level

#### Main host process — `src/cpp/main.cpp` (links LaVista)

| File:Line | Snippet gist | Class | Justification |
|-----------|--------------|:-----:|---------------|
| `main.cpp:88` | `__APPLE__` — `AXIOM_SHUTDOWN_TRACE` macros → unbuffered stderr on darwin | c | Darwin-only shutdown-crash diagnostics; no seam. |
| `main.cpp:101` | `!_WIN32` — include `crash_watcher/supervisor.hpp` | c | Include selection for the POSIX crash supervisor. |
| `main.cpp:108` | `_WIN32` — include `windows.h`/`shellapi`/`shlobj`/`shobjidl`, link shell32 | c | Platform header includes. |
| `main.cpp:115` | `_WIN32`+`NDEBUG` — include `<io.h>` for release stdio handles | c | Platform header include. |
| `main.cpp:133` | `__linux__` — include `<sys/prctl.h>` | c | Platform header include. |
| `main.cpp:136` | `__APPLE__` — include `<pthread.h>` (`pthread_setname_np`) | c | Platform header include. |
| `main.cpp:139` | `__APPLE__` — include `mach-o/dyld.h` + extern decls for LaVista mac run-loop wake / autorelease pool | c | Include + extern decls of already-linked LaVista exports. |
| `main.cpp:159` | `__linux__` — extern `g_set_application_name`/`g_set_prgname`/`g_main_context_wakeup` | c | Extern decls against the already-linked GLib; app-identity + run-loop. |
| `main.cpp:245` | `__APPLE__` — `ScopedAutoreleasePool` push/pop per pump iteration | c | AppKit run-loop hygiene for the hand-driven loop; process-level. |
| `main.cpp:266` | `__APPLE__` — prepend `"[Beta] "` to window title | c | Darwin build-identity marker (beta channel). |
| `main.cpp:275` | `_WIN32` — env/appdata-override/resource-path helpers + AUMID taskbar identity | c | Packaging paths + Windows app-identity. |
| `main.cpp:540` | `_WIN32`+`NDEBUG` — per-launch log dir + `freopen` stdout/stderr redirect | c | Release log-redirect; host-process. |
| `main.cpp:772` | `!_WIN32` — POSIX env/appdata-override helpers | c | Packaging paths. |
| `main.cpp:791` | `!_WIN32`+`NDEBUG` — POSIX release log dir + redirect | c | Release log-redirect. |
| `main.cpp:808` | `__APPLE__` — `~/Library/Application Support` vs `~/.config` log base | c | Packaging paths. |
| `main.cpp:1032` | `__linux__` — `is_terminal_launch`/`detach_terminal_launch` (fork+setsid) | c | Terminal-launch detach; process. |
| `main.cpp:1114` | `_WIN32` (in NDEBUG) — `flush_release_log_to_disk` via `FlushFileBuffers` | c | Log-flush primitive. |
| `main.cpp:1225` | `_WIN32` — `spawn_new_axiom_instance` via `CreateProcessW DETACHED_PROCESS` | c | Relaunch; process. |
| `main.cpp:1248` | `__linux__`\|\|`__APPLE__` — POSIX relaunch double-fork+setsid+execl | c | Relaunch; process. |
| `main.cpp:1256` | `__APPLE__` — resolve own exe via `_NSGetExecutablePath` for relaunch | c | Exe resolution; packaging. |
| `main.cpp:1327` | `_WIN32` — backend stdout `ReadFile` drain + job-object launch class | c | Backend-process launch; process. |
| `main.cpp:1580` | `__APPLE__` — `executable_dir` via `_NSGetExecutablePath` | c | Packaging paths. |
| `main.cpp:1624` | `__APPLE__` — `self_executable_path` via `_NSGetExecutablePath` | c | Packaging paths. |
| `main.cpp:1704` | `__APPLE__` — probe `Contents/Resources` when run from `.app` | c | `.app` bundle layout; packaging. |
| `main.cpp:1867` | `__linux__` — `prctl(PR_SET_PDEATHSIG)` + parent re-check in backend child | c | Backend lifecycle; process. |
| `main.cpp:1962` | `__linux__` — `prctl(PR_SET_NAME,"axiom-watchdog")` | c | Process naming. |
| `main.cpp:1964` | `__APPLE__` — `pthread_setname_np("axiom-watchdog")` | c | Thread naming. |
| `main.cpp:2197` | `_WIN32` — `utf16_to_utf8` + `build_spa_query_from_args` (`CommandLineToArgvW`) | c | CLI-arg parsing; process. |
| `main.cpp:3555` | `__APPLE__` — bootstrap `platform="darwin"` (else `"win32"`) reported to SPA | c | App-identity fact; this is *how the SPA learns the platform* without branching in C++. |
| `main.cpp:3573` | `__APPLE__` — bootstrap `renderer_engine="wkwebview"` (else `"webview2"`) | c | Renderer-identity fact reported to SPA. |
| `main.cpp:3807` | `_WIN32` — `GetCurrentProcessId` (else `getpid`) into test-adapter launch nonce | c | PID for QA nonce; process. |
| `main.cpp:3824` | `_WIN32` — window-state.json persistence + named-mutex/pipe single-instance CLI (else flock/UNIX-socket) | c | Single-instance + state-file persistence; host-process. |
| `main.cpp:4207` | `__APPLE__` — `config_base_dir` (`~/Library` vs `$XDG_CONFIG_HOME`) | c | Config paths; packaging. |
| `main.cpp:4329` | `__APPLE__` — `instance_runtime_dir` (config-base vs `$XDG_RUNTIME_DIR`) | c | Runtime paths; packaging. |
| `main.cpp:4408` | `__APPLE__` — test-adapter socket forced to `/tmp` (104-byte `sun_path`) | c | CLI-socket path limit; process. |
| `main.cpp:4605` | `__linux__` — `prctl(PR_SET_NAME,"axiom-test-watch")` | c | Process naming (QA). |
| `main.cpp:4607` | `__APPLE__` — `pthread_setname_np("axiom-test-watch")` | c | Thread naming (QA). |
| `main.cpp:4793` | `__linux__` — `g_main_context_wakeup(nullptr)` after CLI-handoff push | c | Run-loop wake; process. |
| `main.cpp:4804` | `__APPLE__` — `lavista_macos_wake_run_loop()` after CLI push | c | Run-loop wake; already uses a LaVista export where one is needed. |
| `main.cpp:4911` | `!_WIN32` — POSIX signal handlers (SIGINT/SIGTERM/SIGPIPE) | c | Signal handling; process. |
| `main.cpp:4925` | `__linux__` — `sanitize_inherited_snap_desktop_environment` | c | Launch-env sanitize before GTK init; process. |
| `main.cpp:5156` | `!_WIN32`+`AXIOM_TEST_ADAPTER` — POSIX test-adapter artifact cleanup + liveness watchdog | c | QA test-adapter lifecycle; process. |
| `main.cpp:5465` | `!_WIN32` — `install_signal_handlers()` + set `AXIOM_APP_ROOT` | c | Signal install + bootstrap env; process. |
| `main.cpp:5496` | `_WIN32` — named-pipe test-adapter listener (else UNIX socket) | c | QA transport; process. |
| `main.cpp:5581` | `_WIN32` — clear `VSCODE_ESM_*`/`PARENT_PID` before backend spawn | c | Backend launch env; process. |
| `main.cpp:5893` | `_WIN32` — `native_handle` returns `HWND` (test-adapter helper) | c | QA diagnostic — HWND is a Win-only handle concept. |
| `main.cpp:5926` | `_WIN32` — `GetCurrentProcessId` (else `getpid`) for ping | c | QA process-id diagnostic. |
| `main.cpp:5974` | `_WIN32` — add `nativeHandle`/`hwnd` to test-adapter windows listing | c | QA diagnostic handle in listing. |
| `main.cpp:5998` | `_WIN32` — `widen_utf8` for drop-inject: `MultiByteToWideChar` vs manual UTF-32 | c | Encoding shim (wchar_t is 16-bit on Win, UTF-32 on POSIX) — intrinsic language/platform fact, no seam op. |
| `main.cpp:6562` | `_WIN32` — `axiom_symbolization_drill_crash` (`RaiseException`) | c | Crash-symbolization self-test; diagnostics. |
| `main.cpp:6612` | `!_WIN32`+`AXIOM_TEST_ADAPTER` — `main()` early self-exec watchdog dispatch | c | Main-entry bootstrap; process. |
| `main.cpp:6626` | `!_WIN32`+`NDEBUG` — declare POSIX `release_log_path` | c | Log-redirect declaration; process. |
| `main.cpp:6631` | `_WIN32`+`NDEBUG` — crash-watcher `Session` + stdout redirect + arm watcher | c | Crash-watcher arming + log-redirect. |
| `main.cpp:6654` | `!_WIN32` — POSIX main log-redirect / line-buffer / banner | c | Log-redirect; process. |
| `main.cpp:6656` | `__linux__` — terminal-launch background detach unless `--foreground` | c | Terminal detach; process. |
| `main.cpp:6686` | `_WIN32`+`!NDEBUG` — debug keep-terminal + build banner | c | Banner/log; process. |
| `main.cpp:6690` | `!_WIN32`+`NDEBUG` — POSIX crash-watcher `Supervisor` armed | c | Crash-watcher arming. |
| `main.cpp:6720` | `__linux__` — snap-env sanitize + `g_set_prgname`/`g_set_application_name("Axiom")` | c | App identity; process. |
| `main.cpp:6725` | `_WIN32` — symbolization drill + `set_app_user_model_id()` taskbar identity | c | App identity; process. |

#### QA test-adapter — `src/cpp/test_adapter.hpp` (in main host, `AXIOM_TEST_ADAPTER` only)

| File:Line | Snippet gist | Class | Justification |
|-----------|--------------|:-----:|---------------|
| `test_adapter.hpp:75` | `_WIN32` — include `windows.h` vs POSIX socket/fcntl headers | c | Platform header includes. |
| `test_adapter.hpp:92` | `__APPLE__` — include `ApplicationServices` (CGEvent/TCC) vs glib+X11/XTest | c | Platform header includes for input synthesis. |
| `test_adapter.hpp:356` | `_WIN32` — Windows input synthesis (`SendInput`) + named-pipe region | c | QA synthetic input — no product seam exists for injecting OS input (a test concern by design). |
| `test_adapter.hpp:683` | `__APPLE__` — darwin `CGEvent` input synthesis, else Linux XTEST | c | QA synthetic input; test-only. |
| `test_adapter.hpp:2078` | `__APPLE__` — `lavista_macos_wake_run_loop` vs `g_main_context_wakeup` | c | Run-loop wake (mirrors `main.cpp:4793/4804`); uses the LaVista export where needed. |
| `test_adapter.hpp:2204` | `__linux__`+`SOCK_CLOEXEC` — `accept4(SOCK_CLOEXEC)` | c | FD-hygiene primitive; process. |
| `test_adapter.hpp:2217` | `!(__linux__ && SOCK_CLOEXEC)` — `fcntl FD_CLOEXEC` on accepted socket | c | FD-hygiene fallback; process. |
| `test_adapter.hpp:2340` | `_WIN32` — `window_is_foreground` via `GetForegroundWindow` | c | Independent OS foreground cross-check for the QA harness — deliberately bypasses the seam it validates (do not test LaVista's focus using LaVista). |
| `test_adapter.hpp:2348` | `__APPLE__` — `window_is_foreground` darwin arm, else X11 | c | Same independent cross-check, mac/linux arms. |
| `test_adapter.hpp:2370` | `!_WIN32`+`__APPLE__` — `input_synthesis_available` (darwin needs Accessibility trust) | c | QA capability probe for synthetic input; test-only. |
| `test_adapter.hpp:2424` | `_WIN32` — `send_click_to`: HWND cast vs native handle | c | QA synthetic input targeting; test-only. |
| `test_adapter.hpp:2438` | `!_WIN32`+`__APPLE__` — `send_drag_to` darwin drag synthesis, else unsupported | c | QA synthetic drag; test-only (Win32 has synth-input, XTEST cannot drive GTK DND — the `real-gesture` gap §5). |

#### Axiom SPA — Axiom-owned frontend TypeScript

| File:Line | Snippet gist | Class | Justification |
|-----------|--------------|:-----:|---------------|
| `axiom/frontend/src/vs/workbench/browser/actions/axiomActivate.ts:136` | `isWindowsPlatform: isWindows` passed into `deliverProUpgrade` (Pro-activation delivery) | c | License-activation delivery UX (updater/relaunch differs by OS); not a native seam op, and already structured as a testable parameter (the delivery fn takes the flag, not the global — contract-testable). |
| `axiom/frontend/src/vs/workbench/contrib/axiomAI/browser/axiomAIWorkspaceContext.ts:21` | `folder.uri.fsPath.replace(..., isWindows ? '\\' : '/')` + `if (isWindows \|\| isMacintosh)` lower-case fold for the workspace-root id | c | Intrinsic filesystem string semantics (path separator + case-insensitive fold); computed in-SPA everywhere, backed by the backend's authoritative canonical id. No native op to move to. |

#### Separate helper executables / native addon — do **not** link LaVista (per-file; all (c))

| File (sites) | Line range | Concern classes | Justification |
|--------------|-----------|-----------------|---------------|
| `src/cpp/axiom_backend_main.cpp` (9) | 36, 49, 81, 151, 182, 240, 289, 316, 347 | includes; exe-dir resolution; RCDATA/ELF embedded-bundle load; app-root/exe-role/runtime env-set | Node backend host (`axiom-backend`/exthost role); a distinct process that never links LaVista. All packaging/paths/env. |
| `src/cpp/axiom_native/axiom_native.cpp` (4) | 45, 57, 298, 340 | mach includes; DPAPI export forward-decl; `host_available_memory_bytes` (mach vs `/proc`); register DPAPI on win | N-API addon in the backend process; system-stat + Win-only DPAPI. Not a UI/window seam concern. |
| `src/cpp/axiom_native/axiom_terminal.cpp` (2) | 31, 44 | POSIX pty includes; Windows ConPTY vs POSIX `forkpty` | Terminal backend in the addon; inherent pty-vs-ConPTY OS primitive. |
| `src/cpp/axiom_ai_local/main.cpp` (2) | 18, 29 | binary-stdio includes; `_setmode` binary stdin/stdout vs ignore SIGPIPE | Standalone FIM/embedding worker; stdio-mode primitive. |
| `src/cpp/axiom_ai_local/protocol.cpp` (1) | 387 | `tmpfile_s` vs `std::tmpfile` self-test | Worker self-test tempfile shim. |
| `src/cpp/crash_watcher/core.hpp` (3) | 21, 41, 209 | `WatcherPath` typedef (wstring/string); `PATH_SEPARATORS`; `utf8_to_wide` decl | Standalone watcher; wide-vs-narrow path typing. |
| `src/cpp/crash_watcher/core.cpp` (16) | 3, 603, 902, 984, 1060, 1074, 1131, 1169, 1171, 1202, 1260, 1277, 1326, 1362, 1449, 1555 | includes; file-IO (`CreateFileW` vs `open`); CSPRNG (`BCryptGenRandom`/`getentropy`/`getrandom`); timestamp; `native_platform()` string; dir-enum; mtime; UTF-16 convert | Standalone watcher; OS primitives with no LaVista access. `native_platform()` (1169/1171) is the watcher's own identity string. |
| `src/cpp/crash_watcher/launcher.hpp` / `launcher.cpp` (2) | 3 / 3 | entire files `_WIN32` — Windows `Session` that arms the watcher process | Win-only arming shim compiled into the main host; POSIX peer is `supervisor.cpp`. |
| `src/cpp/crash_watcher/supervisor.cpp` (2) | 3, 32 | POSIX includes; Windows no-op vs POSIX fork/exec supervisor | POSIX fork-supervisor arming shim (host side). |
| `src/cpp/crash_watcher/main.cpp` (1) | 4 | entire file `_WIN32` — Win32 crash-watcher GUI (window class, DWM, tray) | Standalone watcher UI, Win arm. |
| `src/cpp/crash_watcher/main_posix.cpp` (1) | 19 | entire file `!_WIN32` — POSIX watcher entry | Standalone watcher UI, POSIX arm. |
| `src/cpp/crash_watcher/window_cocoa.mm` (1) | 24 | entire file `__APPLE__` — Cocoa watcher window | Standalone watcher UI, mac arm. |
| `src/cpp/crash_watcher/window_gtk.cpp` (1) | 12 | entire file `!_WIN32` — GTK watcher window | Standalone watcher UI, linux arm. |
| `src/cpp/crash_watcher/transport.cpp` (1) | 3 | WinHTTP HTTPS upload vs POSIX fork/exec curl | Standalone watcher crash-report upload; OS HTTP primitive. |

### Counts per class

| Class | main.cpp | test_adapter.hpp | SPA | helper exes | **Total** |
|-------|:-------:|:----------------:|:---:|:-----------:|:---------:|
| **(a) move-below-seam** | 5 | 0 | 0 | 0 | **5** |
| **(b) capability-query** | 1 | 0 | 0 | 0 | **1** |
| **(c) blessed host-level** | 59 | 12 | 2 | 42 | **115** |
| **Total sites** | **65** | **12** | **2** | **42** | **121** |

(`main.cpp` recount: **65** platform-keyed `#if/#elif` sites — the plan's "51" was an
earlier approximate count; the delta is mostly the crash-watcher/log-redirect and
test-adapter transport blocks added since. helper-exe count is per-file-collapsed = 42
underlying sites across 14 files.)

### Proposed new ops / capabilities (for Phase 3b review)

* **`platform_query_color_scheme()`** *(op, new)* — flagship; win registry / linux
  GtkSettings / mac `NSApp.effectiveAppearance`. Replaces `main.cpp:5082`, unblocks
  `OsColorSchemeEvents` and the backed-out raise sites. Already in plan Phase 3b.
* **Shell-integration op family** *(ops, new)* — `platform_reveal_path_in_file_manager`,
  `platform_open_external_target`, `platform_move_to_trash`. Replaces `main.cpp:2685/2779`
  and folds the trash arm of `host_shell_macos.mm` below the seam. ~~**Contentious**~~
  **✅ APPROVED (a) at Checkpoint 3a and DONE (Phase 3b, 2026-08-23)** — see §2.10, capability
  class `universal` (no new `Capability`).
* **`platform_query_user_locale()`** *(op, new, low-priority)* — replaces `main.cpp:3490`;
  a trivial query op, optional. May stay (c).
* **No new `Capability` enum value is required.** The one (b) site (`main.cpp:6141`) is
  covered by the existing **`InputFocusQuery`** capability (and could simply become
  unconditional, since `window_has_input_focus` is now universally real).
* **Reuse of existing ops (no new op) for `main.cpp:6109`** — ✅ DONE (Phase 3b): both arms
  call `platform_show_window` + `platform_focus_window_content` (mirroring the POSIX arm).
  Used `show_window`, not `move_window_top`: `show_window` foregrounds on win64
  (`SetForegroundWindow`), which the driven gates depend on; `move_window_top` is z-order-only.

### Notable / contentious classifications (reviewer attention)

1. **Shell integration `:2685/:2779` as (a)** is the one substantive judgement call. It is a
   clean uniform-native-op family (strong (a)), yet OS shell-integration is listed among the
   plan's non-goals (argues (c)). Called (a) here on the contract's "never branch on
   platform" thesis; flagged for an explicit ruling.
2. **The host layer is overwhelmingly (c), and that is the honest finding** — of 121 sites,
   only 6 are (a)/(b). The main-host platform branches are almost entirely legitimate
   process/packaging/OS-integration (paths, single-instance, crash-watcher, signals, launch,
   log-redirect, app-identity). The seam leaks are few and specific: the colour-scheme
   query, shell integration, and the test-adapter focus verb.
3. **The capability-query pattern's natural home is the SPA, which today carries ~zero
   platform branches.** The only (b) site is in C++ test-adapter code. This matches the
   Phase 1 note that "nothing consumes these keys yet" — the `platform*` bootstrap features
   are exposed but unread. Phase 3b/4 will create the first real `supports()` consumers.
4. **Test-adapter foreground checks (`test_adapter.hpp:2340/2348`) are intentionally (c),
   not (a)** — a QA harness that validates the focus seam must confirm foreground via an
   independent OS query, not via the very op under test. This is the inverse of `:6109`,
   where the *action* (not a verification) is what leaks.
5. **Separate helper executables never reach the seam** — `crash_watcher`, `axiom_ai_local`,
   `axiom_backend_main`, `axiom_native` do not link LaVista, so their 42 conditionals are
   categorically (c). Enforcement (Phase 5 `boundaries.py`) should scope the
   "no new platform conditional" gate to LaVista-linking Axiom code (main host TU + SPA) and
   blessed-list these helpers wholesale, or it will fire on unavoidable OS primitives.
