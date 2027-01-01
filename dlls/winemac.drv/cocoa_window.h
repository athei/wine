/*
 * MACDRV Cocoa window declarations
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

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>


@class WineEventQueue;


@interface WineWindow : NSPanel <NSWindowDelegate>
{
    BOOL disabled;
    BOOL noForeground;
    BOOL preventsAppActivation;
    BOOL floating;
    BOOL resizable;
    BOOL maximized;
    BOOL fullscreen;
    BOOL pendingMinimize;
    BOOL miniaturizing;
    BOOL restoreWhenMiniaturized;
    BOOL orderedOutForMinimize;
    BOOL pendingOrderOut;
    BOOL savedVisibleState;
    BOOL drawnSinceShown;
    BOOL closing;
    WineWindow* latentParentWindow;
    NSMutableArray* latentChildWindows;

    void* hwnd;
    WineEventQueue* queue;

    NSRect wineContentRect;
    NSRect roundedWineContentRect;

    BOOL shapeChangedSinceLastDraw;

    BOOL usePerPixelAlpha;

    NSUInteger lastModifierFlags;

    NSRect frameAtResizeStart;
    BOOL resizingFromLeft, resizingFromTop;
    BOOL adjustingToScreen;
    BOOL liveResizeForScreen;
    /* The frame Cocoa moved the window to for a changed screen, empty when
       there is none, and the frame and content rect it had before. */
    NSRect screenChangeFrame;
    NSRect screenChangeOldFrame;
    NSRect screenChangeContentRect;

    void* ime_update;
    BOOL commandDone;

    /* In Win32 screen coordinates, guarded by ime_composition_rect_mutex:
       the rect the program set for the input method window, and the one
       used when it never set one. */
    CGRect imeCompositionRect;
    CGRect imeFallbackRect;
    BOOL imeCompositionRectSet;
    BOOL imeFallbackRectSet;

    NSSize savedContentMinSize;
    NSSize savedContentMaxSize;

    BOOL enteringFullScreen;
    BOOL exitingFullScreen;
    NSRect nonFullscreenFrame;
    NSTimeInterval enteredFullScreenTime;

    int draggingPhase;
    NSPoint dragStartPosition;
    NSPoint dragWindowStartPosition;

    NSTimeInterval lastDockIconSnapshot;

    BOOL ignore_windowDeminiaturize;
    BOOL ignore_windowResize;
    BOOL fakingClose;

    CAShapeLayer* contentViewMaskLayer;
    CGRect contentViewMaskRect;
    BOOL shapePending;
}

@property (retain, readonly, nonatomic) WineEventQueue* queue;
@property (readonly, nonatomic) BOOL disabled;
@property (readonly, nonatomic) BOOL noForeground;
@property (readonly, nonatomic) BOOL preventsAppActivation;
@property (readonly, nonatomic) BOOL floating;
@property (readonly, getter=isFullscreen, nonatomic) BOOL fullscreen;
@property (readonly, getter=isFakingClose, nonatomic) BOOL fakingClose;
/* A minimize that Windows asked for has not reached the Dock yet. */
@property (readonly, nonatomic) BOOL miniaturizing;
/* Windows has the window minimized, and it was ordered out instead of
   miniaturized because the application was inactive. */
@property (readonly, nonatomic) BOOL orderedOutForMinimize;
/* Set on the main thread when the window is being destroyed. From then on
   the references that events and queries hold may be the last ones. */
@property (readonly, nonatomic) BOOL closing;
@property (readonly, nonatomic) NSRect wine_fractionalFrame;

/* Whether this window, when ordered in and not miniaturized, would appear to
   the user on-screen. That means it has a non-zero size and is not empty-
   shaped, or has a child window that meets those criteria. */
@property (readonly, nonatomic) BOOL presentsVisibleContent;

    - (NSInteger) minimumLevelForActive:(BOOL)active;
    - (void) updateFullscreen;
    - (BOOL) coversMenuBarScreen;

    - (void) postKeyEvent:(NSEvent *)theEvent;
    - (void) postBroughtForwardEvent;
    - (void) restoreFromOrderOutForMinimize;

    - (WineWindow*) ancestorWineWindow;

    - (void) updateForCursorClipping;

    - (void) setRetinaMode:(BOOL)mode;

    - (void) setImeCompositionRect:(CGRect)rect fallback:(BOOL)fallback;
    - (BOOL) getImeCompositionRect:(CGRect*)rect;

@end
