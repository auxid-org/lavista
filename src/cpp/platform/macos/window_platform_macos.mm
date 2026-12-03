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

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <objc/runtime.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "window_platform_macos.hpp"
#include <navigation_policy.hpp> // the single navigation-policy decision (contract Phase 2b)

namespace
{
  // Subtype stamped on the application-defined event lavista_macos_wake_run_loop
  // posts. Nothing reads it -- the event's only job is to make
  // nextEventMatchingMask return -- but a distinct value keeps it identifiable in
  // an event trace and keeps it from colliding with AppKit's own subtypes
  // (NSEventSubtypeWindowExposed etc., which are small positive numbers).
  constexpr short LAVISTA_WAKE_EVENT_SUBTYPE = 0x4C56; // 'LV'

  auto as_window(void *value) -> NSWindow * { return (__bridge NSWindow *)value; }
  auto as_view(void *value) -> NSView * { return (__bridge NSView *)value; }

  auto primary_top() -> CGFloat
  {
    NSScreen *screen = NSScreen.screens.firstObject;
    return screen == nil ? 0.0 : NSMaxY(screen.frame);
  }

  auto appkit_frame(int x, int y, int width, int height) -> NSRect
  {
    return NSMakeRect(static_cast<CGFloat>(x), primary_top() - static_cast<CGFloat>(y + height),
                      static_cast<CGFloat>(width), static_cast<CGFloat>(height));
  }
}

// ---- Popup (auxiliary window.open) chrome ------------------------------------------
// Associated-object keys for the state a popup NSWindow carries. The MARKER doubles as
// the "still alive" flag: teardown clears it first, so every later entry (fallback
// timer, double close) no-ops.
static char LAVISTA_POPUP_MARKER_KEY;
static char LAVISTA_POPUP_CONTAINER_KEY;
static char LAVISTA_POPUP_CONTENT_KEY;
static char LAVISTA_POPUP_TITLE_OBSERVER_KEY;

// KVO on the content WKWebView's `title` — the darwin peer of win64's
// PopupTitleChangedHandler; forwards into the popup's title-bar webview.
@interface LaVistaPopupTitleObserver : NSObject
{
 @public
  void *_popupWindow; // NSWindow*, unretained (the observer is torn down with the window)
}
@end

@implementation LaVistaPopupTitleObserver
- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context
{
  (void)object;
  (void)context;
  if (![keyPath isEqualToString:@"title"])
  {
    return;
  }
  id value = change[NSKeyValueChangeNewKey];
  NSString *title = [value isKindOfClass:NSString.class] ? (NSString *)value : @"";
  const char *utf8 = title.UTF8String;
  lavista_macos_popup_set_title(_popupWindow, utf8 == nullptr ? "" : utf8);
}
@end

// The one popup teardown path: webViewDidClose: (page-driven window.close()), the
// LaVista_Close fallback timer, and nothing else, all funnel here. Idempotent via the
// marker, so a fallback firing after a normal close is a no-op.
static void lavista_macos_popup_teardown_window(NSWindow *popup)
{
  if (popup == nil || objc_getAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY) == nil)
  {
    return;
  }
  objc_setAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);

  WKWebView *content = objc_getAssociatedObject(popup, &LAVISTA_POPUP_CONTENT_KEY);
  LaVistaPopupTitleObserver *observer = objc_getAssociatedObject(popup, &LAVISTA_POPUP_TITLE_OBSERVER_KEY);
  if (content != nil && observer != nil)
  {
    @try
    {
      [content removeObserver:observer forKeyPath:@"title"];
    }
    @catch (NSException *exception)
    {
      (void)exception; // never registered / already removed — nothing to unwind
    }
  }
  objc_setAssociatedObject(popup, &LAVISTA_POPUP_TITLE_OBSERVER_KEY, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  objc_setAssociatedObject(popup, &LAVISTA_POPUP_CONTENT_KEY, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);

  // Title-bar webview + its temp HTML doc + registry entry, before the window goes away.
  lavista_macos_popup_will_close((__bridge void *)popup);

  [popup orderOut:nil];
  popup.contentView = nil;
  objc_setAssociatedObject(popup, &LAVISTA_POPUP_CONTAINER_KEY, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  [popup close];
  (void)CFBridgingRelease((__bridge CFTypeRef)popup); // balances the retain at creation
}

// Title-bar Close button (LaVista_Close binding in window_platform_macos.cpp). Asks the
// page to close itself — script-opened windows may — so the aux workbench runs its
// pagehide/unload lifecycle and the opener adopts the editors back, then lands in the
// SAME teardown path as webViewDidClose:. The bounded fallback mirrors win64's
// POPUP_CLOSE_FALLBACK_TIMEOUT_MS: if the renderer never honours window.close(), force
// the native teardown (no-op when the window closed normally — the marker is gone).
extern "C" void lavista_macos_popup_request_close(void *popup_raw)
{
  NSWindow *popup = (__bridge NSWindow *)popup_raw;
  if (popup == nil || objc_getAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY) == nil)
  {
    return;
  }
  WKWebView *content = objc_getAssociatedObject(popup, &LAVISTA_POPUP_CONTENT_KEY);
  if (content != nil)
  {
    [content evaluateJavaScript:@"window.close();" completionHandler:nil];
  }
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(700 * NSEC_PER_MSEC)), dispatch_get_main_queue(), ^{
    lavista_macos_popup_teardown_window(popup);
  });
}

@interface LaVistaWKUIDelegate : NSObject <WKUIDelegate>
@end

@implementation LaVistaWKUIDelegate
- (nullable WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)navigationAction
                    windowFeatures:(WKWindowFeatures *)windowFeatures
{
  NSURL *url = navigationAction.request.URL;

  // Blank popups back the SPA's window.open('about:blank') -- the workbench's auxiliary
  // (floating editor / process explorer / issue reporter) windows. Host them in a real
  // native window, exactly as the Windows peer does in webview_management_win64.cpp's
  // NewWindowRequested handler.
  //
  // Returning nil here is what made the workbench report "Unable to open a new window":
  // window.open() answered null AND the URI fell through to the lavista-open-uri arm
  // below, so the workbench was additionally asked to open the literal string
  // "about:blank" as a document. Both halves of that were the same missing arm.
  //
  // WebKit requires the returned view to be built from the supplied `configuration`
  // (it carries the opener's process pool and the window.opener relationship); a view
  // made from a fresh configuration would be disowned and silently blank.
  if (url == nil || url.absoluteString.length == 0 || [url.absoluteString isEqualToString:@"about:blank"])
  {
    CGFloat width = 1024.0;
    CGFloat height = 768.0;
    if (windowFeatures.width != nil && windowFeatures.width.doubleValue > 0.0)
    {
      width = windowFeatures.width.doubleValue;
    }
    if (windowFeatures.height != nil && windowFeatures.height.doubleValue > 0.0)
    {
      height = windowFeatures.height.doubleValue;
    }

    // The popup gets the SAME chrome treatment the main window gets in
    // lavista_macos_configure_window: full-size content view, transparent/hidden native
    // titlebar, traffic lights hidden, dark background — plus a host-drawn title-bar
    // webview over a 40px strip (built in lavista_macos_popup_init_titlebar). An earlier
    // revision kept a stock titled NSWindow here on the theory that native chrome "was
    // fine"; it was not — a dragged-out editor window wore the default macOS titlebar
    // instead of Axiom's.
    const NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                    NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                                    NSWindowStyleMaskFullSizeContentView;
    NSWindow *popup = [[NSWindow alloc] initWithContentRect:NSMakeRect(0.0, 0.0, width, height)
                                                  styleMask:style
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    if (popup == nil)
    {
      return nil;
    }
    popup.titlebarAppearsTransparent = YES;
    popup.titleVisibility = NSWindowTitleHidden;
    popup.movableByWindowBackground = NO;
    popup.backgroundColor = [NSColor colorWithSRGBRed:7.0 / 255.0 green:16.0 / 255.0 blue:25.0 / 255.0 alpha:1.0];
    for (NSNumber *kind in @[@(NSWindowCloseButton), @(NSWindowMiniaturizeButton), @(NSWindowZoomButton)])
    {
      NSButton *button = [popup standardWindowButton:static_cast<NSWindowButton>(kind.integerValue)];
      button.hidden = YES;
    }

    // Let the popup itself open further windows without a user gesture (the workbench
    // restores nested auxiliary windows programmatically). This is settable here only
    // because WebKit hands us the configuration before the view exists -- WKWebView's
    // own `configuration` property returns a copy, so the MAIN window's view cannot be
    // adjusted after the vendored webview library creates it. See CHECKPOINT-NOTES.
    configuration.preferences.javaScriptCanOpenWindowsAutomatically = YES;

    WKWebView *child = [[WKWebView alloc] initWithFrame:NSMakeRect(0.0, 0.0, width, height)
                                          configuration:configuration];
    if (child == nil)
    {
      return nil;
    }
    child.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    // The popup inherits the parent's window-open policy, so a window.open from inside
    // an auxiliary window is handled here too rather than escaping to a bare popup.
    child.UIDelegate = self;
    // S4 3B: the host owns the external OS file drop on this content view too, so a file dropped
    // on a floating editor window lands in THAT window (the workbench contribution listens on
    // every auxiliary window) instead of being inert -- and so WebKit never gets the chance to
    // navigate the popup to the dropped file://. Peer of the Linux popup install.
    lavista_macos_install_external_drop_capture((__bridge void *)child);
    // ...and the synchronous drag-out staging channel, so dragging OUT of an auxiliary window is
    // not left on the racy binding.
    lavista_macos_install_sync_drag_stage((__bridge void *)child);

    // Same container re-parent as the main window (see lavista_macos_configure_window):
    // creating the title-bar webview against this NSWindow temporarily replaces
    // contentView inside the vendored engine's constructor, and layout restores the
    // container and stacks titlebar-over-content afterwards.
    NSView *container = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, width, height)];
    container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    objc_setAssociatedObject(popup, &LAVISTA_POPUP_CONTAINER_KEY, container, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    popup.contentView = container;
    [container addSubview:child];

    objc_setAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    objc_setAssociatedObject(popup, &LAVISTA_POPUP_CONTENT_KEY, child, OBJC_ASSOCIATION_RETAIN_NONATOMIC);

    // Mirror win64's DocumentTitleChanged handler: KVO the content webview's title into
    // the popup's host title bar.
    LaVistaPopupTitleObserver *observer = [[LaVistaPopupTitleObserver alloc] init];
    observer->_popupWindow = (__bridge void *)popup;
    objc_setAssociatedObject(popup, &LAVISTA_POPUP_TITLE_OBSERVER_KEY, observer, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [child addObserver:observer forKeyPath:@"title" options:NSKeyValueObservingOptionNew context:nullptr];

    popup.releasedWhenClosed = NO; // ARC owns it; see the retain below
    (void)CFBridgingRetain(popup); // balanced in lavista_macos_popup_teardown_window
    [popup center];
    [popup makeKeyAndOrderFront:nil];

    // Title-bar webview creation is deferred OUT of this WebKit delegate callback
    // (webview_create must not run re-entrantly inside an engine event callback — the
    // same rule win64 enforces by posting WM_LAVISTA_POPUP_INIT_TITLEBAR). The marker
    // check covers a popup that is closed before the block runs.
    const NSWindowStyleMask final_mask = popup.styleMask;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (objc_getAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY) == nil)
      {
        return;
      }
      lavista_macos_popup_init_titlebar((__bridge void *)popup, (__bridge void *)container, (__bridge void *)child,
                                        (unsigned long long)final_mask);
    });

    return child;
  }

  (void)windowFeatures;
  NSString *scheme = url.scheme.lowercaseString;
  if ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"] ||
      [scheme isEqualToString:@"mailto"])
  {
    [NSWorkspace.sharedWorkspace openURL:url];
    return nil;
  }

  NSData *json_data = [NSJSONSerialization dataWithJSONObject:@[url.absoluteString ?: @""] options:0 error:nil];
  NSString *json = [[NSString alloc] initWithData:json_data encoding:NSUTF8StringEncoding];
  NSString *script = [NSString
      stringWithFormat:@"window.dispatchEvent(new CustomEvent('lavista-open-uri',{detail:(%@)[0]}));", json];
  [webView evaluateJavaScript:script completionHandler:nil];
  return nil;
}

// window.close() from a popup's own document. The workbench calls this when an
// auxiliary window is closed from the UI, so without it the native window would
// outlive its content and strand an empty frame on screen.
- (void)webViewDidClose:(WKWebView *)webView
{
  NSWindow *popup = webView.window;
  if (popup == nil)
  {
    return;
  }
  if (objc_getAssociatedObject(popup, &LAVISTA_POPUP_MARKER_KEY) != nil)
  {
    // Only the CONTENT webview's close tears the window down (nested popups share this
    // delegate, and the title-bar webview lives in the same window).
    WKWebView *content = objc_getAssociatedObject(popup, &LAVISTA_POPUP_CONTENT_KEY);
    if (content == webView)
    {
      lavista_macos_popup_teardown_window(popup);
    }
    return;
  }
  // Legacy guard (pre-container popups): only popups this delegate created were
  // retained here; the main window's content view is owned by the C++ window state,
  // not by us.
  if (popup.contentView != webView)
  {
    return;
  }
  [popup orderOut:nil];
  popup.contentView = nil;
  [popup close];
  (void)CFBridgingRelease((__bridge CFTypeRef)popup); // balances the retain above
}

- (void)webView:(WKWebView *)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
             initiatedByFrame:(WKFrameInfo *)frame
            completionHandler:(void (^)(NSArray<NSURL *> *_Nullable URLs))completionHandler
{
  (void)webView;
  (void)frame;
  NSOpenPanel *panel = NSOpenPanel.openPanel;
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = parameters.allowsDirectories;
  panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
  [panel beginWithCompletionHandler:^(NSModalResponse result) {
    completionHandler(result == NSModalResponseOK ? panel.URLs : nil);
  }];
}
@end

extern "C" bool lavista_macos_window_should_close(void *window_state);
// Raises a `window.stateChanged` event through the C++ side, which owns the
// listener. The Win32 peer is the WM_ACTIVATE arm of the window procedure: an
// activation change is what revives focus-gated features in the workbench.
// Programmatic maximize/unmaximize/fullscreen notify from the C++ ops instead,
// exactly as win64's platform_set_fullscreen does.
extern "C" void lavista_macos_window_state_changed(void *window_state);
// Implemented in window_platform_macos.cpp, same arrangement as the two above: the ObjC
// side calls them by plain C name when an OS notification or a renderer death arrives.
extern "C" void lavista_macos_display_changed(void *window_state);
extern "C" void lavista_macos_system_resumed(void *window_state);
// Raised on an OS light/dark or high-contrast change (contract Phase 3b). Implemented in
// window_platform_macos.cpp; the observer below calls it by plain C name.
extern "C" void lavista_macos_color_scheme_changed(void *window_state);
extern "C" void lavista_macos_renderer_died(void *window_state);
// The live SPA loopback-server port (0 before the SPA has loaded), defined in
// spa_bundle_loader_macos.cpp -- the navigation delegate below builds its SPA origin from
// it. (Contract Phase 2b.)
extern "C" unsigned short lavista_macos_spa_port(void);

// webview owns a private NSWindowDelegate whose windowWillClose callback updates
// engine internals. Preserve and forward to that delegate, while intercepting
// user/native close requests early enough for LaVista's binding quiescence.
/* ---- OS event sources (parity Findings 1 and 2, darwin arm) ----------------------
 *
 * win64 raises all four native event kinds from its WndProc and maps WebView2's
 * ProcessFailed into notify_renderer_death; linux does the same through GTK and
 * web-process-terminated. darwin raised only StateChanged and never reported a dead
 * renderer at all -- so a crashed WKWebView content process left a dead window with no
 * crash-watcher report and no recovery path, and monitor changes and wake-from-sleep
 * were silently dead.
 *
 * ColorSchemeChanged now lands here too (contract Phase 3b, both halves together): the
 * observer below watches NSApp.effectiveAppearance (light/dark) and the workspace
 * accessibility-display-options notification (high-contrast), and the host's scheme query is
 * portable at last (lavista_macos_query_color_scheme reads those same two sources), so the
 * event and the value the host re-reads for it agree.
 */
@interface LaVistaOSEventObserver : NSObject
{
  void *_windowState;
}
- (instancetype)initWithWindowState:(void *)windowState;
@end

// KVO context for NSApp.effectiveAppearance -- a private address so this observer only ever
// reacts to its own registration, never a superclass's.
static const void *kColorSchemeAppearanceContext = &kColorSchemeAppearanceContext;

@implementation LaVistaOSEventObserver
- (instancetype)initWithWindowState:(void *)windowState
{
  self = [super init];
  if (self != nil)
  {
    _windowState = windowState;
    [NSNotificationCenter.defaultCenter addObserver:self
                                           selector:@selector(screenParametersChanged:)
                                               name:NSApplicationDidChangeScreenParametersNotification
                                             object:nil];
    // Wake is posted on NSWorkspace's OWN centre, not the default one; registering it on
    // NSNotificationCenter is a silent no-op that looks correct.
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self
                                                       selector:@selector(systemDidWake:)
                                                           name:NSWorkspaceDidWakeNotification
                                                         object:nil];
    // ColorSchemeChanged, both halves (contract Phase 3b). The light/dark edge shows up as a
    // change to NSApp.effectiveAppearance -- the same property platform_query_color_scheme
    // reads -- so KVO on it is the aligned event source. High-contrast is not part of the
    // appearance; it rides the workspace accessibility-display-options notification, which is
    // where accessibilityDisplayShouldIncreaseContrast (the query's high-contrast source)
    // flips. The host re-queries the whole scheme on either, so both funnel to one raise.
    if (NSApp != nil)
    {
      [NSApp addObserver:self
              forKeyPath:@"effectiveAppearance"
                 options:NSKeyValueObservingOptionNew
                 context:(void *)kColorSchemeAppearanceContext];
    }
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self
                                                       selector:@selector(accessibilityOptionsChanged:)
                                                           name:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                                                         object:nil];
  }
  return self;
}

- (void)dealloc
{
  [NSNotificationCenter.defaultCenter removeObserver:self];
  [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
  if (NSApp != nil)
  {
    [NSApp removeObserver:self forKeyPath:@"effectiveAppearance" context:(void *)kColorSchemeAppearanceContext];
  }
}

- (void)screenParametersChanged:(NSNotification *)notification
{
  (void)notification;
  lavista_macos_display_changed(_windowState);
}

- (void)systemDidWake:(NSNotification *)notification
{
  (void)notification;
  lavista_macos_system_resumed(_windowState);
}

- (void)accessibilityOptionsChanged:(NSNotification *)notification
{
  (void)notification;
  lavista_macos_color_scheme_changed(_windowState);
}

- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context
{
  if (context == kColorSchemeAppearanceContext)
  {
    lavista_macos_color_scheme_changed(_windowState);
    return;
  }
  [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
}
@end

// Query half of ColorSchemeChanged (contract Phase 3b). Reads NSApp.effectiveAppearance for
// light/dark -- bestMatchFromAppearancesWithNames resolves the effective appearance (which may
// be a themed variant) to the Aqua/DarkAqua axis the workbench needs -- and
// accessibilityDisplayShouldIncreaseContrast for the high-contrast flag. These are the same two
// sources the observer above watches, so the value the host re-reads for an event agrees with
// the event. Never fails: it defaults to the safe "light, no high contrast" answer.
extern "C" void lavista_macos_query_color_scheme(bool *out_dark, bool *out_high_contrast)
{
  bool dark = false;
  bool high_contrast = false;
  @autoreleasepool
  {
    NSApplication *const app = NSApp;
    if (app != nil)
    {
      NSAppearance *const appearance = app.effectiveAppearance;
      if (appearance != nil)
      {
        NSAppearanceName best =
            [appearance bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
        dark = [best isEqualToString:NSAppearanceNameDarkAqua];
      }
    }
    high_contrast = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast ? true : false;
  }
  if (out_dark != nullptr)
  {
    *out_dark = dark;
  }
  if (out_high_contrast != nullptr)
  {
    *out_high_contrast = high_contrast;
  }
}

// Shell-integration op family, trash arm (contract Phase 3b). Moved verbatim below the seam
// from Axiom's host_shell_macos.mm: -[NSFileManager trashItemAtURL:] is the only undo-able,
// Trash-spec-correct route on macOS (with Put Back), it is in-process with no Apple Event / no
// TCC service / no subprocess, and it handles the non-boot-volume /Volumes/*/.Trashes case a
// hand-rolled rename into ~/.Trash would get wrong. The old osascript-at-Finder route HUNG:
// driving Finder is an Apple Event gated behind TCC Automation, an un-bundled host gets no
// prompt it can answer, and the unbounded waitpid sat on the UI thread and froze the app.
// window_platform_macos.cpp's platform_move_to_trash calls this and reports the bool back.
extern "C" bool lavista_macos_move_to_trash(const char *path)
{
  if (path == nullptr || path[0] == '\0')
  {
    return false;
  }
  @autoreleasepool
  {
    NSString *const string = [NSString stringWithUTF8String:path];
    if (string == nil)
    {
      return false;
    }
    NSURL *const url = [NSURL fileURLWithPath:string];
    if (url == nil)
    {
      return false;
    }
    NSError *error = nil;
    // resultingItemURL is deliberately not requested: the caller's contract is
    // boolean, and asking for it would only add a value nothing reads.
    return [NSFileManager.defaultManager trashItemAtURL:url resultingItemURL:nil error:&error] == YES;
  }
}

@interface LaVistaWKNavigationDelegate : NSObject <WKNavigationDelegate>
{
  void *_windowState;
}
- (instancetype)initWithWindowState:(void *)windowState;
@end

@implementation LaVistaWKNavigationDelegate
- (instancetype)initWithWindowState:(void *)windowState
{
  self = [super init];
  if (self != nil)
  {
    _windowState = windowState;
  }
  return self;
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)webView
{
  (void)webView;
  // WKWebView reports no reason for the termination, so this maps to the generic
  // "Crashed" the other two platforms use for an unexplained death rather than
  // inventing a distinction the API does not make.
  lavista_macos_renderer_died(_windowState);
}

/* Top-level navigation policy (contract Phase 2b -- the macOS behaviour change).
 *
 * Before Phase 2b macOS had NO decidePolicyForNavigationAction, so WebKit default-allowed
 * EVERY navigation: a page-initiated `location = http(s)://...` replaced the whole
 * workbench, and drop-navigation was covered only by the host drop-capture. This routes
 * main-frame navigations through the one shared decision (nav_policy::decide,
 * NavKind::TopLevel) exactly as win64 (NavigationStarting) and linux (decide-policy) do:
 * the SPA's own origin, about:, and backend loopback asset routes proceed; external
 * http(s)/mailto is cancelled and opened in the OS browser; a file:// (drop) navigation or
 * an unknown scheme is refused.
 *
 * Frame scoping is the crux: this MUST NOT touch iframe/subframe navigations -- VS Code
 * webviews and the backend media preview load inside subframes and must keep loading
 * normally. `targetFrame` is nil for a new-window navigation (which the UI delegate's
 * createWebView handles -- allow it through so that fires) and non-main for a subframe;
 * only a real main-frame navigation is governed. */
- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationAction:(WKNavigationAction *)navigationAction
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler
{
  (void)webView;
  WKFrameInfo *target = navigationAction.targetFrame;
  if (target == nil || !target.isMainFrame)
  {
    decisionHandler(WKNavigationActionPolicyAllow); // new-window / subframe: not governed here
    return;
  }
  const unsigned short port = lavista_macos_spa_port();
  NSURL *url = navigationAction.request.URL;
  if (port == 0 || url == nil)
  {
    // SPA origin not yet known: be permissive rather than mistake the SPA's own
    // not-yet-known loopback origin for an external navigation.
    decisionHandler(WKNavigationActionPolicyAllow);
    return;
  }
  char origin[64];
  std::snprintf(origin, sizeof(origin), "http://127.0.0.1:%u", static_cast<unsigned>(port));
  const char *abs = url.absoluteString.UTF8String;
  const std::string_view url_view = abs != nullptr ? std::string_view(abs) : std::string_view();
  const LaVista::nav_policy::Context ctx{std::string_view(origin)};
  switch (LaVista::nav_policy::decide(ctx, LaVista::nav_policy::NavKind::TopLevel, url_view))
  {
  case LaVista::nav_policy::Verdict::OpenOsBrowser:
    [NSWorkspace.sharedWorkspace openURL:url];
    decisionHandler(WKNavigationActionPolicyCancel);
    return;
  case LaVista::nav_policy::Verdict::Deny:
    decisionHandler(WKNavigationActionPolicyCancel);
    return;
  case LaVista::nav_policy::Verdict::AllowInPlace:
  default:
    decisionHandler(WKNavigationActionPolicyAllow);
    return;
  }
}
@end

@interface LaVistaWindowDelegateProxy : NSObject <NSWindowDelegate>
{
  id<NSWindowDelegate> _forwardedDelegate;
  void *_windowState;
}
- (instancetype)initWithForwardedDelegate:(id<NSWindowDelegate>)forwarded windowState:(void *)windowState;
@end

@implementation LaVistaWindowDelegateProxy
- (instancetype)initWithForwardedDelegate:(id<NSWindowDelegate>)forwarded windowState:(void *)windowState
{
  self = [super init];
  if (self != nil)
  {
    _forwardedDelegate = forwarded;
    _windowState = windowState;
  }
  return self;
}

- (BOOL)windowShouldClose:(NSWindow *)sender
{
  (void)sender;
  return lavista_macos_window_should_close(_windowState) ? YES : NO;
}

- (void)windowWillClose:(NSNotification *)notification
{
  if ([_forwardedDelegate respondsToSelector:@selector(windowWillClose:)])
  {
    [_forwardedDelegate windowWillClose:notification];
  }
}

- (void)windowDidBecomeKey:(NSNotification *)notification
{
  if ([_forwardedDelegate respondsToSelector:@selector(windowDidBecomeKey:)])
  {
    [_forwardedDelegate windowDidBecomeKey:notification];
  }
  lavista_macos_window_state_changed(_windowState);
}

- (void)windowDidResignKey:(NSNotification *)notification
{
  if ([_forwardedDelegate respondsToSelector:@selector(windowDidResignKey:)])
  {
    [_forwardedDelegate windowDidResignKey:notification];
  }
  lavista_macos_window_state_changed(_windowState);
}

- (BOOL)respondsToSelector:(SEL)selector
{
  return [super respondsToSelector:selector] || [_forwardedDelegate respondsToSelector:selector];
}

- (id)forwardingTargetForSelector:(SEL)selector
{
  if ([_forwardedDelegate respondsToSelector:selector])
  {
    return _forwardedDelegate;
  }
  return [super forwardingTargetForSelector:selector];
}
@end

static char LAVISTA_WINDOW_DELEGATE_PROXY_KEY;
static char LAVISTA_WINDOW_CONTAINER_KEY;

extern "C" void lavista_macos_initialize_app()
{
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
  [NSApp finishLaunching];
}

extern "C" void *lavista_macos_configure_window(void *window_raw, void *window_state, int x, int y, int width,
                                                 int height, bool hidden, const char *title, const char *icon_path)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return nullptr;
  }

  window.styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                     NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView;
  window.titlebarAppearsTransparent = YES;
  window.titleVisibility = NSWindowTitleHidden;
  window.movableByWindowBackground = NO;
  // User close requests are vetoed by LaVistaWindowDelegateProxy until binding
  // dispatches quiesce. Keep the vendored webview engine's ownership contract:
  // its final [window close] must release the alloc/init-owned NSWindow.
  window.releasedWhenClosed = YES;
  window.backgroundColor = [NSColor colorWithSRGBRed:7.0 / 255.0 green:16.0 / 255.0 blue:25.0 / 255.0 alpha:1.0];
  if (objc_getAssociatedObject(window, &LAVISTA_WINDOW_DELEGATE_PROXY_KEY) == nil)
  {
    id<NSWindowDelegate> forwarded = window.delegate;
    LaVistaWindowDelegateProxy *proxy =
        [[LaVistaWindowDelegateProxy alloc] initWithForwardedDelegate:forwarded windowState:window_state];
    objc_setAssociatedObject(window, &LAVISTA_WINDOW_DELEGATE_PROXY_KEY, proxy, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    window.delegate = proxy;
  }
  if (title != nullptr)
  {
    window.title = [NSString stringWithUTF8String:title];
  }

  for (NSNumber *kind in @[@(NSWindowCloseButton), @(NSWindowMiniaturizeButton), @(NSWindowZoomButton)])
  {
    NSButton *button = [window standardWindowButton:static_cast<NSWindowButton>(kind.integerValue)];
    button.hidden = YES;
  }

  NSView *content = window.contentView;
  if (content != nil && [content isKindOfClass:WKWebView.class])
  {
    NSView *container = [[NSView alloc] initWithFrame:content.frame];
    container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    // A secondary webview created against this NSWindow temporarily replaces
    // contentView inside vendored webview's constructor. Retain the container
    // independently so the raw C++ handle remains valid until layout restores
    // it and throughout the window lifetime.
    objc_setAssociatedObject(window, &LAVISTA_WINDOW_CONTAINER_KEY, container,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    window.contentView = container;
    [container addSubview:content];
  }

  if (x >= 0 && y >= 0)
  {
    [window setFrame:appkit_frame(x, y, width, height) display:NO];
  }
  else
  {
    [window setContentSize:NSMakeSize(width, height)];
    [window center];
  }

  if (icon_path != nullptr && icon_path[0] != '\0')
  {
    NSString *path = [NSString stringWithUTF8String:icon_path];
    NSImage *icon = [[NSImage alloc] initWithContentsOfFile:path];
    if (icon != nil)
    {
      NSApp.applicationIconImage = icon;
    }
  }

  if (hidden)
  {
    [window orderOut:nil];
  }
  return (__bridge void *)window.contentView;
}

extern "C" void lavista_macos_show_window(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  [window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}

extern "C" void lavista_macos_hide_window(void *window_raw) { [as_window(window_raw) orderOut:nil]; }

extern "C" bool lavista_macos_pump_event()
{
  @autoreleasepool
  {
    for (;;)
    {
      NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:NSDate.distantPast
                                            inMode:NSDefaultRunLoopMode dequeue:YES];
      if (event == nil)
      {
        break;
      }
      [NSApp sendEvent:event];
    }
    [NSApp updateWindows];
  }
  return true;
}

extern "C" void lavista_macos_wait_event(unsigned timeout_ms)
{
  @autoreleasepool
  {
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:static_cast<double>(timeout_ms) / 1000.0];
    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
                                          inMode:NSDefaultRunLoopMode dequeue:YES];
    if (event != nil)
    {
      [NSApp sendEvent:event];
    }
  }
}

extern "C" long long lavista_macos_window_number(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return 0;
  }
  // AppKit documents a value <= 0 for a window that has no window device yet
  // (never ordered in). That is "cannot identify this window", not an id, and
  // the shared contract in window_management.cpp reserves 0 for exactly that.
  const NSInteger number = window.windowNumber;
  return number > 0 ? static_cast<long long>(number) : 0;
}

extern "C" bool lavista_macos_window_is_key(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return false;
  }
  // NSApp.keyWindow is nil whenever the application is not active, so this one
  // comparison answers both halves of "does this window have input focus":
  // the app owns the focus, and this window owns it within the app.
  return NSApp != nil && NSApp.keyWindow == window;
}

extern "C" void lavista_macos_wake_run_loop()
{
  @autoreleasepool
  {
    NSApplication *app = NSApp;
    if (app == nil)
    {
      return; // sharedApplication was never created; nothing is parked yet
    }
    // The run loop parks in -[NSApplication nextEventMatchingMask:untilDate:...]
    // (see lavista_macos_wait_event). That call returns for an EVENT, not for a
    // run-loop source: CFRunLoopWakeUp on its own spins the loop internally and
    // nextEventMatchingMask goes straight back to waiting out untilDate. So the
    // wake has to be a real event in the application's event queue.
    //
    // Like GLib's g_main_context_wakeup on the Linux host, this is not lossy: a
    // wake raised while the loop is between two waits stays queued and makes the
    // NEXT nextEventMatchingMask return immediately, which closes the
    // enqueue/park race without a lock. atStart:YES puts it ahead of any pending
    // input so the wake is not stuck behind a burst of user events.
    //
    // -[NSApplication postEvent:atStart:] is callable from any thread; it is the
    // sanctioned way for a secondary thread to release the main event loop.
    NSEvent *event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:LAVISTA_WAKE_EVENT_SUBTYPE
                                           data1:0
                                           data2:0];
    if (event == nil)
    {
      return;
    }
    [app postEvent:event atStart:YES];
    // Belt and braces, and cheap: if the main thread is inside the CFRunLoop that
    // nextEventMatchingMask drives rather than in the AppKit event wait itself,
    // this makes it notice the newly queued event now instead of at its next
    // timer. The postEvent above is the load-bearing half; this one alone would
    // NOT satisfy nextEventMatchingMask.
    CFRunLoopWakeUp(CFRunLoopGetMain());
  }
}

extern "C" bool lavista_macos_window_frame(void *window_raw, int *x, int *y, int *width, int *height,
                                            bool *maximized)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return false;
  }
  const NSRect frame = window.frame;
  if (x != nullptr)
    *x = static_cast<int>(NSMinX(frame));
  if (y != nullptr)
    *y = static_cast<int>(primary_top() - NSMaxY(frame));
  if (width != nullptr)
    *width = static_cast<int>(NSWidth(frame));
  if (height != nullptr)
    *height = static_cast<int>(NSHeight(frame));
  if (maximized != nullptr)
    *maximized = window.zoomed;
  return true;
}

extern "C" void lavista_macos_set_window_frame(void *window_raw, int x, int y, int width, int height, bool move,
                                                bool resize)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return;
  }
  NSRect frame = window.frame;
  if (resize)
  {
    frame.size = NSMakeSize(width, height);
  }
  if (move)
  {
    frame.origin.x = x;
    frame.origin.y = primary_top() - static_cast<CGFloat>(y) - NSHeight(frame);
  }
  [window setFrame:frame display:YES];
}

extern "C" bool lavista_macos_focus_content(void *window_raw, void *content_view_raw)
{
  NSWindow *window = as_window(window_raw);
  NSView *content_view = as_view(content_view_raw);
  return window != nil && content_view != nil && [window makeFirstResponder:content_view];
}

extern "C" void lavista_macos_start_window_drag(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  NSEvent *event = NSApp.currentEvent;
  if (window != nil && event != nil)
  {
    [window performWindowDragWithEvent:event];
  }
}

extern "C" void lavista_macos_minimize_window(void *window_raw) { [as_window(window_raw) miniaturize:nil]; }
extern "C" void lavista_macos_toggle_maximize_window(void *window_raw) { [as_window(window_raw) zoom:nil]; }
extern "C" bool lavista_macos_window_is_maximized(void *window_raw) { return as_window(window_raw).zoomed; }

// `zoom:` is a toggle, so unmaximize is the same message guarded on the current
// state. Guarded rather than unconditional because an unmaximize call on an
// already-restored window would otherwise MAXIMIZE it -- which is exactly what
// the previous no-op stub was replaced for: the window-state gate saw
// `maximized` stay true across a maximize/unmaximize pair.
extern "C" void lavista_macos_unmaximize_window(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  if (window != nil && window.zoomed)
  {
    [window zoom:nil];
  }
}

extern "C" bool lavista_macos_window_is_fullscreen(void *window_raw)
{
  NSWindow *window = as_window(window_raw);
  return window != nil && (window.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

extern "C" bool lavista_macos_set_fullscreen(void *window_raw, bool fullscreen)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return false;
  }
  const auto is_fullscreen = [window]() -> bool {
    return (window.styleMask & NSWindowStyleMaskFullScreen) != 0;
  };
  if (is_fullscreen() == fullscreen)
  {
    return true; // already in the requested state
  }
  // The window is created with the standard buttons hidden, and a window whose
  // collection behaviour does not opt in ignores toggleFullScreen: silently.
  if ((window.collectionBehavior & NSWindowCollectionBehaviorFullScreenPrimary) == 0)
  {
    window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
  }
  [window toggleFullScreen:nil];

  // toggleFullScreen: returns before the transition happens: AppKit animates the
  // window into (or out of) its own Space and updates styleMask at the end. Every
  // other platform's platform_set_fullscreen has a postcondition that holds on
  // return, and callers -- including the host binding that reports the resulting
  // state straight back to the renderer -- depend on that. So wait for it.
  //
  // CFRunLoopRunInMode rather than pumping NSApp events on purpose: the fullscreen
  // animation is driven by run-loop sources and timers, so this lets it finish,
  // while NOT dispatching queued NSEvents. That matters because this function is
  // called from inside a webview binding dispatch, and the test adapter wakes the
  // host by POSTING an NSEvent -- pumping here would re-enter command handling
  // from within a command.
  const NSTimeInterval deadline = NSDate.timeIntervalSinceReferenceDate + 5.0;
  while (is_fullscreen() != fullscreen && NSDate.timeIntervalSinceReferenceDate < deadline)
  {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
  }
  return is_fullscreen() == fullscreen;
}

extern "C" void lavista_macos_move_window_top(void *window_raw)
{
  // orderFrontRegardless, not makeKeyAndOrderFront: raising a window must not
  // steal key status from whatever the user is typing into.
  [as_window(window_raw) orderFrontRegardless];
}
extern "C" void lavista_macos_close_window(void *window_raw) { [as_window(window_raw) performClose:nil]; }

extern "C" void lavista_macos_apply_theme(void *window_raw, bool dark, unsigned border_rgb)
{
  NSWindow *window = as_window(window_raw);
  if (window == nil)
  {
    return;
  }
  window.appearance = [NSAppearance appearanceNamed:(dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua)];
  const CGFloat red = static_cast<CGFloat>((border_rgb >> 16) & 0xff) / 255.0;
  const CGFloat green = static_cast<CGFloat>((border_rgb >> 8) & 0xff) / 255.0;
  const CGFloat blue = static_cast<CGFloat>(border_rgb & 0xff) / 255.0;
  window.backgroundColor = [NSColor colorWithSRGBRed:red green:green blue:blue alpha:1.0];
}

extern "C" int lavista_macos_display_count()
{
  lavista_macos_initialize_app();
  return static_cast<int>(NSScreen.screens.count);
}

extern "C" bool lavista_macos_display_at(int index, int *x, int *y, int *width, int *height)
{
  NSArray<NSScreen *> *screens = NSScreen.screens;
  if (index < 0 || static_cast<NSUInteger>(index) >= screens.count)
  {
    return false;
  }
  const NSRect frame = screens[static_cast<NSUInteger>(index)].frame;
  if (x != nullptr)
    *x = static_cast<int>(NSMinX(frame));
  if (y != nullptr)
    *y = static_cast<int>(primary_top() - NSMaxY(frame));
  if (width != nullptr)
    *width = static_cast<int>(NSWidth(frame));
  if (height != nullptr)
    *height = static_cast<int>(NSHeight(frame));
  return true;
}

extern "C" bool lavista_macos_cursor_position(int *x, int *y)
{
  lavista_macos_initialize_app();
  // NSEvent.mouseLocation is in Cocoa screen space: origin bottom-left of the
  // PRIMARY display, y growing upwards. Every other platform -- and every caller of
  // this API -- speaks top-left-origin virtual-desktop coordinates, so flip against
  // the same primary_top() the display enumeration uses. Mixing the two silently
  // places a torn-out window on the wrong half of the screen.
  const NSPoint location = NSEvent.mouseLocation;
  if (x != nullptr)
    *x = static_cast<int>(location.x);
  if (y != nullptr)
    *y = static_cast<int>(primary_top() - location.y);
  return true;
}

extern "C" void lavista_macos_layout_webviews(void *window_raw, void *container_raw, void *content_raw,
                                               void *titlebar_raw, int titlebar_height)
{
  NSWindow *window = as_window(window_raw);
  NSView *container = as_view(container_raw);
  NSView *content = as_view(content_raw);
  NSView *titlebar = as_view(titlebar_raw);
  if (container == nil || content == nil)
  {
    return;
  }
  if (window.contentView != container)
  {
    window.contentView = container;
  }
  if (content.superview != container)
  {
    [content removeFromSuperview];
    [container addSubview:content];
  }
  const NSRect bounds = container.bounds;
  const CGFloat title_height = titlebar == nil ? 0.0 : MIN(MAX(titlebar_height, 0), NSHeight(bounds));
  content.frame = NSMakeRect(0.0, 0.0, NSWidth(bounds), NSHeight(bounds) - title_height);
  content.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  if (titlebar != nil)
  {
    if (titlebar.superview != container)
    {
      [titlebar removeFromSuperview];
      [container addSubview:titlebar positioned:NSWindowAbove relativeTo:content];
    }
    titlebar.frame = NSMakeRect(0.0, NSHeight(bounds) - title_height, NSWidth(bounds), title_height);
    titlebar.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
  }
}

extern "C" void lavista_macos_remove_view_from_superview(void *view_raw)
{
  NSView *view = as_view(view_raw);
  [view removeFromSuperview];
}

extern "C" void lavista_macos_prepare_content_webview_destroy(void *window_raw, void *content_raw)
{
  NSWindow *window = as_window(window_raw);
  NSView *content = as_view(content_raw);
  if (window == nil || content == nil)
  {
    return;
  }
  // Restore the topology expected by cocoa_wkwebview_engine::~...: it only
  // clears contentView before releasing its WKWebView when the two are equal.
  // The associated object above keeps LaVista's container alive while it is
  // temporarily displaced; a failed destroy can therefore re-layout safely.
  [content removeFromSuperview];
  window.contentView = content;
  window.releasedWhenClosed = YES;
}

/* File URLs staged by the SPA's dragstart handler, consumed by the very next
 * dragging session this process begins.
 *
 * The handoff is deliberately a one-shot: WebKit starts the session synchronously
 * while still dispatching the same dragstart event, so the staged list is always
 * consumed within that turn or not at all. Anything left over is stale by
 * definition, so consuming clears it.
 */
static NSArray<NSURL *> *g_staged_drag_urls = nil;

/* Drag-out trace (TEMPORARY, darwin-only, stderr).
 *
 * The first D landing linked `stage_file_drag` into the binary and changed nothing the user
 * could see -- `nm` proved linkage and linkage was never behaviour. Two markers separate the
 * two candidate failures, which indict different layers and need different fixes:
 *
 *   STAGE only            -> the paths arrived but nothing consumed them: WebKit begins the
 *                            session somewhere other than the WKWebView class we overrode.
 *   BEGIN only            -> the TS side never reached the binding before the session started.
 *   BEGIN before STAGE    -> both halves work but the handoff is ORDERED WRONG: the bridge is
 *                            async, so staging lands a turn too late to be consumed.
 *
 * Presence alone cannot separate the third case from the first two, so every line carries a
 * sequence number. stderr because it is unbuffered and dup2'd onto the release log. */
static auto lavista_macos_drag_trace_seq() -> unsigned
{
  static unsigned seq = 0;
  return ++seq;
}

/* Env-gated so the trace cannot touch the gate lane or a user's session: it is inert unless
 * LAVISTA_DRAG_TRACE=1 is exported by the probe that wants to read it. */
static auto lavista_macos_drag_trace_enabled() -> bool
{
  static const bool enabled = [] {
    const char *value = std::getenv("LAVISTA_DRAG_TRACE");
    return value != nullptr && std::strcmp(value, "1") == 0;
  }();
  return enabled;
}

/* When the staged list was written. WebKit asks the UI process to start the drag within the same
 * gesture, so a staged list is milliseconds old when it is consumed. A dragstart that never became
 * a drag -- the user pressed and released without moving -- would otherwise leave its paths behind
 * for whatever the NEXT drag happens to be, and a plain text drag would silently turn into a file
 * drag. Anything older than this bound is treated as absent. */
static std::chrono::steady_clock::time_point g_staged_drag_at{};
static constexpr auto LAVISTA_STAGED_DRAG_MAX_AGE = std::chrono::seconds(2);

static auto lavista_macos_consume_staged_drag_urls() -> NSArray<NSURL *> *
{
  NSArray<NSURL *> *staged = g_staged_drag_urls;
  g_staged_drag_urls = nil;
  if (staged != nil && (std::chrono::steady_clock::now() - g_staged_drag_at) > LAVISTA_STAGED_DRAG_MAX_AGE)
  {
    if (lavista_macos_drag_trace_enabled())
    {
      std::fprintf(stderr, "[drag-trace] #%u STALE staged list discarded (%lu path(s))\n",
                   lavista_macos_drag_trace_seq(), static_cast<unsigned long>(staged.count));
    }
    return nil;
  }
  return staged;
}

extern "C" void lavista_macos_stage_file_drag(const char *paths_utf8)
{
  g_staged_drag_urls = nil;
  if (paths_utf8 == nullptr || paths_utf8[0] == '\0')
  {
    return;
  }
  NSString *joined = [NSString stringWithUTF8String:paths_utf8];
  if (joined == nil)
  {
    return;
  }
  NSMutableArray<NSURL *> *urls = [NSMutableArray array];
  for (NSString *path in [joined componentsSeparatedByString:@"\n"])
  {
    if (path.length == 0)
    {
      continue;
    }
    // Only paths that actually exist: a promise for a missing file makes Finder
    // present an error the user cannot act on, which is worse than no drag.
    if (![NSFileManager.defaultManager fileExistsAtPath:path])
    {
      continue;
    }
    NSURL *url = [NSURL fileURLWithPath:path];
    if (url != nil)
    {
      [urls addObject:url];
    }
  }
  g_staged_drag_urls = urls.count > 0 ? [urls copy] : nil;
  g_staged_drag_at = std::chrono::steady_clock::now();
  if (lavista_macos_drag_trace_enabled())
  {
    std::fprintf(stderr, "[drag-trace] #%u STAGE staged=%lu\n", lavista_macos_drag_trace_seq(),
                 static_cast<unsigned long>(g_staged_drag_urls.count));
  }
}

/* SYNCHRONOUS staging channel -- the other half of removing the drag-out race.
 *
 * `LaVista_StageFileDrag` is a vendored-webview JS binding, and that library's script-message
 * handler does not run the bound function inline: it hands the invocation to `dispatch(...)`,
 * i.e. a `dispatch_async` onto the main queue. So the staged paths land a main-loop turn LATER
 * than the message that carried them, and WebKit's own start-drag request -- travelling from the
 * content process on the same connection, sent right after `dragstart` returns -- can be serviced
 * in between. Nothing orders the two, which is why the identical binary staged in time on one
 * machine and not on another.
 *
 * A WKScriptMessageHandler we own has no such deferral: WebKit delivers the page's message on the
 * main thread and we stage inside the delivery, before returning. IPC on one connection is FIFO,
 * the page posts from inside `dragstart`, and WebKit only asks the UI process to start the drag
 * after `dragstart` has returned -- so the staging is finished before the drag exists. The
 * ordering is a property of the design rather than of the machine.
 *
 * The SPA prefers this channel and keeps the binding as the fallback for hosts without it, so the
 * two never both fire for one gesture (double staging would leave a stale list for the NEXT drag).
 */
static NSString *const LAVISTA_DRAG_STAGE_HANDLER_NAME = @"lavistaDragStage";
// Marks a WKUserContentController that already carries the handler (popups share their opener's).
static char LAVISTA_DRAG_STAGE_INSTALLED_KEY;

@interface LaVistaDragStageHandler : NSObject <WKScriptMessageHandler>
@end

@implementation LaVistaDragStageHandler
- (void)userContentController:(WKUserContentController *)controller
      didReceiveScriptMessage:(WKScriptMessage *)message
{
  (void)controller;
  id body = message.body;
  if (![body isKindOfClass:NSString.class])
  {
    return;
  }
  const char *utf8 = ((NSString *)body).UTF8String;
  lavista_macos_stage_file_drag(utf8 == nullptr ? "" : utf8);
}
@end

extern "C" void lavista_macos_install_os_event_sources(void *window_raw, void *content_view_raw,
                                                       void *window_state)
{
  NSWindow *window = (__bridge NSWindow *)window_raw;
  if (window == nil)
  {
    return;
  }

  /* The observer's lifetime is the window's. An associated object is released when its
   * owner is deallocated, which is exactly the semantics needed: NSNotificationCenter
   * would otherwise keep delivering screen and wake notifications into a window state
   * that no longer exists. */
  static const void *kObserverKey = &kObserverKey;
  if (objc_getAssociatedObject(window, kObserverKey) == nil)
  {
    LaVistaOSEventObserver *observer = [[LaVistaOSEventObserver alloc] initWithWindowState:window_state];
    objc_setAssociatedObject(window, kObserverKey, observer, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }

  WKWebView *webview = (__bridge WKWebView *)content_view_raw;
  if (webview == nil || ![webview isKindOfClass:WKWebView.class])
  {
    return;
  }
  /* Never clobber an existing navigation delegate. The vendored webview library does not
   * set one today, but taking it over silently would break whoever did -- and a renderer
   * crash report is not worth losing navigation handling for. */
  if (webview.navigationDelegate != nil)
  {
    return;
  }
  static const void *kNavDelegateKey = &kNavDelegateKey;
  LaVistaWKNavigationDelegate *delegate =
      [[LaVistaWKNavigationDelegate alloc] initWithWindowState:window_state];
  objc_setAssociatedObject(webview, kNavDelegateKey, delegate, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  webview.navigationDelegate = delegate;
}

extern "C" void lavista_macos_install_sync_drag_stage(void *view_raw)
{
  WKWebView *webview = (__bridge WKWebView *)view_raw;
  if (webview == nil || ![webview isKindOfClass:WKWebView.class])
  {
    return;
  }
  // `WKWebView.configuration` hands back a copy of the CONFIGURATION, but the copy keeps a
  // reference to the same WKUserContentController -- adding a handler through it therefore reaches
  // the live one (unlike `preferences`, whose per-copy value is why popup window-open policy has to
  // be set on the configuration WebKit passes to the UI delegate; see the popup path above).
  WKUserContentController *controller = webview.configuration.userContentController;
  if (controller == nil)
  {
    return;
  }
  // -addScriptMessageHandler:name: RAISES on a duplicate name rather than returning an error, and
  // a popup SHARES its opener's content controller (WebKit hands the child the same
  // configuration), so a second install would otherwise be fatal. The target is built
  // -fno-exceptions, so this is guarded by remembering the controllers already fitted rather than
  // by catching the raise.
  if (objc_getAssociatedObject(controller, &LAVISTA_DRAG_STAGE_INSTALLED_KEY) != nil)
  {
    return;
  }
  // The handler is stateless (it forwards straight into the process-global staging slot), so one
  // instance serves every webview in the process.
  static LaVistaDragStageHandler *handler = nil;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    handler = [[LaVistaDragStageHandler alloc] init];
  });
  objc_setAssociatedObject(controller, &LAVISTA_DRAG_STAGE_INSTALLED_KEY, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  [controller addScriptMessageHandler:handler name:LAVISTA_DRAG_STAGE_HANDLER_NAME];
}

/* Per-instance dynamic subclass that suppresses WebKit's default context menu.
 *
 * macOS has no delegate hook for this: WKUIDelegate's context-menu callbacks are
 * UIKit-only, and the menu is built inside WebKit and shown through NSView's own
 * machinery. The documented customization point is -willOpenMenu:withEvent:, which
 * AppKit calls on the view just before display; emptying the menu there suppresses
 * it (AppKit shows nothing for a menu with no items).
 *
 * The view is created by the vendored webview library, so it cannot be subclassed at
 * construction. An isa-swizzle -- allocate a subclass, add the override, repoint the
 * instance -- is the standard way to reach an instance you did not create (it is what
 * KVO does), and it is scoped to these two views rather than to every WKWebView in
 * the process, which method swizzling would not be. objc/runtime.h is already a
 * dependency of this file.
 */
/* True when `cls` ITSELF implements `sel` -- not a superclass.
 *
 * The distinction is safety-critical: class_getInstanceMethod walks the chain, so
 * method_setImplementation on an inherited selector would rewrite the SUPERCLASS's
 * method and change behaviour for every NSView in the process, AppKit's own
 * included. We only ever replace a method WKWebView declares itself. */
static auto lavista_macos_class_implements_directly(Class cls, SEL sel) -> bool
{
  unsigned count = 0;
  Method *methods = class_copyMethodList(cls, &count);
  bool found = false;
  for (unsigned i = 0; i < count && !found; ++i)
  {
    found = method_getName(methods[i]) == sel;
  }
  if (methods != nullptr)
  {
    free(methods);
  }
  return found;
}

/* Original beginDraggingSession implementation, when we REPLACED one that WKWebView
 * declared itself. Null means we added a fresh override and must forward to NSView. */
static IMP g_previous_begin_drag_imp = nullptr;

/* TEMPORARY census: which classes in this process implement a drag-start API, directly?
 *
 * Two real user drags fired STAGE with correct counts and produced NO session marker at all --
 * not on WKWebView and not on the NSView-level probe, which would have caught a session begun on
 * any NSView subclass. So macOS WebKit does not reach -beginDraggingSessionWithItems:event:source:
 * on this path, and the "private subview" theory is falsified rather than merely unproven.
 *
 * The remaining candidates are answerable without any gesture: enumerate every loaded class and
 * report the ones that DIRECTLY implement each drag-start selector. class_copyMethodList is used
 * rather than class_getMethodImplementation because it reports only what the class itself
 * declares and, unlike a method lookup, cannot trigger +initialize on an untouched class. */
static auto lavista_macos_census_drag_apis() -> void
{
  if (!lavista_macos_drag_trace_enabled())
  {
    return;
  }
  static bool done = false;
  if (done)
  {
    return;
  }
  done = true;

  SEL wanted[] = {@selector(beginDraggingSessionWithItems:event:source:),
                  @selector(dragImage:at:offset:event:pasteboard:source:slideBack:)};
  const char *labels[] = {"beginDraggingSessionWithItems:event:source:",
                          "dragImage:at:offset:event:pasteboard:source:slideBack:"};

  const int total = objc_getClassList(nullptr, 0);
  if (total <= 0)
  {
    return;
  }
  Class *classes = static_cast<Class *>(std::calloc(static_cast<size_t>(total), sizeof(Class)));
  if (classes == nullptr)
  {
    return;
  }
  const int got = objc_getClassList(classes, total);
  for (size_t s = 0; s < sizeof(wanted) / sizeof(wanted[0]); ++s)
  {
    std::fprintf(stderr, "[drag-census] implementors of %s:\n", labels[s]);
    for (int i = 0; i < got; ++i)
    {
      unsigned count = 0;
      Method *methods = class_copyMethodList(classes[i], &count);
      bool found = false;
      for (unsigned m = 0; m < count && !found; ++m)
      {
        found = method_getName(methods[m]) == wanted[s];
      }
      if (methods != nullptr)
      {
        free(methods);
      }
      if (found)
      {
        std::fprintf(stderr, "[drag-census]   %s\n", class_getName(classes[i]));
      }
    }
  }
  std::free(classes);
  std::fprintf(stderr, "[drag-census] done (%d classes scanned)\n", got);
}

/* TEMPORARY probe: trace the drag session at the NSView level, wherever it starts.
 *
 * The WKWebView-level marker can only report sessions that reach OUR override. If macOS WebKit
 * begins the drag from a private internal subview instead, that marker stays silent and silence
 * alone cannot say whether the session started elsewhere or never started. Tracing NSView --
 * which every candidate view inherits from and which declares this selector itself -- observes
 * the session no matter which view is the source, and names that view.
 *
 * Behaviour-neutral: it logs and unconditionally forwards to the implementation it displaced.
 * Env-gated (LAVISTA_DRAG_TRACE=1) so it is never installed in a normal run. */
/* Originals for the four (class, selector) pairs the census says exist: NSView and NSWindow each
 * declare BOTH drag-start selectors. The first probe covered only NSView's session selector, and
 * two real user drags plus one driven drag fired STAGE with no BEGIN -- so the caller is one of
 * the three combinations that was never watched. */
static IMP g_begin_drag_original[2] = {nullptr, nullptr};   // 0 = NSView, 1 = NSWindow
static IMP g_drag_image_original[2] = {nullptr, nullptr};

/* Put real file references onto the pasteboard a drag is about to use.
 *
 * Two sources feed it, in order: the list the SPA staged for this drag, and -- when that has not
 * arrived (see lavista_macos_file_urls_on_pasteboard for why it may not) -- the file URI WebKit
 * itself already wrote onto this pasteboard from the page's DataTransfer.
 *
 * This is the FIX as well as a probe. -dragImage:...pasteboard:... hands us the very
 * NSPasteboard the session will carry, which is the one thing the session-based override could
 * never reach: WebKit has already filled it with the page's text/plain and text/uri-list, which
 * is exactly why Finder wrote a path into a text file instead of copying anything.
 *
 * EXACTLY ONE ITEM is written, and that is the whole point.
 *
 * This first shipped calling `writeObjects:` too, reasoning that a current Finder prefers
 * `public.file-url` while the legacy list type is what carries a multi-selection. Both halves of
 * that are true; the conclusion was not. `addTypes:`/`setPropertyList:` write to item 0 -- the
 * item WebKit already placed on this pasteboard -- but `writeObjects:` APPENDS one new item per
 * URL. A single-file drag therefore left TWO items describing the same file, Finder faithfully
 * materialised both, and one drop produced `README.md` and `README 2.md`. A pasteboard item is one
 * object with many representations; two items are two objects, however identical their contents.
 *
 * So the list type always goes on item 0, because it is the only representation that can carry a
 * multi-selection inside a single item. `public.file-url` is added beside it ONLY for a one-file
 * drag, where it cannot contradict the list: it holds exactly one URL, so offering it on a
 * multi-file drag would hand Finder a truthful-looking item naming just one of the files. Neither
 * branch appends an item, so the count is one either way -- which the trace now prints, because
 * the item count is the only number that separates this defect from a types-only theory. */
/* The RACE-FREE source: file references WebKit has ALREADY put on this drag pasteboard.
 *
 * `LaVista_StageFileDrag` is not a synchronous call. It rides the vendored webview library's
 * JS binding, whose script-message handler hands the invocation to `dispatch(...)` -- a
 * `dispatch_async` onto the main queue. WebKit's own drag start is a separate IPC hop from the
 * content process (page content runs out-of-process, so `dragstart` is dispatched THERE and the
 * start-drag request travels to the UI process by message). Both land on the same main run loop,
 * and whichever is serviced first wins. That is the whole reason byte-identical code copied files
 * on the retired M4 box and writes a .textClipping on the current M2: nothing in the design
 * ORDERS the two, so the platform is free to decide, and it decides differently per machine.
 *
 * The way out is to stop needing the handoff. By the time a drag-start selector runs in the UI
 * process, WebKit has already written the page's DataTransfer onto this very pasteboard -- that
 * is precisely why Finder saw `text/plain` and `text/uri-list` and wrote a path into a text file
 * (see f63da95). `dnd.ts` stages `text/uri-list` with a `file://` URI on macOS (it is suppressed
 * only on Linux, where the drag would negotiate a MOVE), and WebKit maps the DOM `text/uri-list`
 * onto the platform URL type when it fills a native pasteboard. So the file reference is sitting
 * right there, synchronously readable, with no cross-process timing involved at all.
 *
 * Deliberately narrow, so this cannot invent a file drag out of something else:
 *   - only `file:` URLs (a page LINK drag carries `public.url` with http(s), never `public.file-url`
 *     and never a file: URI, so it does not match),
 *   - only paths that EXIST on disk (a promise for a missing file makes Finder raise an error the
 *     user cannot act on -- the same rule the staging path applies),
 *   - and it is a FALLBACK: a staged list, when it did arrive in time, is preferred because it is
 *     the complete one. `dnd.ts` writes only the FIRST uri to the standard `text/uri-list`
 *     (upstream's workaround for Chromium bug 239745), so the pasteboard can describe at most one
 *     file. Multi-selection fidelity therefore still depends on staging, which is why the staging
 *     leg is also made synchronous (see lavista_macos_install_sync_drag_stage).
 *
 * An in-app tear-out (editor tab/group, `disableStandardTransfer`) sets no standard uri-list at
 * all, so nothing is found and the gesture keeps its in-app payload untouched. */
static auto lavista_macos_file_urls_on_pasteboard(NSPasteboard *pboard) -> NSArray<NSURL *> *
{
  if (pboard == nil)
  {
    return nil;
  }
  NSMutableArray<NSURL *> *found = [NSMutableArray array];
  NSMutableSet<NSString *> *seen = [NSMutableSet set];
  void (^consider)(NSURL *) = ^(NSURL *url) {
    if (url == nil || !url.isFileURL)
    {
      return;
    }
    NSString *path = url.path;
    if (path.length == 0 || [seen containsObject:path])
    {
      return;
    }
    if (![NSFileManager.defaultManager fileExistsAtPath:path])
    {
      return;
    }
    [seen addObject:path];
    [found addObject:[NSURL fileURLWithPath:path]];
  };

  // NSURL's own pasteboard reading covers every representation AppKit knows how to turn into a
  // file URL (`public.file-url`, the legacy filenames list, and the legacy URL type), and the
  // FileURLsOnly option is what makes a link drag's `public.url` fail to match rather than be
  // silently accepted as a file.
  NSDictionary *options = @{NSPasteboardURLReadingFileURLsOnlyKey : @YES};
  if ([pboard canReadObjectForClasses:@[ NSURL.class ] options:options])
  {
    for (id object in [pboard readObjectsForClasses:@[ NSURL.class ] options:options])
    {
      if ([object isKindOfClass:NSURL.class])
      {
        consider((NSURL *)object);
      }
    }
  }
  // ...and that is not enough on its own. Measured on this macOS/WebKit, a page that puts a
  // `file://` URI in `text/uri-list` produces a pasteboard carrying
  //
  //   public.utf8-plain-text, NSStringPboardType, dyn.ah62d4rv4gu8...(the dynamic UTI for the
  //   raw "text/uri-list" MIME type), Apple URL pasteboard type, com.apple.WebKit.custom-pasteboard-data
  //
  // with the file URI in BOTH `Apple URL pasteboard type` and the dynamic UTI -- and yet
  // -readObjectsForClasses:.../FileURLsOnly returns 0 and +URLFromPasteboard: returns nil,
  // because WebKit writes the legacy type as a plain string rather than in the binary shape
  // -[NSURL writeToPasteboard:] produces. So the STRING form is not belt and braces here, it is
  // the only representation that actually carries the file, and reading it is what makes the
  // race-free path work at all.
  //
  // The plain-text types are excluded from the sweep on purpose: a text selection that happens to
  // read `file:///something` must stay a text drag, not silently become a file drag.
  NSMutableArray<NSString *> *url_types =
      [NSMutableArray arrayWithArray:@[ NSPasteboardTypeURL, @"public.url", @"Apple URL pasteboard type" ]];
  NSArray<NSString *> *const text_types =
      @[ NSPasteboardTypeString, @"public.utf8-plain-text", @"NSStringPboardType", @"public.text" ];
  for (NSString *present in pboard.types)
  {
    if (![url_types containsObject:present] && ![text_types containsObject:present])
    {
      [url_types addObject:present]; // the dynamic UTI above, and whatever a later WebKit renames it to
    }
  }
  for (NSString *type in url_types)
  {
    // -stringForType: answers nil for a type the pasteboard does not carry (and for one whose
    // data is not text), so an absent representation needs no guard of its own.
    NSString *value = [pboard stringForType:type];
    if (value.length == 0)
    {
      continue;
    }
    // text/uri-list is line-oriented and allows `#` comment lines; a single URL parses the same way.
    for (NSString *line in [value componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet])
    {
      NSString *trimmed = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
      if (trimmed.length == 0 || [trimmed hasPrefix:@"#"])
      {
        continue;
      }
      consider([NSURL URLWithString:trimmed]);
    }
  }
  return found.count > 0 ? [found copy] : nil;
}

static auto lavista_macos_attach_drag_files(NSPasteboard *pboard) -> void
{
  if (pboard == nil)
  {
    return;
  }
  if (lavista_macos_drag_trace_enabled())
  {
    // Dumped BEFORE anything is written, because what WebKit itself put here is the evidence
    // that decides whether the pasteboard read above can carry the drag on its own.
    std::fprintf(stderr, "[drag-trace] #%u PBOARD-IN items=%lu types: %s\n", lavista_macos_drag_trace_seq(),
                 static_cast<unsigned long>(pboard.pasteboardItems.count),
                 [[pboard.types componentsJoinedByString:@", "] UTF8String]);
  }

  const char *source = "staged";
  NSArray<NSURL *> *files = lavista_macos_consume_staged_drag_urls();
  if (files.count == 0)
  {
    files = lavista_macos_file_urls_on_pasteboard(pboard);
    source = "pasteboard";
  }
  if (files.count == 0)
  {
    return; // not a file drag we can honour: leave the gesture exactly as WebKit built it
  }

  NSMutableArray<NSString *> *paths = [NSMutableArray arrayWithCapacity:files.count];
  for (NSURL *url in files)
  {
    if (url.path != nil)
    {
      [paths addObject:url.path];
    }
  }
  [pboard addTypes:@[ @"NSFilenamesPboardType" ] owner:nil];
  [pboard setPropertyList:paths forType:@"NSFilenamesPboardType"];
  if (files.count == 1 && files.firstObject.absoluteString != nil)
  {
    [pboard addTypes:@[ NSPasteboardTypeFileURL ] owner:nil];
    [pboard setString:files.firstObject.absoluteString forType:NSPasteboardTypeFileURL];
  }
  if (lavista_macos_drag_trace_enabled())
  {
    std::fprintf(stderr, "[drag-trace] #%u ATTACH(%s) %lu file(s); items=%lu; pasteboard now carries: %s\n",
                 lavista_macos_drag_trace_seq(), source, static_cast<unsigned long>(files.count),
                 static_cast<unsigned long>(pboard.pasteboardItems.count),
                 [[pboard.types componentsJoinedByString:@", "] UTF8String]);
  }
}

static auto lavista_macos_install_drag_trace_probe() -> void
{
  static bool installed = false;
  if (installed)
  {
    return;
  }
  installed = true;

  Class targets[2] = {NSView.class, NSWindow.class};
  const char *names[2] = {"NSView", "NSWindow"};

  SEL begin_sel = @selector(beginDraggingSessionWithItems:event:source:);
  SEL image_sel = @selector(dragImage:at:offset:event:pasteboard:source:slideBack:);

  for (int i = 0; i < 2; ++i)
  {
    if (lavista_macos_class_implements_directly(targets[i], begin_sel))
    {
      Method existing = class_getInstanceMethod(targets[i], begin_sel);
      g_begin_drag_original[i] = method_getImplementation(existing);
      const int slot = i;
      const char *label = names[i];
      IMP trace_imp = imp_implementationWithBlock(
          ^NSDraggingSession *(id self_, NSArray<NSDraggingItem *> *items, NSEvent *event, id source) {
            if (lavista_macos_drag_trace_enabled())
            {
              std::fprintf(stderr, "[drag-trace] #%u BEGIN(%s) on=%s items=%lu\n",
                           lavista_macos_drag_trace_seq(), label, object_getClassName(self_),
                           static_cast<unsigned long>(items.count));
            }
            using BeginDragFn = NSDraggingSession *(*)(id, SEL, NSArray *, NSEvent *, id);
            return reinterpret_cast<BeginDragFn>(g_begin_drag_original[slot])(
                self_, @selector(beginDraggingSessionWithItems:event:source:), items, event, source);
          });
      method_setImplementation(existing, trace_imp);
    }

    if (lavista_macos_class_implements_directly(targets[i], image_sel))
    {
      Method existing = class_getInstanceMethod(targets[i], image_sel);
      g_drag_image_original[i] = method_getImplementation(existing);
      const int slot = i;
      const char *label = names[i];
      IMP trace_imp = imp_implementationWithBlock(
          ^void(id self_, NSImage *image, NSPoint at, NSSize offset, NSEvent *event,
                NSPasteboard *pboard, id source, BOOL slide_back) {
            if (lavista_macos_drag_trace_enabled())
            {
              std::fprintf(stderr, "[drag-trace] #%u DRAGIMAGE(%s) on=%s pasteboard=%s\n",
                           lavista_macos_drag_trace_seq(), label, object_getClassName(self_),
                           [[pboard.types componentsJoinedByString:@", "] UTF8String]);
            }
            // THE FIX: the session is about to carry this pasteboard, so the real files go on
            // it here -- the one place a page-initiated WebKit drag can still be corrected.
            lavista_macos_attach_drag_files(pboard);
            using DragImageFn = void (*)(id, SEL, NSImage *, NSPoint, NSSize, NSEvent *,
                                         NSPasteboard *, id, BOOL);
            reinterpret_cast<DragImageFn>(g_drag_image_original[slot])(
                self_, @selector(dragImage:at:offset:event:pasteboard:source:slideBack:), image, at,
                offset, event, pboard, source, slide_back);
          });
      method_setImplementation(existing, trace_imp);
    }
  }
  if (lavista_macos_drag_trace_enabled())
  {
    std::fprintf(stderr, "[drag-trace] probes installed on NSView and NSWindow (both selectors)\n");
  }
}

/* Install the native-app overrides on the WKWebView CLASS, exactly once.
 *
 * An earlier revision of this created a per-instance dynamic subclass and
 * object_setClass'd the live view. That crashed the app on launch with SIGTRAP
 * inside _NSSetRectValueAndNotify during the very next setFrame: -- swapping the isa
 * of an object whose frame is already under KVO observation (the vendored webview
 * library registers observers at creation) corrupts KVO's bookkeeping. Class-level
 * overrides touch no instance and no isa, so KVO is unaffected.
 *
 * Process-wide is the correct scope here: every WKWebView in an Axiom process is one
 * of ours (content or titlebar), so there is no third-party view to surprise. */
static auto lavista_macos_install_webview_class_overrides() -> void
{
  static bool installed = false;
  if (installed)
  {
    return;
  }
  installed = true;

  Class cls = WKWebView.class;
  if (cls == Nil)
  {
    return;
  }

  // Context menu: macOS has no delegate hook (WKUIDelegate's contextMenuConfiguration
  // callbacks are UIKit-only), and AppKit calls this on the view just before display.
  // Emptying the menu suppresses it -- AppKit shows nothing for a menu with no items.
  SEL menu_sel = @selector(willOpenMenu:withEvent:);
  IMP menu_imp = imp_implementationWithBlock(^(id self_, NSMenu *menu, NSEvent *event) {
    (void)self_;
    (void)event;
    [menu removeAllItems];
  });
  // v@:@@ -- void return, self, _cmd, NSMenu*, NSEvent*.
  if (!class_addMethod(cls, menu_sel, menu_imp, "v@:@@") &&
      lavista_macos_class_implements_directly(cls, menu_sel))
  {
    method_setImplementation(class_getInstanceMethod(cls, menu_sel), menu_imp);
  }

  /* Drag-out: promise the real files, not a string.
   *
   * WebKit builds the dragging items from the page's DataTransfer, and it will not
   * synthesise a file URL from a page-initiated drag (that would be a sandbox
   * escape). So an Explorer drag arrived at Finder carrying only text/plain and
   * text/uri-list, Finder took the string promise, and wrote a .textClipping
   * containing the path -- the reported bug.
   *
   * WebKit owns the drag pasteboard for the whole session, so the items have to be
   * replaced at the moment the session begins; anything written beforehand is
   * overwritten. NSURL conforms to NSPasteboardWriting and writes public.file-url,
   * which is exactly what Finder wants -- for files already on disk no file PROMISE
   * is needed, and directories work natively (something the Windows DownloadURL path
   * cannot do).
   */
  IMP drag_imp = imp_implementationWithBlock(
      ^NSDraggingSession *(id self_, NSArray<NSDraggingItem *> *items, NSEvent *event, id source) {
        NSArray<NSURL *> *staged = lavista_macos_consume_staged_drag_urls();
        if (lavista_macos_drag_trace_enabled())
        {
          std::fprintf(stderr, "[drag-trace] #%u BEGIN(WKWebView override) on=%s items=%lu staged=%lu\n",
                       lavista_macos_drag_trace_seq(), object_getClassName(self_),
                       static_cast<unsigned long>(items.count),
                       static_cast<unsigned long>(staged.count));
        }
        NSArray<NSDraggingItem *> *use = items;
        if (staged.count > 0)
        {
          NSDraggingItem *const model = items.firstObject;
          NSMutableArray<NSDraggingItem *> *replaced = [NSMutableArray arrayWithCapacity:staged.count];
          for (NSURL *url in staged)
          {
            NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:url];
            // Inherit the drag image WebKit had already prepared, so replacing the
            // payload does not change how the drag looks under the cursor.
            if (model != nil)
            {
              item.draggingFrame = model.draggingFrame;
              item.imageComponentsProvider = model.imageComponentsProvider;
            }
            [replaced addObject:item];
          }
          use = replaced;
        }
        // Forward to whatever implementation we displaced: the one WKWebView declared
        // (recorded when we replaced it), else NSView's. A block IMP has no super
        // context of its own, so the original is called directly.
        SEL sel = @selector(beginDraggingSessionWithItems:event:source:);
        IMP original = g_previous_begin_drag_imp;
        if (original == nullptr)
        {
          original = class_getMethodImplementation(class_getSuperclass(WKWebView.class), sel);
        }
        if (original == nullptr)
        {
          return nil;
        }
        using BeginDragFn = NSDraggingSession *(*)(id, SEL, NSArray *, NSEvent *, id);
        return reinterpret_cast<BeginDragFn>(original)(self_, sel, use, event, source);
      });
  // @@:@@@ -- object return, self, _cmd, NSArray*, NSEvent*, id.
  SEL drag_sel = @selector(beginDraggingSessionWithItems:event:source:);
  const bool drag_added = class_addMethod(cls, drag_sel, drag_imp, "@@:@@@");
  if (!drag_added && lavista_macos_class_implements_directly(cls, drag_sel))
  {
    Method existing = class_getInstanceMethod(cls, drag_sel);
    g_previous_begin_drag_imp = method_getImplementation(existing);
    method_setImplementation(existing, drag_imp);
  }
  if (lavista_macos_drag_trace_enabled())
  {
    std::fprintf(stderr, "[drag-trace] WKWebView override installed (%s)\n",
                 drag_added ? "added fresh; WKWebView does not declare the selector"
                            : "replaced WKWebView's own implementation");
  }
  lavista_macos_install_drag_trace_probe();
  lavista_macos_census_drag_apis();
}

/* ---- External OS file drop (S4 3B, darwin arm) --------------------------------------
 *
 * Dragging a file from Finder INTO the workbench had no host code at all on macOS: the resolver
 * seam was compiled out (window_management.cpp gated it on _WIN32/__linux__) and the frontend
 * swallowed the pathless DOM drop, so the gesture was inert.
 *
 * This is the missing last mile, and only that: raw OS paths -> resolve_and_dispatch_external_drop
 * -> the embedder's resolve_external_drop (doc 05 security matrix + validated shell.externalDrop
 * payload) -> one `lavista-external-drop` CustomEvent, which the platform-neutral workbench
 * contribution turns back into a synthetic drop over the existing Explorer/editor targets. That
 * tail is shared byte-for-byte with win64 and Linux.
 *
 * Shape: WKWebView is an NSView in OUR process, so -- as on Linux, and unlike windowed WebView2 --
 * the host CAN own the OS drop target, and must: WebKit's default for an uncancelled external file
 * drop is a top-level NAVIGATION to the dropped file:// URI, which would replace the workbench with
 * a raw file rendering.
 *
 * The interception is a class-level swizzle of WKWebView's NSDraggingDestination methods, the same
 * mechanism (and the same add-or-replace safety rule) the drag-out override above uses. It is NOT
 * process-wide in effect, though: each method first asks whether THIS view opted in
 * (lavista_macos_install_external_drop_capture marks content webviews, never title bars), and a
 * view that did not opt in is forwarded to WebKit's own implementation untouched.
 *
 * It is deliberately narrow, so nothing else regresses:
 *   - `draggingSource` is non-nil exactly when the drag SOURCE is this process, i.e. an in-app
 *     WebKit drag (explorer drags, editor tab DnD, the floating-editor tear-out). Those are
 *     declined here and fall straight through to WebKit, as before.
 *   - the drag must offer something AppKit can read as a FILE url. A browser link drag carries
 *     `public.url` with an http(s) URI and no file representation, so `FileURLsOnly` declines it
 *     and the link keeps WebKit's native DOM handling -- the peer of the Linux `_NETSCAPE_URL`
 *     decline and of a link arriving as CFSTR_INETURL rather than CF_HDROP on Windows.
 *   - the operation returned is NSDragOperationCopy and nothing else, ever. macOS lets the
 *     DESTINATION pick, and returning Move would have the source Finder delete the user's original.
 *
 * A drag this arm claims is claimed for its WHOLE sequence (entered/updated/exited/prepare/perform/
 * conclude are all answered here and never forwarded). Half-forwarding would leave WebKit holding
 * drag state for a session it is never told the end of. The visible cost is that the page sees no
 * dragover for an external file drag, so the workbench draws no drop highlight for one; the drop
 * itself lands correctly, and correctness of a file copy outranks the hover affordance. */

// Opt-in marker on the WKWebViews this host owns the drop for. @YES on a CONTENT view means
// "resolve and dispatch it"; @NO on a chrome (title-bar) view means "swallow it" -- the peer of
// win64's apply_webview2_no_external_drop. Without the second case a file dropped on the title bar
// would reach WebKit, whose default for an uncancelled external file drop is to NAVIGATE, and the
// title bar would be replaced by a rendering of the dropped file. The title bar document is not
// the workbench, so it carries none of the frontend's own drop guards.
static char LAVISTA_EXTERNAL_DROP_KEY;

// Implementations displaced on WKWebView, when WKWebView declared the selector itself. Null means
// we added a fresh override and there is nothing below us to forward to.
static IMP g_wk_dragging_entered_imp = nullptr;
static IMP g_wk_dragging_updated_imp = nullptr;
static IMP g_wk_dragging_exited_imp = nullptr;
static IMP g_wk_prepare_drag_imp = nullptr;
static IMP g_wk_perform_drag_imp = nullptr;
static IMP g_wk_conclude_drag_imp = nullptr;

static auto lavista_macos_view_owns_external_drop(id view) -> bool
{
  return view != nil && objc_getAssociatedObject(view, &LAVISTA_EXTERNAL_DROP_KEY) != nil;
}

// True when the view is marked as a chrome surface: it still CLAIMS the drag (so WebKit never
// navigates) but has nothing to route it to.
static auto lavista_macos_view_declines_external_drop(id view) -> bool
{
  id marker = view == nil ? nil : objc_getAssociatedObject(view, &LAVISTA_EXTERNAL_DROP_KEY);
  return [marker isKindOfClass:NSNumber.class] && ![(NSNumber *)marker boolValue];
}

// True for a drag this host should take over: a cross-process drag, onto a view that opted in,
// carrying at least one file URL.
static auto lavista_macos_claims_external_drop(id view, id<NSDraggingInfo> info) -> bool
{
  if (info == nil || !lavista_macos_view_owns_external_drop(view))
  {
    return false;
  }
  if (info.draggingSource != nil)
  {
    return false; // in-app WebKit drag: leave every bit of it to WebKit
  }
  NSPasteboard *pboard = info.draggingPasteboard;
  return pboard != nil && [pboard canReadObjectForClasses:@[ NSURL.class ]
                                                  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
}

// Drop point in the page's own CSS px. AppKit hands the location in WINDOW base coordinates with a
// bottom-left origin; the page counts from its top-left. The content webview fills its allocation
// with magnification pinned at 1.0, so a point IS a CSS px once the origin is flipped -- the same
// units win64 reads off the DOM drop event and Linux off the GTK widget.
static auto lavista_macos_drop_point_css(NSView *view, id<NSDraggingInfo> info, unsigned *out_x, unsigned *out_y)
    -> void
{
  const NSPoint local = [view convertPoint:info.draggingLocation fromView:nil];
  const CGFloat x = local.x;
  const CGFloat y = view.isFlipped ? local.y : (view.bounds.size.height - local.y);
  *out_x = x > 0.0 ? static_cast<unsigned>(x) : 0u;
  *out_y = y > 0.0 ? static_cast<unsigned>(y) : 0u;
}

static auto lavista_macos_perform_external_drop(NSView *view, id<NSDraggingInfo> info) -> bool
{
  NSArray *objects = [info.draggingPasteboard readObjectsForClasses:@[ NSURL.class ]
                                                            options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  std::vector<std::string> storage;
  storage.reserve(objects.count);
  for (id object in objects)
  {
    if (![object isKindOfClass:NSURL.class])
    {
      continue;
    }
    NSString *path = ((NSURL *)object).path;
    const char *utf8 = path.UTF8String;
    if (utf8 != nullptr && utf8[0] != '\0')
    {
      storage.emplace_back(utf8);
    }
  }
  if (storage.empty())
  {
    return false;
  }
  std::vector<const char *> argv;
  argv.reserve(storage.size());
  for (const std::string &path : storage)
  {
    argv.push_back(path.c_str());
  }
  unsigned x = 0;
  unsigned y = 0;
  lavista_macos_drop_point_css(view, info, &x, &y);
  // The resolve + dispatch tail lives in the module implementation unit (it owns the embedder's
  // resolver and the au logger), exactly as the popup title-bar build does.
  return lavista_macos_external_drop_dispatch((__bridge void *)view, x, y, argv.data(),
                                              static_cast<unsigned>(argv.size()));
}

static auto lavista_macos_install_external_drop_overrides() -> void
{
  static bool installed = false;
  if (installed)
  {
    return;
  }
  installed = true;

  Class cls = WKWebView.class;
  if (cls == Nil)
  {
    return;
  }

  // class_addMethod first (adds an override to WKWebView alone); replace only a method WKWebView
  // DECLARES ITSELF, never one it inherits -- rewriting an inherited NSView method would change
  // behaviour for every view in the process. Same rule as the drag-out override; see 09e36ea.
  const auto install = [cls](SEL sel, IMP imp, const char *types, IMP *previous) {
    *previous = nullptr;
    const char *how = "added fresh; WKWebView does not declare it";
    if (!class_addMethod(cls, sel, imp, types))
    {
      if (lavista_macos_class_implements_directly(cls, sel))
      {
        Method existing = class_getInstanceMethod(cls, sel);
        *previous = method_getImplementation(existing);
        method_setImplementation(existing, imp);
        how = "replaced WKWebView's own implementation";
      }
      else
      {
        how = "NOT installed (inherited elsewhere; refusing to rewrite a superclass method)";
      }
    }
    if (lavista_macos_drag_trace_enabled())
    {
      // Which of these WKWebView declares itself decides whether the non-claimed path has an
      // original to forward to, so it is worth recording rather than assuming.
      std::fprintf(stderr, "[drop-trace] %s: %s\n", sel_getName(sel), how);
    }
  };

  char drag_op_types[8];
  std::snprintf(drag_op_types, sizeof(drag_op_types), "%s@:@", @encode(NSDragOperation));
  char bool_types[8];
  std::snprintf(bool_types, sizeof(bool_types), "%s@:@", @encode(BOOL));

  install(@selector(draggingEntered:),
          imp_implementationWithBlock(^NSDragOperation(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              return NSDragOperationCopy;
            }
            if (g_wk_dragging_entered_imp == nullptr)
            {
              // AppKit's documented behaviour for a destination that does not implement
              // -draggingEntered: is to consult -draggingUpdated: instead. Reproduce it, so
              // adding an override where WKWebView declared none cannot silently make WebKit
              // refuse drags it used to accept.
              return [(id<NSDraggingDestination>)self_ draggingUpdated:info];
            }
            using Fn = NSDragOperation (*)(id, SEL, id);
            return reinterpret_cast<Fn>(g_wk_dragging_entered_imp)(self_, @selector(draggingEntered:), info);
          }),
          drag_op_types, &g_wk_dragging_entered_imp);

  install(@selector(draggingUpdated:),
          imp_implementationWithBlock(^NSDragOperation(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              // COPY and only COPY, for the whole drag: an external file drop must never become a
              // MOVE, which would have the source Finder delete the original.
              return NSDragOperationCopy;
            }
            if (g_wk_dragging_updated_imp == nullptr)
            {
              return NSDragOperationNone;
            }
            using Fn = NSDragOperation (*)(id, SEL, id);
            return reinterpret_cast<Fn>(g_wk_dragging_updated_imp)(self_, @selector(draggingUpdated:), info);
          }),
          drag_op_types, &g_wk_dragging_updated_imp);

  install(@selector(draggingExited:), imp_implementationWithBlock(^void(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              return; // ours for the whole sequence; WebKit was never told it started
            }
            if (g_wk_dragging_exited_imp == nullptr)
            {
              return;
            }
            using Fn = void (*)(id, SEL, id);
            reinterpret_cast<Fn>(g_wk_dragging_exited_imp)(self_, @selector(draggingExited:), info);
          }),
          "v@:@", &g_wk_dragging_exited_imp);

  install(@selector(prepareForDragOperation:), imp_implementationWithBlock(^BOOL(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              return YES;
            }
            if (g_wk_prepare_drag_imp == nullptr)
            {
              // YES, not NO: a destination that does not implement -prepareForDragOperation: is
              // treated by AppKit as having agreed, and answering NO here would stop
              // -performDragOperation: from ever being sent for drags that are not ours.
              return YES;
            }
            using Fn = BOOL (*)(id, SEL, id);
            return reinterpret_cast<Fn>(g_wk_prepare_drag_imp)(self_, @selector(prepareForDragOperation:), info);
          }),
          bool_types, &g_wk_prepare_drag_imp);

  install(@selector(performDragOperation:), imp_implementationWithBlock(^BOOL(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              // Not forwarded on purpose: WebKit never sees the drop, so it never delivers a DOM
              // `drop` to the page and never runs its file:// navigation default. On a chrome
              // surface that is the entire job -- swallow it and route nothing.
              if (lavista_macos_view_declines_external_drop(self_))
              {
                return YES;
              }
              return lavista_macos_perform_external_drop((NSView *)self_, info) ? YES : NO;
            }
            if (g_wk_perform_drag_imp == nullptr)
            {
              return NO;
            }
            using Fn = BOOL (*)(id, SEL, id);
            return reinterpret_cast<Fn>(g_wk_perform_drag_imp)(self_, @selector(performDragOperation:), info);
          }),
          bool_types, &g_wk_perform_drag_imp);

  install(@selector(concludeDragOperation:), imp_implementationWithBlock(^void(id self_, id<NSDraggingInfo> info) {
            if (lavista_macos_claims_external_drop(self_, info))
            {
              return;
            }
            if (g_wk_conclude_drag_imp == nullptr)
            {
              return;
            }
            using Fn = void (*)(id, SEL, id);
            reinterpret_cast<Fn>(g_wk_conclude_drag_imp)(self_, @selector(concludeDragOperation:), info);
          }),
          "v@:@", &g_wk_conclude_drag_imp);
}

static auto lavista_macos_mark_external_drop_view(void *view_raw, BOOL routes) -> void
{
  WKWebView *webview = (__bridge WKWebView *)view_raw;
  if (webview == nil || ![webview isKindOfClass:WKWebView.class])
  {
    return;
  }
  lavista_macos_install_external_drop_overrides();
  objc_setAssociatedObject(webview, &LAVISTA_EXTERNAL_DROP_KEY, @(routes), OBJC_ASSOCIATION_RETAIN_NONATOMIC);

  // AppKit only sends dragging-destination messages to a view that registered types, and
  // -registerForDraggedTypes: REPLACES the set -- so union rather than assign, or WebKit's own
  // drop handling (in-app DnD, text drags) would stop being offered anything.
  NSMutableArray<NSPasteboardType> *types = [NSMutableArray arrayWithArray:webview.registeredDraggedTypes ?: @[]];
  for (NSPasteboardType wanted in @[ NSPasteboardTypeFileURL, (NSPasteboardType) @"NSFilenamesPboardType" ])
  {
    if (![types containsObject:wanted])
    {
      [types addObject:wanted];
    }
  }
  [webview registerForDraggedTypes:types];
}

extern "C" void lavista_macos_install_external_drop_capture(void *view_raw)
{
  lavista_macos_mark_external_drop_view(view_raw, YES);
}

extern "C" void lavista_macos_install_external_drop_decline(void *view_raw)
{
  lavista_macos_mark_external_drop_view(view_raw, NO);
}

extern "C" void lavista_macos_eval_on_view(void *view_raw, const char *js_utf8)
{
  WKWebView *webview = (__bridge WKWebView *)view_raw;
  if (webview == nil || ![webview isKindOfClass:WKWebView.class] || js_utf8 == nullptr || js_utf8[0] == '\0')
  {
    return;
  }
  NSString *script = [NSString stringWithUTF8String:js_utf8];
  if (script == nil)
  {
    return;
  }
  [webview evaluateJavaScript:script completionHandler:nil];
}

/* The darwin peer of apply_webview2_native_app_settings (win64). Axiom is a native
 * application that happens to render with a web engine, so the engine's browser
 * affordances are all wrong here: they let a user reload the workbench, zoom it out
 * of layout, or navigate it away from itself.
 *
 * Applied to BOTH the content and titlebar webviews -- the titlebar had no handler
 * of any kind before, so right-clicking it produced a bare WebKit menu. */
extern "C" void lavista_macos_apply_native_app_settings(void *view_raw)
{
  WKWebView *webview = (__bridge WKWebView *)view_raw;
  if (webview == nil || ![webview isKindOfClass:WKWebView.class])
  {
    return;
  }

  // Plain instance properties: safe, and unrelated to the class overrides below.
  // Two-finger swipe would otherwise navigate the SPA back/forward out of the app.
  webview.allowsBackForwardNavigationGestures = NO;
  // Pinch-zoom would scale the workbench independently of its own zoom handling.
  webview.allowsMagnification = NO;
  // Force-touch link preview has no meaning for workbench links.
  webview.allowsLinkPreview = NO;

  // Context-menu and drag-out behaviour are installed on the CLASS, once, and so do
  // not depend on this call at all -- but installing here keeps the whole native-app
  // policy reachable from one place, and it runs before any window is shown.
  lavista_macos_install_webview_class_overrides();
}

extern "C" void lavista_macos_install_new_window_handler(void *content_raw)
{
  WKWebView *webview = (__bridge WKWebView *)content_raw;
  if (webview == nil)
  {
    return;
  }
  id old_delegate = webview.UIDelegate;
  webview.UIDelegate = nil;
  if (old_delegate != nil)
  {
    (void)CFBridgingRelease((__bridge CFTypeRef)old_delegate);
  }
  LaVistaWKUIDelegate *delegate = [[LaVistaWKUIDelegate alloc] init];
  (void)CFBridgingRetain(delegate);
  webview.UIDelegate = delegate;
}

extern "C" bool lavista_macos_write_clipboard(const char *utf8, std::size_t size)
{
  if (utf8 == nullptr)
  {
    return false;
  }
  NSString *text = [[NSString alloc] initWithBytes:utf8 length:size encoding:NSUTF8StringEncoding];
  if (text == nil)
  {
    return false;
  }
  NSPasteboard *pasteboard = NSPasteboard.generalPasteboard;
  [pasteboard clearContents];
  return [pasteboard setString:text forType:NSPasteboardTypeString];
}

extern "C" char *lavista_macos_read_clipboard()
{
  NSString *text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
  return text == nil ? nullptr : strdup(text.UTF8String);
}

// The system WebKit framework's version, for the host bootstrap's
// renderer.engineVersion -- the macOS peer of the win64 WebView2 runtime-version
// query and the Linux webkit_get_*_version accessors. Static: it is a property
// of the loaded framework and needs no WKWebView instance.
//
// There is no WKWebView API that reports the engine version, so it is read from
// the framework bundle. bundleWithIdentifier: is the accurate form -- it answers
// for the WebKit actually loaded into THIS process, which is the one the webviews
// will use -- and it works here only because LaVista links -framework WebKit, so
// the bundle is always already loaded. The path lookup behind it is a
// belt-and-braces fallback, not the primary route. nullptr means "unknown", which
// the caller turns into the empty string the Windows branch also returns.
extern "C" char *lavista_macos_webkit_version()
{
  NSBundle *bundle = [NSBundle bundleWithIdentifier:@"com.apple.WebKit"];
  if (bundle == nil)
  {
    bundle = [NSBundle bundleWithPath:@"/System/Library/Frameworks/WebKit.framework"];
  }
  if (bundle == nil)
  {
    return nullptr;
  }
  NSDictionary *info = bundle.infoDictionary;
  id version = info[@"CFBundleShortVersionString"];
  if (![version isKindOfClass:[NSString class]])
  {
    version = info[@"CFBundleVersion"];
  }
  if (![version isKindOfClass:[NSString class]])
  {
    return nullptr;
  }
  const char *utf8 = ((NSString *)version).UTF8String;
  return utf8 == nullptr ? nullptr : strdup(utf8);
}

extern "C" void lavista_macos_free_string(char *value) { std::free(value); }
