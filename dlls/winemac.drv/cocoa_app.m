/*
 * MACDRV Cocoa application class
 *
 * Copyright 2011, 2012, 2013 Ken Thomases for CodeWeavers Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#import "config.h"
#import "macdrv.h"

#import "cocoa_app.h"
#import "cocoa_cursorclipping.h"
#import "cocoa_event.h"
#import "cocoa_window.h"

#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"

WINE_DEFAULT_DEBUG_CHANNEL(macdrv);

static NSString* const WineAppWaitQueryResponseMode = @"WineAppWaitQueryResponseMode";

// Posted in this process by winecoreaudio.drv around the system prompt for
// microphone access.
static NSString* const WineWillShowPermissionDialogNotification = @"WineWillShowPermissionDialogNotification";
static NSString* const WineDidShowPermissionDialogNotification = @"WineDidShowPermissionDialogNotification";

// Private notifications that are reliably dispatched when a window is moved by dragging its titlebar.
// The object of the notification is the window being dragged.
// Available in macOS 10.12+
static NSString* const NSWindowWillStartDraggingNotification = @"NSWindowWillStartDraggingNotification";
static NSString* const NSWindowDidEndDraggingNotification = @"NSWindowDidEndDraggingNotification";

// Internal distributed notification to handle cooperative app activation in Sonoma.
static NSString* const WineAppWillActivateNotification = @"WineAppWillActivateNotification";
static NSString* const WineActivatingAppPIDKey = @"ActivatingAppPID";
static NSString* const WineActivatingAppPrefixKey = @"ActivatingAppPrefix";
static NSString* const WineActivatingAppConfigDirKey = @"ActivatingAppConfigDir";

/* How long after activation or a window, full-screen or display change the
   cursor is set again without trusting +[NSCursor currentCursor], and the
   least time between two such sets driven by mouse moves. */
static const NSTimeInterval WineCursorReassertInterval = 0.5;
static const NSTimeInterval WineCursorReassertMoveSpacing = 0.05;

/* How often the cursor on the screen is checked while the program hides it. */
static const NSTimeInterval WineHiddenCursorCheckInterval = 0.25;


#if !defined(MAC_OS_VERSION_14_0) || MAC_OS_X_VERSION_MAX_ALLOWED < MAC_OS_VERSION_14_0
@interface NSApplication (CooperativeActivationSelectorsForOldSDKs)

    - (void)activate;
    - (void)yieldActivationToApplication:(NSRunningApplication *)application;
    - (void)yieldActivationToApplicationWithBundleIdentifier:(NSString *)bundleIdentifier;

@end

@interface NSRunningApplication (CooperativeActivationSelectorsForOldSDKs)

    - (BOOL)activateFromApplication:(NSRunningApplication *)application
                            options:(NSApplicationActivationOptions)options;

@end
#endif


/***********************************************************************
 *              WineLocalizedString
 *
 * Look up a localized string by its ID in the dictionary.
 */
static NSString* WineLocalizedString(unsigned int stringID)
{
    return ((NSDictionary*)localized_strings)[@(stringID)];
}


@implementation WineApplication

@synthesize wineController;

    - (void) sendEvent:(NSEvent*)anEvent
    {
        if (![wineController handleEvent:anEvent])
        {
            [super sendEvent:anEvent];
            [wineController didSendEvent:anEvent];
        }
    }

    - (void) setWineController:(WineApplicationController*)newController
    {
        wineController = newController;
        [self setDelegate:wineController];
    }

@end


@interface WineApplicationController ()

@property (readwrite, copy, nonatomic) NSEvent* lastFlagsChanged;
@property (copy, nonatomic) NSArray* cursorFrames;
@property (retain, nonatomic) NSTimer* cursorTimer;
@property (retain, nonatomic) NSCursor* cursor;
@property (retain, nonatomic) NSImage* applicationIcon;
@property (readonly, nonatomic) BOOL inputSourceIsInputMethod;
@property (retain, nonatomic) WineWindow* mouseCaptureWindow;

    - (void) setupObservations;
    - (void) applicationDidBecomeActive:(NSNotification *)notification;

    static void PerformRequest(void *info);

@end


@implementation WineApplicationController

    @synthesize keyboardType, lastFlagsChanged;
    @synthesize temporarilyIgnoreResignEventsForDialog;
    @synthesize applicationIcon;
    @synthesize cursorFrames, cursorTimer, cursor;
    @synthesize mouseCaptureWindow;
    @synthesize lastSetCursorPositionTime;

    + (void) initialize
    {
        if (self == [WineApplicationController class])
        {
            NSDictionary<NSString *, id> *defaults =
            @{
                @"NSQuotedKeystrokeBinding" : @"",
                    @"NSRepeatCountBinding" : @"",
                @"ApplePressAndHoldEnabled" : @NO,
                /* AppKit sets up AutoFill for the content view's input
                   context, which starts a
                   com.apple.SafariPlatformSupport.Helper process for every
                   process that shows a window. */
                @"NSEnableTextInputContextBasedAutoFill" : @NO
            };

            [[NSUserDefaults standardUserDefaults] registerDefaults:defaults];

            [NSWindow setAllowsAutomaticWindowTabbing:NO];
        }
    }

    + (WineApplicationController*) sharedController
    {
        static WineApplicationController* sharedController;
        static dispatch_once_t once;

        dispatch_once(&once, ^{
            sharedController = [[self alloc] init];
        });

        return sharedController;
    }

    - (id) init
    {
        self = [super init];
        if (self != nil)
        {
            CFRunLoopSourceContext context = { 0 };
            context.perform = PerformRequest;
            requestSource = CFRunLoopSourceCreate(NULL, 0, &context);
            if (!requestSource)
            {
                [self release];
                return nil;
            }
            CFRunLoopAddSource(CFRunLoopGetMain(), requestSource, kCFRunLoopCommonModes);
            CFRunLoopAddSource(CFRunLoopGetMain(), requestSource, (CFStringRef)WineAppWaitQueryResponseMode);

            requests =  [[NSMutableArray alloc] init];
            requestsManipQueue = dispatch_queue_create("org.winehq.WineAppRequestManipQueue", NULL);

            eventQueues = [[NSMutableArray alloc] init];
            eventQueuesLock = [[NSLock alloc] init];

            keyWindows = [[NSMutableArray alloc] init];

            originalDisplayModes = [[NSMutableDictionary alloc] init];
            latentDisplayModes = [[NSMutableDictionary alloc] init];
            reportedLatentDisplayModes = [[NSMutableDictionary alloc] init];

            windowsBeingDragged = [[NSMutableSet alloc] init];

            if (!requests || !requestsManipQueue || !eventQueues || !eventQueuesLock ||
                !keyWindows || !originalDisplayModes || !latentDisplayModes ||
                !reportedLatentDisplayModes)
            {
                [self release];
                return nil;
            }

            [self setupObservations];

            keyboardType = LMGetKbdType();

            if ([NSApp isActive])
                [self applicationDidBecomeActive:nil];
        }
        return self;
    }

    - (void) dealloc
    {
        [windowsBeingDragged release];
        [cursor release];
        [screenFrameCGRects release];
        [applicationIcon release];
        [clipCursorHandler release];
        [cursorTimer release];
        [cursorFrames release];
        [builtCursorFrames release];
        [reportedLatentDisplayModes release];
        [latentDisplayModes release];
        [originalDisplayModes release];
        [keyWindows release];
        [eventQueues release];
        [eventQueuesLock release];
        if (requestsManipQueue) dispatch_release(requestsManipQueue);
        [requests release];
        if (requestSource)
        {
            CFRunLoopSourceInvalidate(requestSource);
            CFRelease(requestSource);
        }
        CGDisplayRemoveReconfigurationCallback(DisplayReconfigCallback, NULL);
        [super dealloc];
    }

    - (void) transformProcessToForeground:(BOOL)activateIfTransformed
    {
        if ([NSApp activationPolicy] != NSApplicationActivationPolicyRegular)
        {
            NSMenu* mainMenu;
            NSMenu* submenu;
            NSString* bundleName;
            NSString* title;
            NSMenuItem* item;

            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

            if (activateIfTransformed)
                [self tryToActivateIgnoringOtherApps:YES];

            if (!enable_app_nap)
            {
                [[[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                                reason:@"Running Windows program"] retain]; // intentional leak
            }

            mainMenu = [[[NSMenu alloc] init] autorelease];

            // Application menu
            submenu = [[[NSMenu alloc] initWithTitle:WineLocalizedString(STRING_MENU_WINE)] autorelease];
            bundleName = [[NSBundle mainBundle] objectForInfoDictionaryKey:(NSString*)kCFBundleNameKey];

            if ([bundleName length])
                title = [NSString stringWithFormat:WineLocalizedString(STRING_MENU_ITEM_HIDE_APPNAME), bundleName];
            else
                title = WineLocalizedString(STRING_MENU_ITEM_HIDE);
            item = [submenu addItemWithTitle:title action:@selector(hide:) keyEquivalent:@""];

            item = [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_HIDE_OTHERS)
                                      action:@selector(hideOtherApplications:)
                               keyEquivalent:@"h"];
            [item setKeyEquivalentModifierMask:NSEventModifierFlagCommand | NSEventModifierFlagOption];

            item = [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_SHOW_ALL)
                                      action:@selector(unhideAllApplications:)
                               keyEquivalent:@""];

            [submenu addItem:[NSMenuItem separatorItem]];

            if ([bundleName length])
                title = [NSString stringWithFormat:WineLocalizedString(STRING_MENU_ITEM_QUIT_APPNAME), bundleName];
            else
                title = WineLocalizedString(STRING_MENU_ITEM_QUIT);
            item = [submenu addItemWithTitle:title action:@selector(terminate:) keyEquivalent:@"q"];
            [item setKeyEquivalentModifierMask:NSEventModifierFlagCommand | NSEventModifierFlagOption];
            item = [[[NSMenuItem alloc] init] autorelease];
            [item setTitle:WineLocalizedString(STRING_MENU_WINE)];
            [item setSubmenu:submenu];
            [mainMenu addItem:item];

            // Window menu
            submenu = [[[NSMenu alloc] initWithTitle:WineLocalizedString(STRING_MENU_WINDOW)] autorelease];
            [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_MINIMIZE)
                               action:@selector(performMiniaturize:)
                        keyEquivalent:@""];
            [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_ZOOM)
                               action:@selector(performZoom:)
                        keyEquivalent:@""];
            item = [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_ENTER_FULL_SCREEN)
                                      action:@selector(toggleFullScreen:)
                               keyEquivalent:@"f"];
            [item setKeyEquivalentModifierMask:NSEventModifierFlagCommand |
                                               NSEventModifierFlagOption |
                                               NSEventModifierFlagControl];
            [submenu addItem:[NSMenuItem separatorItem]];
            [submenu addItemWithTitle:WineLocalizedString(STRING_MENU_ITEM_BRING_ALL_TO_FRONT)
                               action:@selector(arrangeInFront:)
                        keyEquivalent:@""];
            item = [[[NSMenuItem alloc] init] autorelease];
            [item setTitle:WineLocalizedString(STRING_MENU_WINDOW)];
            [item setSubmenu:submenu];
            [mainMenu addItem:item];

            [NSApp setMainMenu:mainMenu];
            [NSApp setWindowsMenu:submenu];

            [NSApp setApplicationIconImage:self.applicationIcon];
        }
    }

    - (BOOL) waitUntilQueryDone:(bool*)done timeout:(NSDate*)timeout processEvents:(BOOL)processEvents
    {
        PerformRequest(NULL);

        do
        {
            if (processEvents)
            {
                @autoreleasepool
                {
                    NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                        untilDate:timeout
                                                           inMode:NSDefaultRunLoopMode
                                                          dequeue:YES];
                    if (event)
                        [NSApp sendEvent:event];
                }
            }
            else
                [[NSRunLoop currentRunLoop] runMode:WineAppWaitQueryResponseMode beforeDate:timeout];
        } while (!*done && [timeout timeIntervalSinceNow] >= 0);

        return *done;
    }

    - (BOOL) registerEventQueue:(WineEventQueue*)queue
    {
        [eventQueuesLock lock];
        [eventQueues addObject:queue];
        [eventQueuesLock unlock];
        return TRUE;
    }

    - (void) unregisterEventQueue:(WineEventQueue*)queue
    {
        [eventQueuesLock lock];
        [eventQueues removeObjectIdenticalTo:queue];
        [eventQueuesLock unlock];
    }

    - (void) computeEventTimeAdjustmentFromTicks:(unsigned long long)tickcount uptime:(uint64_t)uptime_ns
    {
        eventTimeAdjustment = (tickcount / 1000.0) - (uptime_ns / (double)NSEC_PER_SEC);
    }

    - (double) ticksForEventTime:(NSTimeInterval)eventTime
    {
        return (eventTime + eventTimeAdjustment) * 1000;
    }

    - (void) windowGotFocus:(WineWindow*)window
    {
        [self windowGotFocus:window requested:NO];
    }

    /* requested: Wine made the window key itself, for a window that Windows
       had made the foreground window. */
    - (void) windowGotFocus:(WineWindow*)window requested:(BOOL)requested
    {
        HWND hwnd = macdrv_get_window_hwnd(window);

        if (hwnd && !macdrv_window_got_focus(hwnd, requested))
            [self windowRejectedFocus:window];
    }

    - (void) windowRejectedFocus:(WineWindow*)window
    {
        NSMutableArray* windows = [keyWindows mutableCopy];
        /* makeKeyWindow can recursively reject focus, so each level needs its own reference. */
        NSMutableSet* tried = triedWindows ? [triedWindows retain] : [[NSMutableSet alloc] init];
        NSNumber* windowNumber;

        for (windowNumber in [NSWindow windowNumbersWithOptions:NSWindowNumberListAllSpaces])
        {
            WineWindow* candidate = (WineWindow*)[NSApp windowWithWindowNumber:[windowNumber integerValue]];
            if ([candidate isKindOfClass:[WineWindow class]] && [candidate screen] &&
                ![windows containsObject:candidate])
                [windows addObject:candidate];
        }

        triedWindows = tried;
        [tried addObject:window];
        for (window in windows)
        {
            if (![tried containsObject:window] && [window canBecomeKeyWindow])
            {
                [window makeKeyWindow];
                break;
            }
        }
        triedWindows = nil;
        [tried release];
        [windows release];
    }

    static BOOL EqualInputSource(TISInputSourceRef source1, TISInputSourceRef source2)
    {
        if (!source1 && !source2)
            return TRUE;
        if (!source1 || !source2)
            return FALSE;
        return CFEqual(source1, source2);
    }

    - (void) keyboardSelectionDidChange:(BOOL)force
    {
        TISInputSourceRef inputSource, inputSourceLayout;

        if (!force)
        {
            NSTextInputContext* context = [NSTextInputContext currentInputContext];
            if (!context || ![context client])
                return;
        }

        inputSource = TISCopyCurrentKeyboardInputSource();
        inputSourceLayout = TISCopyCurrentKeyboardLayoutInputSource();
        if (!force && EqualInputSource(inputSource, lastKeyboardInputSource) &&
            EqualInputSource(inputSourceLayout, lastKeyboardLayoutInputSource))
        {
            if (inputSource) CFRelease(inputSource);
            if (inputSourceLayout) CFRelease(inputSourceLayout);
            return;
        }

        if (lastKeyboardInputSource)
            CFRelease(lastKeyboardInputSource);
        lastKeyboardInputSource = inputSource;
        if (lastKeyboardLayoutInputSource)
            CFRelease(lastKeyboardLayoutInputSource);
        lastKeyboardLayoutInputSource = inputSourceLayout;

        if (inputSourceLayout)
        {
            CFDataRef uchr;
            uchr = TISGetInputSourceProperty(inputSourceLayout,
                    kTISPropertyUnicodeKeyLayoutData);
            if (uchr)
            {
                macdrv_event* event;
                WineEventQueue* queue;

                event = macdrv_create_event(KEYBOARD_CHANGED, nil);
                event->keyboard_changed.keyboard_type = self.keyboardType;
                event->keyboard_changed.iso_keyboard = (KBGetLayoutType(self.keyboardType) == kKeyboardISO);
                event->keyboard_changed.uchr = CFDataCreateCopy(NULL, uchr);
                event->keyboard_changed.input_source = (TISInputSourceRef)CFRetain(inputSource);

                if (event->keyboard_changed.uchr)
                {
                    [eventQueuesLock lock];

                    for (queue in eventQueues)
                        [queue postEvent:event];

                    [eventQueuesLock unlock];
                }

                macdrv_release_event(event);
            }
        }
    }

    - (void) keyboardSelectionDidChange
    {
        TRACE("\n");
        [self keyboardSelectionDidChange:NO];
    }

    - (void) setKeyboardType:(CGEventSourceKeyboardType)newType
    {
        if (newType != keyboardType)
        {
            keyboardType = newType;
            [self keyboardSelectionDidChange:YES];
        }
    }

    - (void) enabledKeyboardInputSourcesChanged
    {
        TRACE("\n");
        macdrv_layout_list_needs_update = TRUE;
    }

    - (CGFloat) primaryScreenHeight
    {
        if (!primaryScreenHeightValid)
        {
            NSArray* screens = [NSScreen screens];
            NSUInteger count = [screens count];
            if (count)
            {
                NSUInteger size;
                CGRect* rect;
                NSScreen* screen;

                primaryScreenHeight = NSHeight([screens[0] frame]);
                primaryScreenHeightValid = TRUE;

                size = count * sizeof(CGRect);
                if (!screenFrameCGRects)
                    screenFrameCGRects = [[NSMutableData alloc] initWithLength:size];
                else
                    [screenFrameCGRects setLength:size];

                rect = [screenFrameCGRects mutableBytes];
                for (screen in screens)
                {
                    CGRect temp = NSRectToCGRect([screen frame]);
                    temp.origin.y = primaryScreenHeight - CGRectGetMaxY(temp);
                    *rect++ = temp;
                }
            }
            else
                return 1280; /* arbitrary value */
        }

        return primaryScreenHeight;
    }

    - (NSPoint) flippedMouseLocation:(NSPoint)point
    {
        /* This relies on the fact that Cocoa's mouse location points are
           actually off by one (precisely because they were flipped from
           Quartz screen coordinates using this same technique). */
        point.y = [self primaryScreenHeight] - point.y;
        return point;
    }

    - (void) flipRect:(NSRect*)rect
    {
        // We don't use -primaryScreenHeight here so there's no chance of having
        // out-of-date cached info.  This method is called infrequently enough
        // that getting the screen height each time is not prohibitively expensive.
        rect->origin.y = NSMaxY([[NSScreen screens][0] frame]) - NSMaxY(*rect);
    }

    - (WineWindow*) frontWineWindow
    {
        NSNumber* windowNumber;
        for (windowNumber in [NSWindow windowNumbersWithOptions:NSWindowNumberListAllSpaces])
        {
            NSWindow* window = [NSApp windowWithWindowNumber:[windowNumber integerValue]];
            if ([window isKindOfClass:[WineWindow class]] && [window screen])
                return (WineWindow*)window;
        }

        return nil;
    }

    - (void) adjustWindowLevels:(BOOL)active
    {
        NSArray* windowNumbers;
        NSMutableArray* wineWindows;
        NSNumber* windowNumber;
        NSUInteger nextFloatingIndex = 0;
        __block NSInteger maxLevel = NSIntegerMin;
        __block NSInteger maxNonfloatingLevel = NSNormalWindowLevel;
        /* Windows with WS_EX_TOPMOST should have a window level higher than the macOS dock */
        __block NSInteger minFloatingLevel = kCGDockWindowLevel + 1;
        __block WineWindow* prev = nil;
        WineWindow* window;

        if ([NSApp isHidden]) return;

        windowNumbers = [NSWindow windowNumbersWithOptions:0];
        wineWindows = [[NSMutableArray alloc] initWithCapacity:[windowNumbers count]];

        // For the most part, we rely on the window server's ordering of the windows
        // to be authoritative.  The one exception is if the "floating" property of
        // one of the windows has been changed, it may be in the wrong level and thus
        // in the order.  This method is what's supposed to fix that up.  So build
        // a list of Wine windows sorted first by floating-ness and then by order
        // as indicated by the window server.
        for (windowNumber in windowNumbers)
        {
            window = (WineWindow*)[NSApp windowWithWindowNumber:[windowNumber integerValue]];
            if ([window isKindOfClass:[WineWindow class]])
            {
                if (window.floating)
                    [wineWindows insertObject:window atIndex:nextFloatingIndex++];
                else
                    [wineWindows addObject:window];
            }
        }

        [NSAnimationContext beginGrouping];

        // Go from back to front so that all windows in front of one which is
        // elevated for full-screen are also elevated.
        [wineWindows enumerateObjectsWithOptions:NSEnumerationReverse
                                      usingBlock:^(id obj, NSUInteger idx, BOOL *stop){
            WineWindow* window = (WineWindow*)obj;
            NSInteger origLevel = [window level];
            NSInteger newLevel = [window minimumLevelForActive:active];

            /* The Dock is hidden while a window covers the screen. */
            if (window.floating && !window.fullscreen)
            {
                if (minFloatingLevel <= maxNonfloatingLevel)
                    minFloatingLevel = maxNonfloatingLevel + 1;
                if (newLevel < minFloatingLevel)
                    newLevel = minFloatingLevel;
            }

            if (newLevel < maxLevel)
                newLevel = maxLevel;
            else
                maxLevel = newLevel;

            if (!window.floating && maxNonfloatingLevel < newLevel)
                maxNonfloatingLevel = newLevel;

            if (newLevel != origLevel)
            {
                [window setLevel:newLevel];

                if (origLevel < newLevel)
                {
                    // If we increased the level, the window should be toward the
                    // back of its new level (but still ahead of the previous
                    // windows we did this to).
                    if (prev)
                        [window orderWindow:NSWindowAbove relativeTo:[prev windowNumber]];
                    else
                        [window orderBack:nil];
                }
                else
                {
                    // If we decreased the level, we want the window at the top
                    // of its new level. -setLevel: is documented to do that on
                    // its own, but that's buggy on Ventura. Since we're looping
                    // back-to-front here, -orderFront: will do the right thing.
                    [window orderFront:nil];
                }
            }

            prev = window;
        }];

        [NSAnimationContext endGrouping];

        [wineWindows release];

        // The above took care of the visible windows on the current space.  That
        // leaves windows on other spaces, minimized windows, and windows which
        // are not ordered in.  We want to leave windows on other spaces alone
        // so the space remains just as they left it (when viewed in Exposé or
        // Mission Control, for example).  We'll adjust the window levels again
        // after we switch to another space, anyway.  Windows which aren't
        // ordered in will be handled when we order them in.  Minimized windows
        // on the current space should be set to the level they would have gotten
        // if they were at the front of the windows with the same floating-ness,
        // because that's where they'll go if/when they are unminimized.  Again,
        // for good measure we'll adjust window levels again when a window is
        // unminimized, too.
        for (window in [NSApp windows])
        {
            if ([window isKindOfClass:[WineWindow class]] && [window isMiniaturized] &&
                [window isOnActiveSpace])
            {
                NSInteger origLevel = [window level];
                NSInteger newLevel = [window minimumLevelForActive:YES];
                NSInteger maxLevelForType = window.floating ? maxLevel : maxNonfloatingLevel;

                if (newLevel < maxLevelForType)
                    newLevel = maxLevelForType;

                if (newLevel != origLevel)
                    [window setLevel:newLevel];
            }
        }

        [self updateFullscreenPresentation:active];
    }

    /* While the application is active and a visible window covers the screen
       with the menu bar, hide the Dock and menu bar.  macOS restores them for
       other applications on its own, so they are left alone while the
       application is inactive: setting them from applicationWillResignActive:
       makes the window server bring the application back to the front, and
       Cmd-Tab away from a full-screen game bounced straight back into it.
       applicationDidBecomeActive: computes them again. */
    - (void) updateFullscreenPresentation:(BOOL)active
    {
        NSApplicationPresentationOptions current = [NSApp presentationOptions];
        NSApplicationPresentationOptions options = current & NSApplicationPresentationDisableCursorLocationAssistance;
        WineWindow* window;

        if (!active) return;

        /* AppKit owns the options of a window in native fullscreen. */
        if (current & NSApplicationPresentationFullScreen) return;

        /* -miniaturize: only starts a minimize: the window stays visible and
           not miniaturized until the window manager has answered and AppKit
           has asked the Dock.  A Dock that is hidden by then holds the request
           back, and AppKit waits 8 s for it on the main thread.  So the Dock
           stays as -prepareToMiniaturize left it until windowDidMiniaturize:
           comes here again. */
        for (window in [NSApp windows])
        {
            if ([window isKindOfClass:[WineWindow class]] && window.miniaturizing && ![window isMiniaturized])
                return;
        }

        if (![self areDisplaysCaptured])
        {
            for (window in [NSApp windows])
            {
                if ([window isKindOfClass:[WineWindow class]] && [window isVisible] &&
                    ![window isMiniaturized] && [window isOnActiveSpace] && [window coversMenuBarScreen])
                {
                    options |= NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
                    break;
                }
            }
        }

        if (options != current)
        {
            [NSApp setPresentationOptions:options];
            [self reassertCursorSoon];
        }
    }

    /* AppKit silently ignores -miniaturize: while the Dock is hidden through
       the presentation options, which would leave a window Windows considers
       minimized on the screen with nothing to restore it from.  Show the Dock
       and menu bar first; -updateFullscreenPresentation: hides them again
       after the minimize if a window still covers the screen. */
    - (void) prepareToMiniaturize
    {
        NSApplicationPresentationOptions hidden = NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
        NSApplicationPresentationOptions current = [NSApp presentationOptions];

        if ((current & ~NSApplicationPresentationDisableCursorLocationAssistance) == hidden)
            [NSApp setPresentationOptions:current & ~hidden];
    }

    - (void) adjustWindowLevels
    {
        [self adjustWindowLevels:[NSApp isActive]];
        /* Runs after windows were ordered in or out. */
        [self reassertCursorSoon];
        if ([clipCursorHandler respondsToSelector:@selector(updateConfinement)])
            [clipCursorHandler updateConfinement];
    }

    - (void) updateFullscreenWindows
    {
        [self reassertCursorSoon];

        if (capture_displays_for_fullscreen && [NSApp isActive])
        {
            BOOL anyFullscreen = FALSE;
            NSNumber* windowNumber;
            for (windowNumber in [NSWindow windowNumbersWithOptions:0])
            {
                WineWindow* window = (WineWindow*)[NSApp windowWithWindowNumber:[windowNumber integerValue]];
                if ([window isKindOfClass:[WineWindow class]] && window.fullscreen)
                {
                    anyFullscreen = TRUE;
                    break;
                }
            }

            if (anyFullscreen)
            {
                if (displaysCapturedForFullscreen || CGCaptureAllDisplays() == CGDisplayNoErr)
                    displaysCapturedForFullscreen = TRUE;
            }
            /* Releasing the displays also restores the user's modes, so while
               a mode is changed the capture stays until the mode is restored. */
            else if (displaysCapturedForFullscreen && ![originalDisplayModes count])
            {
                if (CGReleaseAllDisplays() == CGDisplayNoErr)
                    displaysCapturedForFullscreen = FALSE;
            }
        }
    }

    - (void) activeSpaceDidChange
    {
        TRACE("\n");
        [self updateFullscreenWindows];
        [self adjustWindowLevels];
    }

    - (void) sendDisplaysChanged:(BOOL)activating
    {
        macdrv_event* event;
        WineEventQueue* queue;

        event = macdrv_create_event(DISPLAYS_CHANGED, nil);
        event->displays_changed.activating = activating;

        [eventQueuesLock lock];

        // If we're activating, then we just need one of our threads to get the
        // event, so it can send it directly to the desktop window.  Otherwise,
        // we need all of the threads to get it because we don't know which owns
        // the desktop window and only that one will do anything with it.
        if (activating) event->deliver = 1;

        for (queue in eventQueues)
            [queue postEvent:event];
        [eventQueuesLock unlock];

        macdrv_release_event(event);
    }

    static double display_mode_refresh_rate(CGDisplayModeRef mode)
    {
        double refresh = CGDisplayModeGetRefreshRate(mode);
        return refresh ? refresh : 60;
    }

    // We can compare two modes directly using CFEqual, but that may require that
    // they are identical to a level that we don't need.  In particular, when the
    // OS switches between the integrated and discrete GPUs, the set of display
    // modes can change in subtle ways.  We're interested in whether two modes
    // match in their most salient features, even if they aren't identical.
    - (BOOL) mode:(CGDisplayModeRef)mode1 matchesMode:(CGDisplayModeRef)mode2
    {
        NSString *encoding1, *encoding2;
        uint32_t ioflags1, ioflags2, different;
        double refresh1, refresh2;

        if (CGDisplayModeGetWidth(mode1) != CGDisplayModeGetWidth(mode2)) return FALSE;
        if (CGDisplayModeGetHeight(mode1) != CGDisplayModeGetHeight(mode2)) return FALSE;
        if (CGDisplayModeGetPixelWidth(mode1) != CGDisplayModeGetPixelWidth(mode2)) return FALSE;
        if (CGDisplayModeGetPixelHeight(mode1) != CGDisplayModeGetPixelHeight(mode2)) return FALSE;

        encoding1 = [(NSString*)CGDisplayModeCopyPixelEncoding(mode1) autorelease];
        encoding2 = [(NSString*)CGDisplayModeCopyPixelEncoding(mode2) autorelease];
        if (![encoding1 isEqualToString:encoding2]) return FALSE;

        ioflags1 = CGDisplayModeGetIOFlags(mode1);
        ioflags2 = CGDisplayModeGetIOFlags(mode2);
        different = ioflags1 ^ ioflags2;
        if (different & (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeStretchedFlag |
                         kDisplayModeInterlacedFlag | kDisplayModeTelevisionFlag))
            return FALSE;

        refresh1 = display_mode_refresh_rate(mode1);
        refresh2 = display_mode_refresh_rate(mode2);
        if (fabs(refresh1 - refresh2) > 0.1) return FALSE;

        return TRUE;
    }

    // CoreGraphics lists modes whose rates are under 0.1 Hz apart, such as
    // 59.94 and 60 Hz, as separate modes, and the driver lists them to
    // Windows as 59 and 60 Hz.  The match above takes such a pair for one
    // mode; this tells them apart.  One rate of a pair is 1000/1001 of the
    // other, at least 0.023 Hz below it from 24 Hz up.
    - (BOOL) mode:(CGDisplayModeRef)mode1 isMode:(CGDisplayModeRef)mode2
    {
        return [self mode:mode1 matchesMode:mode2] &&
               fabs(display_mode_refresh_rate(mode1) - display_mode_refresh_rate(mode2)) < 0.01;
    }

    // The matching modes, the ones with the closest rate first, so that the
    // mode itself is set before another one within 0.1 Hz of it.
    - (NSArray*)modesMatchingMode:(CGDisplayModeRef)mode forDisplay:(CGDirectDisplayID)displayID
    {
        NSMutableArray* ret = [NSMutableArray array];
        NSDictionary* options = @{ (NSString*)kCGDisplayShowDuplicateLowResolutionModes: @YES };
        double refresh = display_mode_refresh_rate(mode);

        NSArray *modes = [(NSArray*)CGDisplayCopyAllDisplayModes(displayID, (CFDictionaryRef)options) autorelease];
        for (id candidateModeObject in modes)
        {
            CGDisplayModeRef candidateMode = (CGDisplayModeRef)candidateModeObject;
            if ([self mode:candidateMode matchesMode:mode])
                [ret addObject:candidateModeObject];
        }
        [ret sortWithOptions:NSSortStable usingComparator:^NSComparisonResult(id obj1, id obj2){
            double distance1 = fabs(display_mode_refresh_rate((CGDisplayModeRef)obj1) - refresh);
            double distance2 = fabs(display_mode_refresh_rate((CGDisplayModeRef)obj2) - refresh);
            if (distance1 < distance2) return NSOrderedAscending;
            if (distance1 > distance2) return NSOrderedDescending;
            return NSOrderedSame;
        }];
        return ret;
    }

    /* A mode set while the application is inactive is only applied when it is
       next activated, but ChangeDisplaySettings reports it as set.  Remember
       it, so that the display settings and the monitor rects Windows gets
       report that mode until then.  A NULL mode reports the real mode again.
       Called on the main thread; read from any thread. */
    - (void) reportLatentMode:(CGDisplayModeRef)mode forDisplay:(NSNumber*)displayIDKey
    {
        @synchronized(reportedLatentDisplayModes)
        {
            if (mode)
                [reportedLatentDisplayModes setObject:(id)mode forKey:displayIDKey];
            else
                [reportedLatentDisplayModes removeObjectForKey:displayIDKey];
        }
    }

    - (CGDisplayModeRef) copyReportedLatentModeForDisplay:(CGDirectDisplayID)displayID
    {
        CGDisplayModeRef mode;

        @synchronized(reportedLatentDisplayModes)
        {
            mode = CGDisplayModeRetain((CGDisplayModeRef)reportedLatentDisplayModes[@(displayID)]);
        }
        return mode;
    }

    - (BOOL) setMode:(CGDisplayModeRef)mode forDisplay:(CGDirectDisplayID)displayID
    {
        BOOL ret = FALSE;
        NSNumber* displayIDKey = [NSNumber numberWithUnsignedInt:displayID];
        CGDisplayModeRef originalMode;

        originalMode = (CGDisplayModeRef)originalDisplayModes[displayIDKey];

        if (originalMode && [self mode:mode isMode:originalMode])
        {
            if ([originalDisplayModes count] == 1) // If this is the last changed display, do a blanket reset
            {
                CGRestorePermanentDisplayConfiguration();
                [originalDisplayModes removeAllObjects];
                /* Release a capture that only the changed mode kept. */
                [self updateFullscreenWindows];
                ret = TRUE;
            }
            else // ... otherwise, try to restore just the one display
            {
                for (id modeObject in [self modesMatchingMode:mode forDisplay:displayID])
                {
                    mode = (CGDisplayModeRef)modeObject;
                    if (CGDisplaySetDisplayMode(displayID, mode, NULL) == CGDisplayNoErr)
                    {
                        [originalDisplayModes removeObjectForKey:displayIDKey];
                        ret = TRUE;
                        break;
                    }
                }
            }
        }
        else
        {
            CGDisplayModeRef currentMode, latentMode;
            NSArray* modes;

            latentMode = (CGDisplayModeRef)latentDisplayModes[displayIDKey];
            currentMode = CGDisplayModeRetain(latentMode);
            if (!currentMode)
                currentMode = CGDisplayCopyDisplayMode(displayID);
            if (!currentMode) // Invalid display ID
                return FALSE;

            if ([self mode:mode isMode:currentMode]) // Already there!
            {
                /* The mode is set once the application is active again.  Until
                   then, Windows is told it is the current one. */
                if (latentMode)
                    [self reportLatentMode:latentMode forDisplay:displayIDKey];
                CGDisplayModeRelease(currentMode);
                return TRUE;
            }

            CGDisplayModeRelease(currentMode);
            currentMode = NULL;

            /* While the application is inactive, a request for the mode the
               display really has, such as the reset after a mode set while
               inactive, drops the mode that was waiting for the activation. */
            if (latentMode && ![NSApp isActive])
            {
                CGDisplayModeRef realMode = CGDisplayCopyDisplayMode(displayID);
                BOOL isRealMode = realMode && [self mode:mode isMode:realMode];

                CGDisplayModeRelease(realMode);
                if (isRealMode)
                {
                    [latentDisplayModes removeObjectForKey:displayIDKey];
                    [self reportLatentMode:NULL forDisplay:displayIDKey];
                    [self adjustWindowLevels];
                    return TRUE;
                }
            }

            modes = [self modesMatchingMode:mode forDisplay:displayID];
            if (!modes.count)
                return FALSE;

            [self transformProcessToForeground:YES];

            /* The mode is changed without capturing the displays.  While the
               displays are captured, macOS neither switches applications on
               Command-Tab nor passes the key to the application, so the user
               could not leave.  The modes are given back when the application
               is deactivated (applicationDidResignActive:). */
            if ([NSApp isActive])
            {
                // If we don't know the original mode of the display, the current
                // mode must be the original.  We should re-query the current mode
                // since another process could have changed it since we last
                // checked.
                if (!originalMode)
                    originalMode = currentMode = CGDisplayCopyDisplayMode(displayID);

                if (originalMode)
                {
                    for (id modeObject in modes)
                    {
                        mode = (CGDisplayModeRef)modeObject;
                        if (CGDisplaySetDisplayMode(displayID, mode, NULL) == CGDisplayNoErr)
                        {
                            ret = TRUE;
                            break;
                        }
                    }
                }
                if (ret && !(currentMode && [self mode:mode isMode:currentMode]))
                    [originalDisplayModes setObject:(id)originalMode forKey:displayIDKey];

                if (currentMode)
                    CGDisplayModeRelease(currentMode);
            }
            else
            {
                [latentDisplayModes setObject:(id)mode forKey:displayIDKey];
                [self reportLatentMode:mode forDisplay:displayIDKey];
                ret = TRUE;
            }
        }

        if (ret)
            [self adjustWindowLevels];

        return ret;
    }

    - (BOOL) areDisplaysCaptured
    {
        return displaysCapturedForFullscreen;
    }

    /* A fully transparent cursor, set instead of [NSCursor hide].
       Toggling the cursor plane off and on makes the window server present
       the next frames of a full-screen Metal layer one refresh late, which
       a game hiding the cursor while a mouse button is held turns into a
       sustained frame-rate drop under rapid clicking (measured 120 -> ~107
       fps; with the toggle gone the rate holds).  Swapping the cursor
       image has no such cost, so hidden = blank image, plane always on. */
    static NSCursor* blank_cursor(void)
    {
        static NSCursor* blank;
        if (!blank)
        {
            NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
                initWithBitmapDataPlanes:NULL
                              pixelsWide:1
                              pixelsHigh:1
                           bitsPerSample:8
                         samplesPerPixel:4
                                hasAlpha:YES
                                isPlanar:NO
                          colorSpaceName:NSDeviceRGBColorSpace
                             bytesPerRow:4
                            bitsPerPixel:32];
            NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(1, 1)];
            memset([rep bitmapData], 0, 4);
            [image addRepresentation:rep];
            [rep release];
            blank = [[NSCursor alloc] initWithImage:image hotSpot:NSZeroPoint];
            [image release];
        }
        return blank;
    }

    /* Cursor Location Assistance (shake to locate) can hold back presents the
       way hiding the cursor does, so it is off while the pointer is on a Wine
       window, whatever the cursor.  The options are left alone while inactive
       (see updateFullscreenPresentation:) and in native full screen, where
       window:willUseFullScreenPresentationOptions: sets the bit. */
    - (void) updateCursorLocationAssistance
    {
        NSApplicationPresentationOptions current, options;

        if (![NSApp isActive]) return;

        current = [NSApp presentationOptions];
        if (current & NSApplicationPresentationFullScreen) return;

        if (lastTargetWindow)
            options = current | NSApplicationPresentationDisableCursorLocationAssistance;
        else
            options = current & ~NSApplicationPresentationDisableCursorLocationAssistance;

        if (options != current)
            [NSApp setPresentationOptions:options];
    }

    /* +[NSCursor currentCursor] is AppKit's record of the last cursor this
       application set, not what the window server shows.  The two can
       differ, for example when the cursor was set while the application was
       inactive, or when activation or a full-screen switch put the arrow
       back, so a forced update sets the cursor without consulting it.
       Ordinary updates on every mouse move keep the check, which is cheap. */
    - (void) updateCursor:(BOOL)force
    {
        if (force || lastTargetWindow)
        {
            if (clientWantsCursorHidden)
            {
                if (force || !cursorHidden || [NSCursor currentCursor] != blank_cursor())
                {
                    [blank_cursor() set];
                    cursorIsCurrent = FALSE;
                    cursorHidden = TRUE;
                }
            }
            else if (force || !cursorIsCurrent || cursorHidden || [NSCursor currentCursor] != cursor)
            {
                [cursor set];
                cursorIsCurrent = TRUE;
                cursorHidden = FALSE;
            }
        }
        else
        {
            if (cursorIsCurrent || cursorHidden)
            {
                [[NSCursor arrowCursor] set];
                cursorIsCurrent = FALSE;
                cursorHidden = FALSE;
            }
        }
    }

    /* The window server may still be finishing an activation or a
       full-screen or display change when the first mouse move arrives, and
       a game driven by keyboard or gamepad sends none.  Shortly after a
       window was ordered in or out, minimized or made key, AppKit can set
       the arrow, also over the blank cursor.  So for a short time after
       such a change, moves over a Wine window force the cursor, and one
       deferred update forces it once more after that time.  A burst of
       changes shares the deferred update, which waits for the last one. */
    - (void) reassertCursorSoon
    {
        cursorReassertTime = [[NSProcessInfo processInfo] systemUptime];
        if (!cursorReassertScheduled)
        {
            cursorReassertScheduled = TRUE;
            [self scheduleCursorReassert:WineCursorReassertInterval];
        }
    }

    - (void) scheduleCursorReassert:(NSTimeInterval)delay
    {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
            NSTimeInterval remaining = cursorReassertTime + WineCursorReassertInterval -
                                       [[NSProcessInfo processInfo] systemUptime];

            if (remaining > 0.01)
            {
                [self scheduleCursorReassert:remaining];
                return;
            }

            cursorReassertScheduled = FALSE;
            if ([NSApp isActive] && [self wineWindowUnderPoint:[NSEvent mouseLocation]])
                [self updateCursor:TRUE];
        });
    }

    /* Whether the window server shows blank_cursor().  No system cursor has
       that size.  +[NSCursor currentSystemCursor] is deprecated and documented
       to return nil in a future macOS.  That counts as not blank, so the
       caller then sets the cursor at every check. */
    - (BOOL) screenShowsBlankCursor
    {
        NSImage* shown = [[NSCursor currentSystemCursor] image];
        return shown && NSEqualSizes([shown size], [[blank_cursor() image] size]);
    }

    /* The window server can show the arrow while AppKit still records the
       blank cursor (see updateCursor:), also with the pointer at rest and with
       no event that tells us.  So the cursor on the screen is checked for as
       long as the program hides it and no other application is active.
       hideCursor and applicationDidBecomeActive: start the checks. */
    - (void) checkHiddenCursor
    {
        if (hiddenCursorCheckScheduled || !clientWantsCursorHidden || ![NSApp isActive]) return;

        hiddenCursorCheckScheduled = TRUE;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(WineHiddenCursorCheckInterval * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
            hiddenCursorCheckScheduled = FALSE;
            /* The run loop's own pool can wait for the next event, and there
               may be none for as long as the game is played with a gamepad. */
            @autoreleasepool
            {
                if (clientWantsCursorHidden && [NSApp isActive] && ![self screenShowsBlankCursor] &&
                    [self wineWindowUnderPoint:[NSEvent mouseLocation]])
                {
                    TRACE("setting the blank cursor again\n");
                    [self updateCursor:TRUE];
                }
            }
            [self checkHiddenCursor];
        });
    }

    - (void) hideCursor
    {
        if (!clientWantsCursorHidden)
        {
            clientWantsCursorHidden = TRUE;
            [self updateCursor:TRUE];
            [self checkHiddenCursor];
        }
    }

    - (void) unhideCursor
    {
        if (clientWantsCursorHidden)
        {
            clientWantsCursorHidden = FALSE;
            [self updateCursor:FALSE];
        }
    }

    - (void) setCursor:(NSCursor*)newCursor
    {
        if (newCursor != cursor)
        {
            [builtCursorFrames release];
            builtCursorFrames = nil;
            [cursor release];
            cursor = [newCursor retain];
            cursorIsCurrent = FALSE;
            [self updateCursor:FALSE];
        }
    }

    - (void) setCursor
    {
        NSDictionary* frame = cursorFrames[cursorFrame];
        CGImageRef cgimage = (CGImageRef)frame[@"image"];
        CGSize size = CGSizeMake(CGImageGetWidth(cgimage) * cursorScale,
                                 CGImageGetHeight(cgimage) * cursorScale);
        NSImage* image = [[NSImage alloc] initWithCGImage:cgimage size:NSSizeFromCGSize(cgsize_mac_from_win(size))];
        CFDictionaryRef hotSpotDict = (CFDictionaryRef)frame[@"hotSpot"];
        CGPoint hotSpot;

        if (!CGPointMakeWithDictionaryRepresentation(hotSpotDict, &hotSpot))
            hotSpot = CGPointZero;
        hotSpot.x *= cursorScale;
        hotSpot.y *= cursorScale;
        hotSpot = cgpoint_mac_from_win(hotSpot);
        self.cursor = [[[NSCursor alloc] initWithImage:image hotSpot:NSPointFromCGPoint(hotSpot)] autorelease];
        [image release];
        builtCursorFrames = [cursorFrames retain];
        builtCursorFrame = cursorFrame;
        builtCursorScale = cursorScale;
        [self unhideCursor];
    }

    - (void) nextCursorFrame:(NSTimer*)theTimer
    {
        NSDictionary* frame;
        NSTimeInterval duration;
        NSDate* date;

        cursorFrame++;
        if (cursorFrame >= [cursorFrames count])
            cursorFrame = 0;
        [self setCursor];

        frame = cursorFrames[cursorFrame];
        duration = [frame[@"duration"] doubleValue];
        date = [[theTimer fireDate] dateByAddingTimeInterval:duration];
        [cursorTimer setFireDate:date];
    }

    - (void) setCursorWithFrames:(NSArray*)frames scale:(CGFloat)scale
    {
        if ((self.cursorFrames == frames || [self.cursorFrames isEqualToArray:frames]) &&
            (!frames || cursorScale == scale))
            return;

        self.cursorFrames = frames;
        cursorFrame = 0;
        cursorScale = scale;
        [cursorTimer invalidate];
        self.cursorTimer = nil;

        if ([frames count])
        {
            if ([frames count] > 1)
            {
                NSDictionary* frame = frames[0];
                NSTimeInterval duration = [frame[@"duration"] doubleValue];
                NSDate* date = [NSDate dateWithTimeIntervalSinceNow:duration];
                self.cursorTimer = [[[NSTimer alloc] initWithFireDate:date
                                                             interval:1000000
                                                               target:self
                                                             selector:@selector(nextCursorFrame:)
                                                             userInfo:nil
                                                              repeats:YES] autorelease];
                [[NSRunLoop currentRunLoop] addTimer:cursorTimer forMode:NSRunLoopCommonModes];
            }

            /* A hidden -> shown round trip arrives as frames -> nil -> the
               same frames (the per-HCURSOR frame arrays are cached).  The
               cursor built from those frames is still set: rebuilding it and
               [cursor set]ing pushes a fresh cursor image to the window
               server on every show, which can slip the next presents by a
               whole refresh (measured as a 120 Hz game dropping to ~107 fps
               under rapid clicking, one to two late presents per show).
               Reuse it and just unhide. */
            if (builtCursorFrame == 0 && builtCursorScale == scale &&
                [builtCursorFrames isEqualToArray:frames])
                [self unhideCursor];
            else
                [self setCursor];
        }
    }

    - (void) setApplicationIconFromCGImageArray:(NSArray*)images
    {
        NSImage* nsimage = nil;

        if ([images count])
        {
            NSSize bestSize = NSZeroSize;
            id image;

            nsimage = [[[NSImage alloc] initWithSize:NSZeroSize] autorelease];

            for (image in images)
            {
                CGImageRef cgimage = (CGImageRef)image;
                NSBitmapImageRep* imageRep = [[NSBitmapImageRep alloc] initWithCGImage:cgimage];
                if (imageRep)
                {
                    NSSize size = [imageRep size];

                    [nsimage addRepresentation:imageRep];
                    [imageRep release];

                    if (MIN(size.width, size.height) > MIN(bestSize.width, bestSize.height))
                        bestSize = size;
                }
            }

            if ([[nsimage representations] count] && bestSize.width && bestSize.height)
                [nsimage setSize:bestSize];
            else
                nsimage = nil;
        }

        self.applicationIcon = nsimage;
    }

    /* Release captured displays and restore the system's display modes,
       remembering ours to set again when the application is next activated.
       Return whether any display was captured or had its mode changed. */
    - (BOOL) releaseCapturedDisplays
    {
        NSNumber* displayID;

        if (![originalDisplayModes count] && !displaysCapturedForFullscreen)
            return FALSE;

        for (displayID in originalDisplayModes)
        {
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode([displayID unsignedIntValue]);
            if (!mode) // The display is gone
                continue;
            [latentDisplayModes setObject:(id)mode forKey:displayID];
            CGDisplayModeRelease(mode);
        }

        CGRestorePermanentDisplayConfiguration();
        if (displaysCapturedForFullscreen)
            CGReleaseAllDisplays();
        [originalDisplayModes removeAllObjects];
        displaysCapturedForFullscreen = FALSE;
        return TRUE;
    }

    - (void) handleCommandTab
    {
        TRACE("\n");

        if ([NSApp isActive])
        {
            NSRunningApplication* thisApp = [NSRunningApplication currentApplication];
            NSRunningApplication* app;
            NSRunningApplication* otherValidApp = nil;

            [self releaseCapturedDisplays];

            for (app in [[NSWorkspace sharedWorkspace] runningApplications])
            {
                if (![app isEqual:thisApp] && !app.terminated &&
                    app.activationPolicy == NSApplicationActivationPolicyRegular)
                {
                    if (!app.hidden)
                    {
                        // There's another visible app.  Just hide ourselves and let
                        // the system activate the other app.
                        [NSApp hide:self];
                        return;
                    }

                    if (!otherValidApp)
                        otherValidApp = app;
                }
            }

            // Didn't find a visible GUI app.  Try the Finder or, if that's not
            // running, the first hidden GUI app.  If even that doesn't work, we
            // just fail to switch and remain the active app.
            app = [[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"] lastObject];
            if (!app) app = otherValidApp;
            [app unhide];
            [app activateWithOptions:0];
        }
    }

    - (BOOL) setCursorPosition:(CGPoint)pos
    {
        BOOL ret;

        if ([windowsBeingDragged count])
            ret = FALSE;
        else if (self.clippingCursor && [clipCursorHandler respondsToSelector:@selector(setCursorPosition:)])
            ret = [clipCursorHandler setCursorPosition:pos];
        else
        {
            if (self.clippingCursor)
                [clipCursorHandler clipCursorLocation:&pos];

            // Annoyingly, CGWarpMouseCursorPosition() effectively disassociates
            // the mouse from the cursor position for 0.25 seconds.  This means
            // that mouse movement during that interval doesn't move the cursor
            // and events carry a constant location (the warped-to position)
            // even though they have delta values.  For apps which warp the
            // cursor frequently (like after every mouse move), this makes
            // cursor movement horribly laggy and jerky, as only a fraction of
            // mouse move events have any effect.
            //
            // On some versions of OS X, it's sufficient to forcibly reassociate
            // the mouse and cursor position.  On others, it's necessary to set
            // the local events suppression interval to 0 for the warp.  That's
            // deprecated, but I'm not aware of any other way.  For good
            // measure, we do both.
            CGSetLocalEventsSuppressionInterval(0);
            ret = (CGWarpMouseCursorPosition(pos) == kCGErrorSuccess);
            CGSetLocalEventsSuppressionInterval(0.25);
            if (ret)
            {
                lastSetCursorPositionTime = [[NSProcessInfo processInfo] systemUptime];

                CGAssociateMouseAndMouseCursorPosition(true);
            }
        }

        return ret;
    }

    - (void) updateWindowsForCursorClipping
    {
        WineWindow* window;
        for (window in [NSApp windows])
        {
            if ([window isKindOfClass:[WineWindow class]])
                [window updateForCursorClipping];
        }
    }

    - (BOOL) startClippingCursor:(CGRect)rect
    {
        if (!clipCursorHandler) {
            if (use_confinement_cursor_clipping && [WineConfinementClipCursorHandler isAvailable])
                clipCursorHandler = [[WineConfinementClipCursorHandler alloc] init];
            else
                clipCursorHandler = [[WineEventTapClipCursorHandler alloc] init];
        }

        if (self.clippingCursor && CGRectEqualToRect(rect, clipCursorHandler.cursorClipRect))
            return TRUE;

        if (![clipCursorHandler startClippingCursor:rect])
            return FALSE;

        [self setCursorPosition:NSPointToCGPoint([self flippedMouseLocation:[NSEvent mouseLocation]])];

        [self updateWindowsForCursorClipping];

        return TRUE;
    }

    - (BOOL) stopClippingCursor
    {
        if (!self.clippingCursor)
            return TRUE;

        if (![clipCursorHandler stopClippingCursor])
            return FALSE;

        lastSetCursorPositionTime = [[NSProcessInfo processInfo] systemUptime];

        [self updateWindowsForCursorClipping];

        return TRUE;
    }

    - (BOOL) clippingCursor
    {
        return clipCursorHandler.clippingCursor;
    }

    - (BOOL) isKeyPressed:(uint16_t)keyCode
    {
        int bits = sizeof(pressedKeyCodes[0]) * 8;
        int index = keyCode / bits;
        uint32_t mask = 1 << (keyCode % bits);
        return (pressedKeyCodes[index] & mask) != 0;
    }

    - (void) noteKey:(uint16_t)keyCode pressed:(BOOL)pressed
    {
        int bits = sizeof(pressedKeyCodes[0]) * 8;
        int index = keyCode / bits;
        uint32_t mask = 1 << (keyCode % bits);
        if (pressed)
            pressedKeyCodes[index] |= mask;
        else
            pressedKeyCodes[index] &= ~mask;
    }

    - (void) window:(WineWindow*)window isBeingDragged:(BOOL)dragged
    {
        if (dragged)
            [windowsBeingDragged addObject:window];
        else
            [windowsBeingDragged removeObject:window];
    }

    - (void) windowWillOrderOut:(WineWindow*)window
    {
        if ([windowsBeingDragged containsObject:window])
        {
            [self window:window isBeingDragged:NO];

            macdrv_event* event = macdrv_create_event(WINDOW_DRAG_END, window);
            [window.queue postEvent:event];
            macdrv_release_event(event);
        }
    }

    - (BOOL) isAnyWineWindowVisible
    {
        for (WineWindow* w in [NSApp windows])
        {
            if ([w isKindOfClass:[WineWindow class]] && ![w isMiniaturized] && [w isVisible] && [w presentsVisibleContent])
                return YES;
        }

        return NO;
    }

    - (void) handleWindowDrag:(WineWindow*)window begin:(BOOL)begin
    {
        macdrv_event* event;
        int eventType;

        TRACE("win %p/%p %s\n", macdrv_get_window_hwnd(window), window, begin ? "begin" : "end");

        if (begin)
        {
            [windowsBeingDragged addObject:window];
            eventType = WINDOW_DRAG_BEGIN;
        }
        else
        {
            [windowsBeingDragged removeObject:window];
            eventType = WINDOW_DRAG_END;
        }

        event = macdrv_create_event(eventType, window);
        if (eventType == WINDOW_DRAG_BEGIN)
            event->window_drag_begin.no_activate = [NSEvent wine_commandKeyDown];
        [window.queue postEvent:event];
        macdrv_release_event(event);
    }

    /* The WineWindow whose content area is under a point in Cocoa screen
       coordinates, or nil. */
    - (WineWindow*) wineWindowUnderPoint:(NSPoint)point
    {
        NSInteger windowUnderNumber;
        WineWindow* window;

        windowUnderNumber = [NSWindow windowNumberAtPoint:point
                              belowWindowWithWindowNumber:0];
        window = (WineWindow*)[NSApp windowWithWindowNumber:windowUnderNumber];
        if (![window isKindOfClass:[WineWindow class]] ||
            !NSMouseInRect(point, [window contentRectForFrameRect:[window frame]], NO))
            window = nil;
        return window;
    }

    - (void) handleMouseMove:(NSEvent*)anEvent
    {
        WineWindow* targetWindow;
        BOOL drag = [anEvent type] != NSEventTypeMouseMoved;
        BOOL wasOnWineWindow = lastTargetWindow != nil;

        if ([windowsBeingDragged count])
            targetWindow = nil;
        else if (mouseCaptureWindow)
            targetWindow = mouseCaptureWindow;
        else if (drag)
            targetWindow = (WineWindow*)[anEvent window];
        else
        {
            /* Because of the way -[NSWindow setAcceptsMouseMovedEvents:] works, the
               event indicates its window is the main window, even if the cursor is
               over a different window.  Find the actual WineWindow that is under the
               cursor and post the event as being for that window. */
            CGPoint cgpoint = CGEventGetLocation([anEvent CGEvent]);
            NSPoint point = [self flippedMouseLocation:NSPointFromCGPoint(cgpoint)];

            targetWindow = [self wineWindowUnderPoint:point];
        }

        if ([targetWindow isKindOfClass:[WineWindow class]])
        {
            unsigned long time_ms = [self ticksForEventTime:[anEvent timestamp]];
            CGPoint point = CGEventGetLocation([anEvent CGEvent]);
            unsigned int flags = MOUSEEVENTF_MOVE_NOCOALESCE;
            BOOL absolute;
            int x, y;

            // If we recently warped the cursor (other than in our cursor-clipping
            // event tap), discard mouse move events until we see an event which is
            // later than that time.
            if (lastSetCursorPositionTime)
            {
                if ([anEvent timestamp] <= lastSetCursorPositionTime)
                    return;

                lastSetCursorPositionTime = 0;
                forceNextMouseMoveAbsolute = TRUE;
            }

            if (forceNextMouseMoveAbsolute || targetWindow != lastTargetWindow)
            {
                absolute = TRUE;
                forceNextMouseMoveAbsolute = FALSE;
            }
            else
            {
                // Send absolute move events if the cursor is in the interior of
                // its range.  Only send relative moves if the cursor is pinned to
                // the boundaries of where it can go.  We compute the position
                // that's one additional point in the direction of movement.  If
                // that is outside of the clipping rect or desktop region (the
                // union of the screen frames), then we figure the cursor would
                // have moved outside if it could but it was pinned.
                CGPoint computedPoint = point;
                CGFloat deltaX = [anEvent deltaX];
                CGFloat deltaY = [anEvent deltaY];

                if (deltaX > 0.001)
                    computedPoint.x++;
                else if (deltaX < -0.001)
                    computedPoint.x--;

                if (deltaY > 0.001)
                    computedPoint.y++;
                else if (deltaY < -0.001)
                    computedPoint.y--;

                // Assume cursor is pinned for now
                absolute = FALSE;
                if (!self.clippingCursor || CGRectContainsPoint(clipCursorHandler.cursorClipRect, computedPoint))
                {
                    const CGRect* rects;
                    NSUInteger count, i;

                    // Caches screenFrameCGRects if necessary
                    [self primaryScreenHeight];

                    rects = [screenFrameCGRects bytes];
                    count = [screenFrameCGRects length] / sizeof(rects[0]);

                    for (i = 0; i < count; i++)
                    {
                        if (CGRectContainsPoint(rects[i], computedPoint))
                        {
                            absolute = TRUE;
                            break;
                        }
                    }
                }
            }

            if (absolute)
            {
                if (self.clippingCursor)
                    [clipCursorHandler clipCursorLocation:&point];
                point = cgpoint_win_from_mac(point);
                x = floor(point.x);
                y = floor(point.y);
                flags |= MOUSEEVENTF_ABSOLUTE;

                mouseMoveDeltaX = 0;
                mouseMoveDeltaY = 0;
            }
            else
            {
                double scale = retina_on ? 2 : 1;

                /* Add event delta to accumulated delta error */
                /* deltaY is already flipped */
                mouseMoveDeltaX += [anEvent deltaX];
                mouseMoveDeltaY += [anEvent deltaY];

                x = mouseMoveDeltaX * scale;
                y = mouseMoveDeltaY * scale;

                /* Keep the remainder after integer truncation. */
                mouseMoveDeltaX -= x / scale;
                mouseMoveDeltaY -= y / scale;
            }

            macdrv_send_mouse_input(macdrv_get_window_hwnd(targetWindow), flags, x, y, 0, time_ms,
                                    [anEvent wine_isPosted], NULL);

            lastTargetWindow = targetWindow;
        }
        else
            lastTargetWindow = nil;

        if (wasOnWineWindow != (lastTargetWindow != nil))
            [self updateCursorLocationAssistance];

        /* Shortly after activation or a window, full-screen or display
           change the window server can show a cursor other than the one we
           set or AppKit last recorded (see reassertCursorSoon). */
        if (lastTargetWindow &&
            [anEvent timestamp] - cursorReassertTime < WineCursorReassertInterval &&
            [anEvent timestamp] - lastCursorReassertMoveTime >= WineCursorReassertMoveSpacing)
        {
            lastCursorReassertMoveTime = [anEvent timestamp];
            [self updateCursor:TRUE];
        }
        else
            [self updateCursor:FALSE];
    }

    - (void) handleMouseButton:(NSEvent*)theEvent
    {
        WineWindow* window = (WineWindow*)[theEvent window];
        NSEventType type = [theEvent type];
        WineWindow* windowBroughtForward = nil;
        BOOL process = FALSE;

        if ([window isKindOfClass:[WineWindow class]] &&
            type == NSEventTypeLeftMouseDown &&
            ![theEvent wine_commandKeyDown])
        {
            NSWindowButton windowButton;

            windowBroughtForward = window;

            /* Any left-click on our window anyplace other than the close or
               minimize buttons will bring it forward. */
            for (windowButton = NSWindowCloseButton;
                 windowButton <= NSWindowMiniaturizeButton;
                 windowButton++)
            {
                NSButton* button = [window standardWindowButton:windowButton];
                if (button)
                {
                    NSPoint point = [button convertPoint:[theEvent locationInWindow] fromView:nil];
                    if ([button mouse:point inRect:[button bounds]])
                    {
                        windowBroughtForward = nil;
                        break;
                    }
                }
            }
        }

        if ([windowsBeingDragged count])
            window = nil;
        else if (mouseCaptureWindow)
            window = mouseCaptureWindow;

        if ([window isKindOfClass:[WineWindow class]])
        {
            BOOL pressed = (type == NSEventTypeLeftMouseDown ||
                            type == NSEventTypeRightMouseDown ||
                            type == NSEventTypeOtherMouseDown);
            CGPoint pt = CGEventGetLocation([theEvent CGEvent]);

            if (self.clippingCursor)
                [clipCursorHandler clipCursorLocation:&pt];

            if (pressed)
            {
                if (mouseCaptureWindow)
                    process = TRUE;
                else
                {
                    // Test if the click was in the window's content area.
                    NSPoint nspoint = [self flippedMouseLocation:NSPointFromCGPoint(pt)];
                    NSRect contentRect = [window contentRectForFrameRect:[window frame]];
                    process = NSMouseInRect(nspoint, contentRect, NO);
                    if (process && [window styleMask] & NSWindowStyleMaskResizable)
                    {
                        // Ignore clicks in the grow box (resize widget).
                        HIPoint origin = { 0, 0 };
                        HIThemeGrowBoxDrawInfo info = { 0 };
                        HIRect bounds;
                        OSStatus status;

                        info.kind = kHIThemeGrowBoxKindNormal;
                        info.direction = kThemeGrowRight | kThemeGrowDown;
                        if ([window styleMask] & NSWindowStyleMaskUtilityWindow)
                            info.size = kHIThemeGrowBoxSizeSmall;
                        else
                            info.size = kHIThemeGrowBoxSizeNormal;

                        status = HIThemeGetGrowBoxBounds(&origin, &info, &bounds);
                        if (status == noErr)
                        {
                            NSRect growBox = NSMakeRect(NSMaxX(contentRect) - bounds.size.width,
                                                        NSMinY(contentRect),
                                                        bounds.size.width,
                                                        bounds.size.height);
                            process = !NSMouseInRect(nspoint, growBox, NO);
                        }
                    }
                }
                if (process)
                    unmatchedMouseDowns |= NSEventMaskFromType(type);
            }
            else
            {
                NSEventType downType = type - 1;
                NSUInteger downMask = NSEventMaskFromType(downType);
                process = (unmatchedMouseDowns & downMask) != 0;
                unmatchedMouseDowns &= ~downMask;
            }

            if (process)
            {
                unsigned int button = [theEvent buttonNumber], flags = MOUSEEVENTF_ABSOLUTE, data = 0;
                unsigned long time_ms = [self ticksForEventTime:[theEvent timestamp]];
                pt = cgpoint_win_from_mac(pt);

                if (pressed)
                {
                    switch (button)
                    {
                    case 0: flags |= MOUSEEVENTF_LEFTDOWN; break;
                    case 1: flags |= MOUSEEVENTF_RIGHTDOWN; break;
                    case 2: flags |= MOUSEEVENTF_MIDDLEDOWN; break;
                    default:
                        flags |= MOUSEEVENTF_XDOWN;
                        data = 1 << (button - 3);
                        break;
                    }
                }
                else
                {
                    switch (button)
                    {
                    case 0: flags |= MOUSEEVENTF_LEFTUP; break;
                    case 1: flags |= MOUSEEVENTF_RIGHTUP; break;
                    case 2: flags |= MOUSEEVENTF_MIDDLEUP; break;
                    default:
                        flags |= MOUSEEVENTF_XUP;
                        data = 1 << (button - 3);
                        break;
                    }
                }

                macdrv_send_mouse_input(macdrv_get_window_hwnd(window), flags, floor(pt.x), floor(pt.y),
                                        data, time_ms, false, NULL);
            }
        }

        if (windowBroughtForward)
        {
            WineWindow* ancestor = [windowBroughtForward ancestorWineWindow];
            NSInteger ancestorNumber = [ancestor windowNumber];
            NSInteger ancestorLevel = [ancestor level];

            for (NSNumber* windowNumberObject in [NSWindow windowNumbersWithOptions:0])
            {
                NSInteger windowNumber = [windowNumberObject integerValue];
                if (windowNumber == ancestorNumber)
                    break;
                WineWindow* otherWindow = (WineWindow*)[NSApp windowWithWindowNumber:windowNumber];
                if ([otherWindow isKindOfClass:[WineWindow class]] && [otherWindow screen] &&
                    [otherWindow level] <= ancestorLevel && otherWindow == [otherWindow ancestorWineWindow])
                {
                    [ancestor postBroughtForwardEvent];
                    break;
                }
            }
            if (!process && ![windowBroughtForward isKeyWindow] && !windowBroughtForward.disabled && !windowBroughtForward.noForeground)
                [self windowGotFocus:windowBroughtForward];
        }

        // Since mouse button events deliver absolute cursor position, the
        // accumulating delta from move events is invalidated.  Make sure
        // next mouse move event starts over from an absolute baseline.
        // Also, it's at least possible that the title bar widgets (e.g. close
        // button, etc.) could enter an internal event loop on a mouse down that
        // wouldn't exit until a mouse up.  In that case, we'd miss any mouse
        // dragged events and, after that, any notion of the cursor position
        // computed from accumulating deltas would be wrong.
        forceNextMouseMoveAbsolute = TRUE;
    }

    - (void) handleScrollWheel:(NSEvent*)theEvent
    {
        int x_scroll = 0, y_scroll = 0;
        WineWindow* window;

        if (mouseCaptureWindow)
            window = mouseCaptureWindow;
        else
            window = (WineWindow*)[theEvent window];

        if ([window isKindOfClass:[WineWindow class]])
        {
            unsigned long time_ms = [self ticksForEventTime:[theEvent timestamp]];
            CGEventRef cgevent = [theEvent CGEvent];
            CGPoint pt = CGEventGetLocation(cgevent);
            BOOL process;

            if (self.clippingCursor)
                [clipCursorHandler clipCursorLocation:&pt];

            if (mouseCaptureWindow)
                process = TRUE;
            else
            {
                // Only process the event if it was in the window's content area.
                NSPoint nspoint = [self flippedMouseLocation:NSPointFromCGPoint(pt)];
                NSRect contentRect = [window contentRectForFrameRect:[window frame]];
                process = NSMouseInRect(nspoint, contentRect, NO);
            }

            if (process)
            {
                double x, y;
                BOOL continuous = FALSE;

                pt = cgpoint_win_from_mac(pt);

                if (CGEventGetIntegerValueField(cgevent, kCGScrollWheelEventIsContinuous))
                {
                    continuous = TRUE;

                    /* Continuous scroll wheel events come from high-precision scrolling
                       hardware like Apple's Magic Mouse, Mighty Mouse, and trackpads.
                       For these, we can get more precise data from the CGEvent API. */
                    /* Axis 1 is vertical, axis 2 is horizontal. */
                    x = CGEventGetDoubleValueField(cgevent, kCGScrollWheelEventPointDeltaAxis2);
                    y = CGEventGetDoubleValueField(cgevent, kCGScrollWheelEventPointDeltaAxis1);
                }
                else
                {
                    double pixelsPerLine = 10;
                    CGEventSourceRef source;

                    /* The non-continuous values are in units of "lines", not pixels. */
                    if ((source = CGEventCreateSourceFromEvent(cgevent)))
                    {
                        pixelsPerLine = CGEventSourceGetPixelsPerLine(source);
                        CFRelease(source);
                    }

                    x = pixelsPerLine * [theEvent deltaX];
                    y = pixelsPerLine * [theEvent deltaY];
                }

                /* Mac: negative is right or down, positive is left or up.
                   Win32: negative is left or down, positive is right or up.
                   So, negate the X scroll value to translate. */
                x = -x;

                /* The x,y values so far are in pixels.  Win32 expects to receive some
                   fraction of WHEEL_DELTA == 120.  By my estimation, that's roughly
                   6 times the pixel value. */
                x *= 6;
                y *= 6;

                if (use_precise_scrolling)
                {
                    x_scroll = x;
                    y_scroll = y;

                    if (!continuous)
                    {
                        /* For non-continuous "clicky" wheels, if there was any motion, make
                           sure there was at least WHEEL_DELTA motion.  This is so, at slow
                           speeds where the system's acceleration curve is actually reducing the
                           scroll distance, the user is sure to get some action out of each click.
                           For example, this is important for rotating though weapons in a
                           first-person shooter. */
                        if (0 < x_scroll && x_scroll < 120)
                            x_scroll = 120;
                        else if (-120 < x_scroll && x_scroll < 0)
                            x_scroll = -120;

                        if (0 < y_scroll && y_scroll < 120)
                            y_scroll = 120;
                        else if (-120 < y_scroll && y_scroll < 0)
                            y_scroll = -120;
                    }
                }
                else
                {
                    /* If it's been a while since the last scroll event or if the scrolling has
                       reversed direction, reset the accumulated scroll value. */
                    if ([theEvent timestamp] - lastScrollTime > 1)
                        accumScrollX = accumScrollY = 0;
                    else
                    {
                        /* The accumulated scroll value is in the opposite direction/sign of the last
                           scroll.  That's because it's the "debt" resulting from over-scrolling in
                           that direction.  We accumulate by adding in the scroll amount and then, if
                           it has the same sign as the scroll value, we subtract any whole or partial
                           WHEEL_DELTAs, leaving it 0 or the opposite sign.  So, the user switched
                           scroll direction if the accumulated debt and the new scroll value have the
                           same sign. */
                        if ((accumScrollX < 0 && x < 0) || (accumScrollX > 0 && x > 0))
                            accumScrollX = 0;
                        if ((accumScrollY < 0 && y < 0) || (accumScrollY > 0 && y > 0))
                            accumScrollY = 0;
                    }
                    lastScrollTime = [theEvent timestamp];

                    accumScrollX += x;
                    accumScrollY += y;

                    if (accumScrollX > 0 && x > 0)
                        x_scroll = 120 * ceil(accumScrollX / 120);
                    if (accumScrollX < 0 && x < 0)
                        x_scroll = 120 * -ceil(-accumScrollX / 120);
                    if (accumScrollY > 0 && y > 0)
                        y_scroll = 120 * ceil(accumScrollY / 120);
                    if (accumScrollY < 0 && y < 0)
                        y_scroll = 120 * -ceil(-accumScrollY / 120);

                    accumScrollX -= x_scroll;
                    accumScrollY -= y_scroll;
                }

                if (y_scroll)
                    macdrv_send_mouse_input(macdrv_get_window_hwnd(window),
                                            MOUSEEVENTF_WHEEL | MOUSEEVENTF_ABSOLUTE,
                                            floor(pt.x), floor(pt.y), y_scroll, time_ms,
                                            false, NULL);
                if (x_scroll)
                    macdrv_send_mouse_input(macdrv_get_window_hwnd(window),
                                            MOUSEEVENTF_HWHEEL | MOUSEEVENTF_ABSOLUTE,
                                            floor(pt.x), floor(pt.y), x_scroll, time_ms,
                                            false, NULL);

                // Since scroll wheel events deliver absolute cursor position, the
                // accumulating delta from move events is invalidated.  Make sure next
                // mouse move event starts over from an absolute baseline.
                forceNextMouseMoveAbsolute = TRUE;
            }
        }
    }

    // Returns TRUE if the event was handled and caller should do nothing more
    // with it.  Returns FALSE if the caller should process it as normal and
    // then call -didSendEvent:.
    - (BOOL) handleEvent:(NSEvent*)anEvent
    {
        BOOL ret = FALSE;
        NSEventType type = [anEvent type];

        if (type == NSEventTypeFlagsChanged)
            self.lastFlagsChanged = anEvent;
        else if (type == NSEventTypeMouseMoved || type == NSEventTypeLeftMouseDragged ||
                 type == NSEventTypeRightMouseDragged || type == NSEventTypeOtherMouseDragged)
        {
            [self handleMouseMove:anEvent];
            ret = mouseCaptureWindow && ![windowsBeingDragged count];
        }
        else if (type == NSEventTypeLeftMouseDown || type == NSEventTypeLeftMouseUp ||
                 type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp ||
                 type == NSEventTypeOtherMouseDown || type == NSEventTypeOtherMouseUp)
        {
            [self handleMouseButton:anEvent];
            ret = mouseCaptureWindow && ![windowsBeingDragged count];
        }
        else if (type == NSEventTypeScrollWheel)
        {
            [self handleScrollWheel:anEvent];
            ret = mouseCaptureWindow != nil;
        }
        else if (type == NSEventTypeKeyDown)
        {
            // -[NSApplication sendEvent:] seems to consume presses of the Help
            // key (Insert key on PC keyboards), so we have to bypass it and
            // send the event directly to the window.
            if (anEvent.keyCode == kVK_Help)
            {
                [anEvent.window sendEvent:anEvent];
                ret = TRUE;
            }
        }
        else if (type == NSEventTypeKeyUp)
        {
            uint16_t keyCode = [anEvent keyCode];
            if ([self isKeyPressed:keyCode])
            {
                WineWindow* window = (WineWindow*)[anEvent window];
                [self noteKey:keyCode pressed:FALSE];
                if ([window isKindOfClass:[WineWindow class]])
                    [window postKeyEvent:anEvent];
            }
        }

        return ret;
    }

    - (void) didSendEvent:(NSEvent*)anEvent
    {
        NSEventType type = [anEvent type];

        if (type == NSEventTypeKeyDown && ![anEvent isARepeat] && [anEvent keyCode] == kVK_Tab)
        {
            NSUInteger modifiers = [anEvent modifierFlags];
            if ((modifiers & NSEventModifierFlagCommand) &&
                !(modifiers & (NSEventModifierFlagControl | NSEventModifierFlagOption)))
            {
                // Command-Tab and Command-Shift-Tab would normally be intercepted
                // by the system to switch applications.  If we're seeing it, it's
                // presumably because we've captured the displays, preventing
                // normal application switching.  Do it manually.
                [self handleCommandTab];
            }
        }
    }

    - (void) setupObservations
    {
        NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
        NSNotificationCenter* wsnc = [[NSWorkspace sharedWorkspace] notificationCenter];
        NSDistributedNotificationCenter* dnc = [NSDistributedNotificationCenter defaultCenter];

        [nc addObserverForName:NSWindowDidBecomeKeyNotification
                        object:nil
                         queue:nil
                    usingBlock:^(NSNotification *note){
            NSWindow* window = [note object];
            TRACE("NSWindowDidBecomeKeyNotification win %p\n", window);
            [keyWindows removeObjectIdenticalTo:window];
            [keyWindows insertObject:window atIndex:0];
        }];

        [nc addObserverForName:NSWindowWillCloseNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note){
            NSWindow* window = [note object];
            TRACE("NSWindowWillCloseNotification win %p\n", window);
            if ([window isKindOfClass:[WineWindow class]] && [(WineWindow*)window isFakingClose])
                return;
            [keyWindows removeObjectIdenticalTo:window];
            if (window == lastTargetWindow)
            {
                lastTargetWindow = nil;
                [self updateCursorLocationAssistance];
            }
            if (window == self.mouseCaptureWindow)
                self.mouseCaptureWindow = nil;
            if ([window isKindOfClass:[WineWindow class]] && [(WineWindow*)window isFullscreen])
            {
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 0), dispatch_get_main_queue(), ^{
                    [self updateFullscreenWindows];
                });
            }
            [windowsBeingDragged removeObject:window];
        }];

        [nc addObserverForName:NSWindowWillStartDraggingNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note){
            NSWindow* window = [note object];
            if ([window isKindOfClass:[WineWindow class]])
                [self handleWindowDrag:(WineWindow *)window begin:YES];
        }];

        [nc addObserverForName:NSWindowDidEndDraggingNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note){
            NSWindow* window = [note object];
            if ([window isKindOfClass:[WineWindow class]])
                [self handleWindowDrag:(WineWindow *)window begin:NO];
        }];

        [nc addObserver:self
               selector:@selector(keyboardSelectionDidChange)
                   name:NSTextInputContextKeyboardSelectionDidChangeNotification
                 object:nil];

        /* The above notification isn't sent unless the NSTextInputContext
           class has initialized itself.  Poke it. */
        [NSTextInputContext self];

        [wsnc addObserver:self
                 selector:@selector(activeSpaceDidChange)
                     name:NSWorkspaceActiveSpaceDidChangeNotification
                   object:nil];

        [nc addObserver:self
               selector:@selector(releaseMouseCapture)
                   name:NSMenuDidBeginTrackingNotification
                 object:nil];

        [dnc        addObserver:self
                       selector:@selector(releaseMouseCapture)
                           name:@"com.apple.HIToolbox.beginMenuTrackingNotification"
                         object:nil
             suspensionBehavior:NSNotificationSuspensionBehaviorDrop];

        [dnc addObserver:self
                selector:@selector(enabledKeyboardInputSourcesChanged)
                    name:(NSString*)kTISNotifyEnabledKeyboardInputSourcesChanged
                  object:nil];

        [nc addObserverForName:WineWillShowPermissionDialogNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note){
            /* The system prompt is about to take the focus. Let it show over
               captured displays, and don't tell Windows that the application
               lost the focus to it, or a fullscreen game may minimize. */
            if ([NSApp isActive])
            {
                if ([self releaseCapturedDisplays])
                    displaysTemporarilyUncapturedForDialog = TRUE;
                temporarilyIgnoreResignEventsForDialog = TRUE;
            }
        }];

        [nc addObserverForName:WineDidShowPermissionDialogNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                    usingBlock:^(NSNotification *note){
            BOOL active = [NSApp isActive];

            /* If the application is not active, leave the remembered display
               modes for its next activation. */
            if (displaysTemporarilyUncapturedForDialog)
            {
                if (active)
                    [self applicationDidBecomeActive:nil];
                displaysTemporarilyUncapturedForDialog = FALSE;
            }
            if (temporarilyIgnoreResignEventsForDialog)
            {
                temporarilyIgnoreResignEventsForDialog = FALSE;

                /* The application may only be inactive because AppKit has
                   not yet processed its reactivation after the prompt closed,
                   which nothing orders against this notification. Report the
                   deactivation that was held back only if the application is
                   still inactive a moment later and was not activated in
                   between; an activation bumps the serial. */
                if (!active)
                {
                    unsigned long serial = ++dialogDeactivationSerial;

                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC),
                                   dispatch_get_main_queue(), ^{
                        if (serial == dialogDeactivationSerial && ![NSApp isActive])
                            [self reportAppDeactivated];
                    });
                }
            }
        }];

        if ([NSApplication instancesRespondToSelector:@selector(yieldActivationToApplication:)])
        {
            /* App activation cooperation, starting in macOS 14 Sonoma. */
            [dnc addObserver:self
                    selector:@selector(otherWineAppWillActivate:)
                        name:WineAppWillActivateNotification
                      object:nil
          suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        }
    }

    - (void) otherWineAppWillActivate:(NSNotification *)note
    {
        NSProcessInfo *ourProcess;
        pid_t otherPID;
        NSString *ourConfigDir, *otherConfigDir, *ourPrefix, *otherPrefix;
        NSRunningApplication *otherApp;

        TRACE("\n");

        /* No point in yielding if we're not the foreground app. */
        if (![NSApp isActive]) return;

        /* Ignore requests from ourself, dead processes, and other prefixes. */
        ourProcess = [NSProcessInfo processInfo];
        otherPID = [note.userInfo[WineActivatingAppPIDKey] integerValue];
        if (otherPID == ourProcess.processIdentifier) return;

        otherApp = [NSRunningApplication runningApplicationWithProcessIdentifier:otherPID];
        if (!otherApp) return;

        ourConfigDir = ourProcess.environment[@"WINECONFIGDIR"];
        otherConfigDir = note.userInfo[WineActivatingAppConfigDirKey];
        if (ourConfigDir.length && otherConfigDir.length &&
            ![ourConfigDir isEqualToString:otherConfigDir])
        {
            return;
        }

        ourPrefix = ourProcess.environment[@"WINEPREFIX"];
        otherPrefix = note.userInfo[WineActivatingAppPrefixKey];
        if (ourPrefix.length && otherPrefix.length &&
            ![ourPrefix isEqualToString:otherPrefix])
        {
            return;
        }

        /* There's a race condition here. The requesting app sends out
           WineAppWillActivateNotification and then activates itself, but since
           distributed notifications are asynchronous, we may not have yielded
           in time. So we call activateFromApplication: on the other app here,
           which will work around that race if it happened. If we didn't hit the
           race, the activateFromApplication: call will be a no-op. */

        /* We only add this observer if NSApplication responds to the yield
           methods, so they're safe to call without checking here. */
        [NSApp yieldActivationToApplication:otherApp];
        [otherApp activateFromApplication:[NSRunningApplication currentApplication]
                                  options:0];
    }

    - (void) tryToActivateIgnoringOtherApps:(BOOL)ignore
    {
        NSProcessInfo *processInfo;
        NSString *configDir, *prefix;
        NSDictionary *userInfo;

        if ([NSApp isActive]) return;  /* Nothing to do. */

        if (!ignore ||
            ![NSApplication instancesRespondToSelector:@selector(yieldActivationToApplication:)])
        {
            /* Either we don't need to force activation, or the OS is old enough
               that this is our only option. */
            [NSApp activateIgnoringOtherApps:ignore];
            return;
        }

        /* Ask other Wine apps to yield activation to us. */
        processInfo = [NSProcessInfo processInfo];
        configDir = processInfo.environment[@"WINECONFIGDIR"];
        prefix = processInfo.environment[@"WINEPREFIX"];
        userInfo = @{
            WineActivatingAppPIDKey: @(processInfo.processIdentifier),
            WineActivatingAppPrefixKey: prefix ? prefix : @"",
            WineActivatingAppConfigDirKey: configDir ? configDir : @""
        };

        [[NSDistributedNotificationCenter defaultCenter]
            postNotificationName:WineAppWillActivateNotification
                          object:nil
                        userInfo:userInfo
              deliverImmediately:YES];

        /* This is racy. See the note in otherWineAppWillActivate:. */
        [NSApp activate];
     }

    static BOOL InputSourceShouldBeIgnored(TISInputSourceRef inputSource)
    {
        /* Certain system utilities are technically input sources, but we
           shouldn't consider them as such for our purposes. */
        static CFStringRef ignoredIDs[] = {
            /* The "Emoji & Symbols" palette. */
            CFSTR("com.apple.CharacterPaletteIM"),
            /* The on-screen keyboard and accessibility panel. */
            CFSTR("com.apple.inputmethod.AssistiveControl"),
            /* The popup for accented characters when you hold down a key. */
            CFSTR("com.apple.PressAndHold"),
            /* Emoji list on MacBooks with the Touch Bar. */
            CFSTR("com.apple.inputmethod.EmojiFunctionRowItem"),
            /* Dictation. Ideally this would actually receive key events, since
               escape cancels it, but it remains a "selected" input source even
               when not active, so we need to ignore it to avoid incorrectly
               sending input to it. */
            CFSTR("com.apple.inputmethod.ironwood"),
        };

        CFStringRef sourceID = TISGetInputSourceProperty(inputSource, kTISPropertyInputSourceID);
        for (int i = 0; i < sizeof(ignoredIDs) / sizeof(CFStringRef); i++)
        {
            if (CFEqual(sourceID, ignoredIDs[i]))
                return YES;
        }

        return NO;
    }

    - (BOOL) inputSourceIsInputMethod
    {
        static dispatch_once_t onceToken;
        static CFDictionaryRef filterDict;
        CFArrayRef enabledSources;
        CFIndex i;
        BOOL ret = NO;

        /* There may be multiple active ("selected") input sources, but there is
           always exactly one selected keyboard input source. For instance,
           handwriting methods are active simultaneously with a keyboard source.
           As the name implies, TISCopyCurrentKeyboardInputSource only returns
           the keyboard source, so it's not sufficient for our needs. We use
           TISCreateInputSourceList instead to find all selected sources. */
        dispatch_once(&onceToken, ^{
            filterDict = CFDictionaryCreate(NULL, (const void **)&kTISPropertyInputSourceIsSelected, (const void **)&kCFBooleanTrue, 1,
                                            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

        });
        enabledSources = TISCreateInputSourceList(filterDict, false);
        for (i = 0; i < CFArrayGetCount(enabledSources); i++)
        {
            TISInputSourceRef source = (TISInputSourceRef)CFArrayGetValueAtIndex(enabledSources, i);
            CFStringRef type = TISGetInputSourceProperty(source, kTISPropertyInputSourceType);

            /* kTISTypeKeyboardLayout is for physical keyboards. Any type other
               than that is an IME. */
            if (!CFEqual(type, kTISTypeKeyboardLayout) && !InputSourceShouldBeIgnored(source))
            {
                ret = YES;
                break;
            }
        }

        CFRelease(enabledSources);
        return ret;
     }

    - (void) releaseMouseCapture
    {
        TRACE("\n");

        // This might be invoked on a background thread by the distributed
        // notification center.  Shunt it to the main thread.
        if (![NSThread isMainThread])
        {
            dispatch_async(dispatch_get_main_queue(), ^{ [self releaseMouseCapture]; });
            return;
        }

        if (mouseCaptureWindow)
        {
            macdrv_event* event;

            event = macdrv_create_event(RELEASE_CAPTURE, mouseCaptureWindow);
            [mouseCaptureWindow.queue postEvent:event];
            macdrv_release_event(event);
        }
    }

    - (void) unminimizeWindowIfNoneVisible
    {
        WineWindow *bestOption = nil;

        if ([self isAnyWineWindowVisible])
            return;

        for (WineWindow *window in [NSApp windows])
        {
            if (![window isKindOfClass:[WineWindow class]] ||
                !([window isMiniaturized] || window.orderedOutForMinimize))
                continue;

            bestOption = window;

            /* Prefer any window that would actually show something. */
            if ([window presentsVisibleContent])
                break;
        }

        if (bestOption.orderedOutForMinimize)
            [bestOption restoreFromOrderOutForMinimize];
        else
            [bestOption deminiaturize:self];
    }

    - (void) setRetinaMode:(BOOL)mode
    {
        retina_on = mode;

        [clipCursorHandler setRetinaMode:mode];

        for (WineWindow* window in [NSApp windows])
        {
            if ([window isKindOfClass:[WineWindow class]])
                [window setRetinaMode:mode];
        }
    }


    /*
     * ---------- NSApplicationDelegate methods ----------
     */
    - (void)cgDisplay:(CGDirectDisplayID)display wasReconfiguredWithFlags:(CGDisplayChangeSummaryFlags)flags
    {
        NSDictionary *userInfo;

        TRACE("display %u flags %x\n", display, flags);

        primaryScreenHeightValid = FALSE;
        [self sendDisplaysChanged:FALSE];
        [self adjustWindowLevels];

        /* When the display configuration changes, the cursor position may jump.
           Accumulated mouse movement deltas are invalidated.  Make sure the
           next mouse move event starts over from an absolute baseline. */
        forceNextMouseMoveAbsolute = TRUE;
        [self reassertCursorSoon];

        userInfo = @{
            WineDisplayConfigurationNotificationDisplayIDKey: @(display),
            WineDisplayConfigurationNotificationFlagsKey: @(flags)
        };
        [NSNotificationCenter.defaultCenter postNotificationName:WineDisplayConfigurationChangedNotification
                                                          object:NSApp
                                                        userInfo:userInfo];
    }

    static void DisplayReconfigCallback(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *userInfo)
    {
        /* A callback with flag == kCGDisplayBeginConfigurationFlag is
           documented to be sent at the beginning of a change set. We should
           ignore it; the actual changes will come in separate callbacks. */
        if (flags == kCGDisplayBeginConfigurationFlag)
            return;

        /* We're called back on an internal CG thread, so kick this over to the
           main thread. */
        OnMainThreadAsync(^{
            [WineApplicationController.sharedController cgDisplay:display wasReconfiguredWithFlags:flags];
        });
    }

    - (void)applicationDidFinishLaunching:(NSNotification *)notification
    {
        TRACE("\n");
        CGDisplayRegisterReconfigurationCallback(DisplayReconfigCallback, NULL);
    }

    - (void)applicationDidBecomeActive:(NSNotification *)notification
    {
        NSNumber* displayID;
        NSDictionary* modesToRealize = [latentDisplayModes autorelease];

        TRACE("\n");

        latentDisplayModes = [[NSMutableDictionary alloc] init];

        /* From here on Windows gets the real modes again, which the modes
           set below become; a mode that cannot be set is no longer reported
           either.  The displays-changed event sent below makes Windows read
           them. */
        @synchronized(reportedLatentDisplayModes)
        {
            [reportedLatentDisplayModes removeAllObjects];
        }

        for (displayID in modesToRealize)
        {
            CGDisplayModeRef mode = (CGDisplayModeRef)modesToRealize[displayID];
            [self setMode:mode forDisplay:[displayID unsignedIntValue]];
        }

        [self updateFullscreenWindows];
        [self adjustWindowLevels:YES];

        if (beenActive)
            [self unminimizeWindowIfNoneVisible];
        beenActive = TRUE;

        // If a Wine process terminates abruptly while it has the display captured
        // and switched to a different resolution, Mac OS X will uncapture the
        // displays and switch their resolutions back.  However, the other Wine
        // processes won't have their notion of the desktop rect changed back.
        // This can lead them to refuse to draw or acknowledge clicks in certain
        // portions of their windows.
        //
        // To solve this, we synthesize a displays-changed event whenever we're
        // activated.  This will provoke a re-synchronization of Wine's notion of
        // the desktop rect with the actual state.
        [self sendDisplaysChanged:TRUE];

        // The cursor probably moved while we were inactive.  Accumulated mouse
        // movement deltas are invalidated.  Make sure the next mouse move event
        // starts over from an absolute baseline.
        forceNextMouseMoveAbsolute = TRUE;

        /* Another application may have set the cursor, and a pointer move
           while inactive left the presentation options alone.  While
           inactive, moves only arrive from inside Wine windows, so
           lastTargetWindow can be stale; look up the window under the
           pointer instead.  Force the cursor only over a Wine window, and
           elsewhere, such as over the Dock, put the arrow back. */
        lastTargetWindow = [self wineWindowUnderPoint:[NSEvent mouseLocation]];
        [self updateCursor:lastTargetWindow != nil];
        [self checkHiddenCursor];
        [self updateCursorLocationAssistance];
    }

    - (void) reportAppDeactivated
    {
        HWND foreground = NtUserGetForegroundWindow();
        WineWindow* window;

        TRACE("\n");

        NtUserClipCursor(NULL);

        for (window in [NSApp windows])
        {
            if ([window isKindOfClass:[WineWindow class]] &&
                macdrv_get_window_hwnd(window) == foreground)
            {
                TRACE("setting fg to desktop\n");
                NtUserSetForegroundWindowInternal(NtUserGetDesktopWindow());
                break;
            }
        }
    }

    - (void)applicationDidResignActive:(NSNotification *)notification
    {
        /* The user's display modes belong to the application that is active
           now.  applicationDidBecomeActive: sets ours again. */
        [self releaseCapturedDisplays];

        if (!temporarilyIgnoreResignEventsForDialog)
            [self reportAppDeactivated];

        [self releaseMouseCapture];
    }

    - (void) applicationDidUnhide:(NSNotification*)aNotification
    {
        TRACE("\n");
        [self adjustWindowLevels];
    }

    - (BOOL) applicationShouldHandleReopen:(NSApplication*)theApplication hasVisibleWindows:(BOOL)flag
    {
        // Note that "flag" is often wrong.  WineWindows are NSPanels and NSPanels
        // don't count as "visible windows" for this purpose.
        TRACE("\n");
        [self unminimizeWindowIfNoneVisible];
        return YES;
    }

    - (NSApplicationTerminateReply) applicationShouldTerminate:(NSApplication *)sender
    {
        NSApplicationTerminateReply ret = NSTerminateNow;
        NSAppleEventManager* m = [NSAppleEventManager sharedAppleEventManager];
        NSAppleEventDescriptor* desc = [m currentAppleEvent];
        macdrv_event* event;
        WineEventQueue* queue;

        TRACE("\n");

        event = macdrv_create_event(APP_QUIT_REQUESTED, nil);
        event->deliver = 1;
        switch ([[desc attributeDescriptorForKeyword:kAEQuitReason] int32Value])
        {
            case kAELogOut:
            case kAEReallyLogOut:
                event->app_quit_requested.reason = QUIT_REASON_LOGOUT;
                break;
            case kAEShowRestartDialog:
                event->app_quit_requested.reason = QUIT_REASON_RESTART;
                break;
            case kAEShowShutdownDialog:
                event->app_quit_requested.reason = QUIT_REASON_SHUTDOWN;
                break;
            default:
                event->app_quit_requested.reason = QUIT_REASON_NONE;
                break;
        }

        [eventQueuesLock lock];

        if ([eventQueues count])
        {
            for (queue in eventQueues)
                [queue postEvent:event];
            ret = NSTerminateLater;
        }

        [eventQueuesLock unlock];

        macdrv_release_event(event);

        return ret;
    }

    - (void)applicationWillBecomeActive:(NSNotification *)notification
    {
        TRACE("\n");

        /* cancel a pending deactivation from the permission prompt */
        dialogDeactivationSerial++;

        macdrv_update_clipboard_async();
    }

    - (void)applicationWillResignActive:(NSNotification *)notification
    {
        TRACE("\n");
        [self adjustWindowLevels:NO];
    }

/***********************************************************************
 *              PerformRequest
 *
 * Run-loop-source perform callback.  Pull request blocks from the
 * array of queued requests and invoke them.
 */
static void PerformRequest(void *info)
{
@autoreleasepool
{
    WineApplicationController* controller = [WineApplicationController sharedController];

    for (;;)
    {
        @autoreleasepool
        {
            __block dispatch_block_t block;

            dispatch_sync(controller->requestsManipQueue, ^{
                if ([controller->requests count])
                {
                    block = (dispatch_block_t)[controller->requests[0] retain];
                    [controller->requests removeObjectAtIndex:0];
                }
                else
                    block = nil;
            });

            if (!block)
                break;

            /* Keep going: an exception escaping from here would leave the
               remaining requests queued until the next one is signaled. */
            @try
            {
                block();
            }
            @catch (id e)
            {
                ERR("Exception discarded while performing a request: %s\n", debugstr_cf(e));
            }
            [block release];
        }
    }
}
}

/***********************************************************************
 *              OnMainThreadAsync
 *
 * Run a block on the main thread asynchronously.
 */
void OnMainThreadAsync(dispatch_block_t block)
{
    WineApplicationController* controller = [WineApplicationController sharedController];

    block = [block copy];
    dispatch_sync(controller->requestsManipQueue, ^{
        [controller->requests addObject:block];
    });
    [block release];
    CFRunLoopSourceSignal(controller->requestSource);
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

@end

/***********************************************************************
 *              macdrv_get_input_source_info
 *
 * Returns the keyboard layout uchr data, keyboard type and input source.
 */
void macdrv_get_input_source_info(CFDataRef* uchr, CGEventSourceKeyboardType* keyboard_type, bool* is_iso, TISInputSourceRef* input_source)
{
    *uchr = NULL;
    *keyboard_type = 0;
    *is_iso = false;
    if (input_source)
        *input_source = NULL;

    OnMainThread(^{
        TISInputSourceRef inputSourceLayout;

        inputSourceLayout = TISCopyCurrentKeyboardLayoutInputSource();
        if (inputSourceLayout)
        {
            CFDataRef data = TISGetInputSourceProperty(inputSourceLayout,
                                kTISPropertyUnicodeKeyLayoutData);
            *uchr = CFDataCreateCopy(NULL, data);
            CFRelease(inputSourceLayout);

            *keyboard_type = [WineApplicationController sharedController].keyboardType;
            *is_iso = (KBGetLayoutType(*keyboard_type) == kKeyboardISO);
            if (input_source)
                *input_source = TISCopyCurrentKeyboardInputSource();
        }
    });
}

/***********************************************************************
 *              macdrv_beep
 *
 * Play the beep sound configured by the user in System Preferences.
 */
void macdrv_beep(void)
{
    OnMainThreadAsync(^{
        NSBeep();
    });
}

/***********************************************************************
 *              macdrv_set_display_mode
 */
int macdrv_set_display_mode(CGDirectDisplayID displayID, CGDisplayModeRef display_mode)
{
    __block int ret = 0;

    /* win32u holds its display lock across this call.  While the main
       thread switches the mode, AppKit can start a live resize of a window
       of this thread, whose query handler reaches the display lock through
       GetSystemMetrics() and would block this thread on itself. */
    OnMainThreadWithoutQueries(^{
        ret = [[WineApplicationController sharedController] setMode:display_mode forDisplay:displayID];
    });

    return ret;
}

/***********************************************************************
 *              macdrv_copy_latent_display_mode
 *
 * Return a retained reference to the mode macdrv_set_display_mode() set
 * for the display while the application was inactive and that is not
 * applied yet, or NULL if there is none.  Any thread may call this.
 */
CGDisplayModeRef macdrv_copy_latent_display_mode(CGDirectDisplayID displayID)
{
    return [[WineApplicationController sharedController] copyReportedLatentModeForDisplay:displayID];
}

/***********************************************************************
 *              macdrv_set_cursor
 *
 * Set the cursor.
 *
 * If name is non-NULL, it is a selector for a class method on NSCursor
 * identifying the cursor to set.  In that case, frames is ignored.  If
 * name is NULL, then frames is used.
 *
 * frames is an array of dictionaries.  Each dictionary is a frame of
 * an animated cursor.  Under the key "image" is a CGImage for the
 * frame.  Under the key "duration" is a CFNumber time interval, in
 * seconds, for how long that frame is presented before proceeding to
 * the next frame.  Under the key "hotSpot" is a CFDictionary encoding a
 * CGPoint, to be decoded using CGPointMakeWithDictionaryRepresentation().
 * This is the hot spot, measured in pixels down and to the right of the
 * top-left corner of the image.
 *
 * scale multiplies the size of every frame image and its hot spot.  It
 * lets a cursor shown over a DPI-scaled window grow with the window.
 *
 * If the array has exactly 1 element, the cursor is static, not
 * animated.  If frames is NULL or has 0 elements, the cursor is hidden.
 */
void macdrv_set_cursor(CFStringRef name, CFArrayRef frames, CGFloat scale)
{
    SEL sel;

    sel = NSSelectorFromString((NSString*)name);
    if (sel)
    {
        OnMainThreadAsync(^{
            WineApplicationController* controller = [WineApplicationController sharedController];
            [controller setCursorWithFrames:nil scale:1];
            controller.cursor = [NSCursor performSelector:sel];
            [controller unhideCursor];
        });
    }
    else
    {
        NSArray* nsframes = (NSArray*)frames;
        if ([nsframes count])
        {
            OnMainThreadAsync(^{
                [[WineApplicationController sharedController] setCursorWithFrames:nsframes scale:scale];
            });
        }
        else
        {
            OnMainThreadAsync(^{
                WineApplicationController* controller = [WineApplicationController sharedController];
                [controller setCursorWithFrames:nil scale:1];
                [controller hideCursor];
            });
        }
    }
}

/***********************************************************************
 *              macdrv_get_cursor_position
 *
 * Obtains the current cursor position.  Returns zero on failure,
 * non-zero on success.
 */
int macdrv_get_cursor_position(CGPoint *pos)
{
    __block int ret = FALSE;

    OnMainThread(^{
        NSPoint location = [NSEvent mouseLocation];
        location = [[WineApplicationController sharedController] flippedMouseLocation:location];
        *pos = cgpoint_win_from_mac(NSPointToCGPoint(location));
        ret = TRUE;
    });

    return ret;
}

/***********************************************************************
 *              macdrv_set_cursor_position
 *
 * Sets the cursor position without generating events.  Returns zero on
 * failure, non-zero on success.
 */
int macdrv_set_cursor_position(CGPoint pos)
{
    __block int ret = 0;

    OnMainThread(^{
        ret = [[WineApplicationController sharedController] setCursorPosition:cgpoint_mac_from_win(pos)];
    });

    return ret;
}

/***********************************************************************
 *              macdrv_clip_cursor
 *
 * Sets the cursor cursor clipping rectangle.  If the rectangle is equal
 * to or larger than the whole desktop region, the cursor is unclipped.
 * Returns zero on failure, non-zero on success.
 */
int macdrv_clip_cursor(CGRect r)
{
    __block int ret = 0;

    OnMainThread(^{
        WineApplicationController* controller = [WineApplicationController sharedController];
        BOOL clipping = FALSE;
        CGRect rect = r;

        if (!CGRectIsInfinite(rect))
        {
            CGFloat left, top, right, bottom;

            rect = cgrect_mac_from_win(rect);

            /* In retina mode an odd pixel edge becomes a half-point edge, and a
               confinement rect takes effect rounded outward to whole points,
               which lets the cursor one pixel past the clip.  Round it inward,
               keeping at least the point around its centre. */
            left = ceil(CGRectGetMinX(rect));
            top = ceil(CGRectGetMinY(rect));
            right = floor(CGRectGetMaxX(rect));
            bottom = floor(CGRectGetMaxY(rect));
            if (right <= left)
            {
                left = floor(CGRectGetMidX(rect));
                right = left + 1;
            }
            if (bottom <= top)
            {
                top = floor(CGRectGetMidY(rect));
                bottom = top + 1;
            }
            rect = CGRectMake(left, top, right - left, bottom - top);
        }

        if (!CGRectIsInfinite(rect))
        {
            NSRect nsrect = NSRectFromCGRect(rect);
            NSScreen* screen;

            /* Convert the rectangle from top-down coords to bottom-up. */
            [controller flipRect:&nsrect];

            clipping = FALSE;
            for (screen in [NSScreen screens])
            {
                if (!NSContainsRect(nsrect, [screen frame]))
                {
                    clipping = TRUE;
                    break;
                }
            }
        }

        if (clipping)
            ret = [controller startClippingCursor:rect];
        else
            ret = [controller stopClippingCursor];
    });

    return ret;
}

/***********************************************************************
 *              macdrv_set_application_icon
 *
 * Set the application icon.  The images array contains CGImages.  If
 * there are more than one, then they represent different sizes or
 * color depths from the icon resource.  If images is NULL or empty,
 * restores the default application image.
 */
void macdrv_set_application_icon(CFArrayRef images)
{
    NSArray* imageArray = (NSArray*)images;

    OnMainThreadAsync(^{
        [[WineApplicationController sharedController] setApplicationIconFromCGImageArray:imageArray];
    });
}

/***********************************************************************
 *              macdrv_quit_reply
 */
void macdrv_quit_reply(int reply)
{
    OnMainThread(^{
        [NSApp replyToApplicationShouldTerminate:reply];
    });
}

/***********************************************************************
 *              macdrv_using_input_method
 */
bool macdrv_using_input_method(void)
{
    __block bool ret = false;

    OnMainThread(^{
        ret = [[WineApplicationController sharedController] inputSourceIsInputMethod];
    });

    return ret;
}

/***********************************************************************
 *              macdrv_set_mouse_capture_window
 */
void macdrv_set_mouse_capture_window(WineWindow *window)
{
    [window.queue discardEventsMatchingMask:event_mask_for_type(RELEASE_CAPTURE) forWindow:window];

    OnMainThread(^{
        [[WineApplicationController sharedController] setMouseCaptureWindow:window];
    });
}

const CFStringRef macdrv_input_source_input_key = CFSTR("input");
const CFStringRef macdrv_input_source_type_key = CFSTR("type");
const CFStringRef macdrv_input_source_lang_key = CFSTR("lang");

/***********************************************************************
 *              macdrv_create_input_source_list
 */
CFArrayRef macdrv_create_input_source_list(void)
{
    CFMutableArrayRef ret = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);

    OnMainThread(^{
        CFArrayRef input_list;
        CFDictionaryRef filter_dict;
        const void *filter_keys[2] = { kTISPropertyInputSourceCategory, kTISPropertyInputSourceIsSelectCapable };
        const void *filter_values[2] = { kTISCategoryKeyboardInputSource, kCFBooleanTrue };
        int i;

        filter_dict = CFDictionaryCreate(NULL, filter_keys, filter_values, sizeof(filter_keys)/sizeof(filter_keys[0]),
                                         &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        input_list = TISCreateInputSourceList(filter_dict, false);

        for (i = 0; i < CFArrayGetCount(input_list); i++)
        {
            TISInputSourceRef input = (TISInputSourceRef)CFArrayGetValueAtIndex(input_list, i);
            CFArrayRef source_langs = TISGetInputSourceProperty(input, kTISPropertyInputSourceLanguages);
            CFDictionaryRef entry;
            const void *input_keys[3] = { macdrv_input_source_input_key,
                                          macdrv_input_source_type_key,
                                          macdrv_input_source_lang_key };
            const void *input_values[3];

            input_values[0] = input;
            input_values[1] = TISGetInputSourceProperty(input, kTISPropertyInputSourceType);
            input_values[2] = CFArrayGetValueAtIndex(source_langs, 0);

            entry = CFDictionaryCreate(NULL, input_keys, input_values, sizeof(input_keys) / sizeof(input_keys[0]),
                                       &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

            CFArrayAppendValue(ret, entry);
            CFRelease(entry);
        }
        CFRelease(input_list);
        CFRelease(filter_dict);
    });

    return ret;
}

bool macdrv_select_input_source(TISInputSourceRef input_source)
{
    __block bool ret = false;

    OnMainThread(^{
        ret = (TISSelectInputSource(input_source) == noErr);
    });

    return ret;
}

bool macdrv_get_ime_open_status(TISInputSourceRef input_source)
{
    __block bool ret;

    dispatch_sync(dispatch_get_main_queue(), ^{
        CFStringRef type = TISGetInputSourceProperty(input_source, kTISPropertyInputSourceType);
        CFStringRef mode = TISGetInputSourceProperty(input_source, kTISPropertyInputModeID);

        ret = !CFEqual(type, kTISTypeKeyboardLayout) &&
              (!mode || !CFEqual(mode, CFSTR("com.apple.inputmethod.Roman")));
    });

    return ret;
}

void macdrv_set_cocoa_retina_mode(bool new_mode)
{
    OnMainThread(^{
        [[WineApplicationController sharedController] setRetinaMode:new_mode];
    });
}
