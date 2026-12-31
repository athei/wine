/*
 * MACDRV windowing driver
 *
 * Copyright 1993, 1994, 1995, 1996, 2001 Alexandre Julliard
 * Copyright 1993 David Metcalfe
 * Copyright 1995, 1996 Alex Korobka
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

#if 0
#pragma makedep unix
#endif

#include "config.h"
#include "macdrv.h"

#include <IOKit/pwr_mgt/IOPMLib.h>

WINE_DEFAULT_DEBUG_CHANNEL(macdrv);


static pthread_mutex_t win_data_mutex;
static CFMutableDictionaryRef win_datas;
/* how many times this thread holds the window data */
static __thread unsigned int win_data_locks;

static unsigned int activate_on_focus_time;


/* per-monitor DPI aware NtUserSetWindowPos call */
static BOOL set_window_pos(HWND hwnd, HWND after, INT x, INT y, INT cx, INT cy, UINT flags)
{
    UINT context = NtUserSetThreadDpiAwarenessContext(NTUSER_DPI_PER_MONITOR_AWARE_V2);
    BOOL ret = NtUserSetWindowPos(hwnd, after, x, y, cx, cy, flags);
    NtUserSetThreadDpiAwarenessContext(context);
    return ret;
}


static struct macdrv_window_features get_window_features_for_style(DWORD style, DWORD ex_style, BOOL shaped)
{
    struct macdrv_window_features wf = {0};

    if (ex_style & WS_EX_NOACTIVATE) wf.prevents_app_activation = TRUE;

    if ((style & WS_CAPTION) == WS_CAPTION && !(ex_style & WS_EX_LAYERED))
    {
        wf.shadow = TRUE;
        if (!shaped)
        {
            wf.title_bar = TRUE;
            if (style & WS_SYSMENU) wf.close_button = TRUE;
            if (style & WS_MINIMIZEBOX) wf.minimize_button = TRUE;
            if (style & WS_MAXIMIZEBOX) wf.maximize_button = TRUE;
            if (ex_style & WS_EX_TOOLWINDOW) wf.utility = TRUE;
        }
    }
    if (style & WS_THICKFRAME)
    {
        wf.shadow = TRUE;
        if (!shaped) wf.resizable = TRUE;
    }
    else if (ex_style & WS_EX_DLGMODALFRAME) wf.shadow = TRUE;
    else if ((style & (WS_DLGFRAME|WS_BORDER)) == WS_DLGFRAME) wf.shadow = TRUE;

    return wf;
}

/***********************************************************************
 *              get_cocoa_window_features
 */
static struct macdrv_window_features get_cocoa_window_features(struct macdrv_win_data *data, DWORD style, DWORD ex_style)
{
    struct macdrv_window_features wf = {0};

    if (ex_style & WS_EX_NOACTIVATE) wf.prevents_app_activation = TRUE;
    if (EqualRect(&data->rects.window, &data->rects.visible)) return wf;

    return get_window_features_for_style(style, ex_style, data->shaped);
}


/*******************************************************************
 *              can_window_become_foreground
 *
 * Check if the specified window can become the foreground/key
 * window.
 */
static inline BOOL can_window_become_foreground(HWND hwnd)
{
    LONG style = NtUserGetWindowLongW(hwnd, GWL_STYLE);

    if (!(style & WS_VISIBLE)) return FALSE;
    if ((style & (WS_POPUP|WS_CHILD)) == WS_CHILD) return FALSE;
    if (hwnd == NtUserGetDesktopWindow()) return FALSE;
    return !(style & WS_DISABLED);
}


/***********************************************************************
 *              get_cocoa_window_state
 */
static void get_cocoa_window_state(struct macdrv_win_data *data,
                                   DWORD style, DWORD ex_style,
                                   struct macdrv_window_state* state)
{
    memset(state, 0, sizeof(*state));
    state->disabled = (style & WS_DISABLED) != 0;
    state->no_foreground = !can_window_become_foreground(data->hwnd);
    state->floating = (ex_style & WS_EX_TOPMOST) != 0;
    state->excluded_by_expose = state->excluded_by_cycle =
        (!(ex_style & WS_EX_APPWINDOW) &&
         (NtUserGetWindowRelative(data->hwnd, GW_OWNER) || (ex_style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))));
    if (IsRectEmpty(&data->rects.window))
        state->excluded_by_expose = TRUE;
    state->minimized = (style & WS_MINIMIZE) != 0;
    state->minimized_valid = state->minimized != data->minimized;
    state->maximized = (style & WS_MAXIMIZE) != 0;
}


/***********************************************************************
 *              constrain_window_frame
 *
 * Alter a window frame rectangle to fit within a) Cocoa's documented
 * limits, and b) sane sizes, like twice the desktop rect.
 */
static void constrain_window_frame(CGPoint* origin, CGSize* size)
{
    CGRect desktop_rect = macdrv_get_desktop_rect();
    int max_width, max_height;

    max_width = min(32000, 2 * CGRectGetWidth(desktop_rect));
    max_height = min(32000, 2 * CGRectGetHeight(desktop_rect));

    if (origin)
    {
        if (origin->x < -16000) origin->x = -16000;
        if (origin->y < -16000) origin->y = -16000;
        if (origin->x > 16000) origin->x = 16000;
        if (origin->y > 16000) origin->y = 16000;
    }
    if (size)
    {
        if (size->width > max_width) size->width = max_width;
        if (size->height > max_height) size->height = max_height;
    }
}


/***********************************************************************
 *              alloc_win_data
 */
static struct macdrv_win_data *alloc_win_data(HWND hwnd)
{
    struct macdrv_win_data *data;

    if ((data = calloc(1, sizeof(*data))))
    {
        data->hwnd = hwnd;
        pthread_mutex_lock(&win_data_mutex);
        win_data_locks++;
        if (!win_datas)
            win_datas = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
        CFDictionarySetValue(win_datas, hwnd, data);
    }
    return data;
}


/***********************************************************************
 *              get_win_data
 *
 * Lock and return the data structure associated with a window.
 */
struct macdrv_win_data *get_win_data(HWND hwnd)
{
    struct macdrv_win_data *data;

    if (!hwnd) return NULL;
    pthread_mutex_lock(&win_data_mutex);
    if (win_datas && (data = (struct macdrv_win_data*)CFDictionaryGetValue(win_datas, hwnd)))
    {
        win_data_locks++;
        return data;
    }
    pthread_mutex_unlock(&win_data_mutex);
    return NULL;
}


/***********************************************************************
 *              release_win_data
 *
 * Release the data returned by get_win_data.
 */
void release_win_data(struct macdrv_win_data *data)
{
    if (!data) return;
    win_data_locks--;
    pthread_mutex_unlock(&win_data_mutex);
}


/***********************************************************************
 *              macdrv_holds_win_data
 *
 * Whether the calling thread is between get_win_data and
 * release_win_data, where it must not run the program's code: that can
 * wait for a thread that needs the window data, such as one presenting.
 */
bool macdrv_holds_win_data(void)
{
    return win_data_locks != 0;
}


/***********************************************************************
 *              macdrv_get_cocoa_window
 *
 * Return the Mac window associated with the full area of a window
 */
WineWindow *macdrv_get_cocoa_window(HWND hwnd, bool require_on_screen)
{
    struct macdrv_win_data *data = get_win_data(hwnd);
    WineWindow *ret = NULL;
    if (data && (data->on_screen || !require_on_screen))
        ret = data->cocoa_window;
    release_win_data(data);
    return ret;
}


/***********************************************************************
 *              set_cocoa_window_properties
 *
 * Set the window properties for a Cocoa window based on its Windows
 * properties.
 */
static void set_cocoa_window_properties(struct macdrv_win_data *data)
{
    DWORD style, ex_style;
    HWND owner;
    WineWindow *owner_win;
    struct macdrv_window_features wf;
    struct macdrv_window_state state;

    style = NtUserGetWindowLongW(data->hwnd, GWL_STYLE);
    ex_style = NtUserGetWindowLongW(data->hwnd, GWL_EXSTYLE);

    owner = NtUserGetWindowRelative(data->hwnd, GW_OWNER);
    if (owner)
        owner = NtUserGetAncestor(owner, GA_ROOT);
    owner_win = macdrv_get_cocoa_window(owner, TRUE);
    macdrv_set_cocoa_parent_window(data->cocoa_window, owner_win);

    wf = get_cocoa_window_features(data, style, ex_style);
    macdrv_set_cocoa_window_features(data->cocoa_window, &wf);

    get_cocoa_window_state(data, style, ex_style, &state);
    macdrv_set_cocoa_window_state(data->cocoa_window, &state);
    if (state.minimized_valid)
        data->minimized = state.minimized;
}


/***********************************************************************
 *              sync_window_region
 *
 * Update the window region.
 */
static void sync_window_region(struct macdrv_win_data *data, HRGN win_region)
{
    if (!data->cocoa_window) return;

    if (IsRectEmpty(&data->rects.window))  /* set an empty shape */
    {
        data->shaped = FALSE;
        TRACE("win %p/%p setting empty shape for zero-sized window\n", data->hwnd, data->cocoa_window);
        macdrv_set_window_shape(data->cocoa_window, &CGRectZero, 1);
        return;
    }

    /* use surface shape instead */
    macdrv_set_window_shape(data->cocoa_window, NULL, 0);
}


/***********************************************************************
 *              set_shape_pending
 *
 * A window region reaches the Cocoa window as a shape image with the next
 * flush, which can come after the window is shown.  Tell the Cocoa window
 * about the region before that, so that it counts as shaped meanwhile.
 */
void set_shape_pending(struct macdrv_win_data *data, bool pending)
{
    if (!data->cocoa_window || !data->shape_pending == !pending) return;
    macdrv_window_set_shape_pending(data->cocoa_window, pending);
    data->shape_pending = pending;
}


/***********************************************************************
 *              sync_window_opacity
 */
static void sync_window_opacity(struct macdrv_win_data *data, BYTE alpha,
                                BOOL per_pixel_alpha, DWORD flags)
{
    CGFloat opacity = 1.0;

    if (flags & LWA_ALPHA) opacity = alpha / 255.0;

    TRACE("setting window %p/%p alpha to %g\n", data->hwnd, data->cocoa_window, opacity);
    macdrv_set_window_alpha(data->cocoa_window, opacity);

    if (!data->per_pixel_alpha != !per_pixel_alpha)
    {
        TRACE("setting window %p/%p per-pixel-alpha to %d\n", data->hwnd, data->cocoa_window, per_pixel_alpha);
        macdrv_window_use_per_pixel_alpha(data->cocoa_window, per_pixel_alpha);
        data->per_pixel_alpha = per_pixel_alpha;
    }
}


/***********************************************************************
 *              sync_window_min_max_info
 */
static void sync_window_min_max_info(HWND hwnd)
{
    LONG style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    LONG exstyle = NtUserGetWindowLongW(hwnd, GWL_EXSTYLE);
    UINT dpi = NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI);
    RECT win_rect, primary_monitor_rect;
    MINMAXINFO minmax;
    LONG adjustedStyle;
    INT xinc, yinc;
    WINDOWPLACEMENT wpl;
    HMONITOR monitor;
    struct macdrv_win_data *data;
    BOOL menu;

    TRACE("win %p\n", hwnd);

    if (!macdrv_get_cocoa_window(hwnd, FALSE)) return;

    NtUserGetWindowRect(hwnd, &win_rect, dpi);
    minmax.ptReserved.x = win_rect.left;
    minmax.ptReserved.y = win_rect.top;

    if ((style & WS_CAPTION) == WS_CAPTION)
        adjustedStyle = style & ~WS_BORDER; /* WS_CAPTION = WS_DLGFRAME | WS_BORDER */
    else
        adjustedStyle = style;

    primary_monitor_rect.left = primary_monitor_rect.top = 0;
    primary_monitor_rect.right = NtUserGetSystemMetrics(SM_CXSCREEN);
    primary_monitor_rect.bottom = NtUserGetSystemMetrics(SM_CYSCREEN);
    menu = ((style & WS_POPUP) && NtUserGetWindowLongPtrW(hwnd, GWLP_ID));
    NtUserAdjustWindowRect(&primary_monitor_rect, adjustedStyle, menu, exstyle, dpi);

    xinc = -primary_monitor_rect.left;
    yinc = -primary_monitor_rect.top;

    minmax.ptMaxSize.x = primary_monitor_rect.right - primary_monitor_rect.left;
    minmax.ptMaxSize.y = primary_monitor_rect.bottom - primary_monitor_rect.top;
    minmax.ptMaxPosition.x = -xinc;
    minmax.ptMaxPosition.y = -yinc;
    if (style & (WS_DLGFRAME | WS_BORDER))
    {
        minmax.ptMinTrackSize.x = NtUserGetSystemMetrics(SM_CXMINTRACK);
        minmax.ptMinTrackSize.y = NtUserGetSystemMetrics(SM_CYMINTRACK);
    }
    else
    {
        minmax.ptMinTrackSize.x = 2 * xinc;
        minmax.ptMinTrackSize.y = 2 * yinc;
    }
    minmax.ptMaxTrackSize.x = NtUserGetSystemMetrics(SM_CXMAXTRACK);
    minmax.ptMaxTrackSize.y = NtUserGetSystemMetrics(SM_CYMAXTRACK);

    wpl.length = sizeof(wpl);
    if (NtUserGetWindowPlacement(hwnd, &wpl) && (wpl.ptMaxPosition.x != -1 || wpl.ptMaxPosition.y != -1))
    {
        minmax.ptMaxPosition = wpl.ptMaxPosition;

        /* Convert from GetWindowPlacement's workspace coordinates to screen coordinates. */
        minmax.ptMaxPosition.x -= wpl.rcNormalPosition.left - win_rect.left;
        minmax.ptMaxPosition.y -= wpl.rcNormalPosition.top - win_rect.top;
    }

    TRACE("initial ptMaxSize %s ptMaxPosition %s ptMinTrackSize %s ptMaxTrackSize %s\n", wine_dbgstr_point(&minmax.ptMaxSize),
          wine_dbgstr_point(&minmax.ptMaxPosition), wine_dbgstr_point(&minmax.ptMinTrackSize), wine_dbgstr_point(&minmax.ptMaxTrackSize));

    send_message(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&minmax);

    TRACE("app's ptMaxSize %s ptMaxPosition %s ptMinTrackSize %s ptMaxTrackSize %s\n", wine_dbgstr_point(&minmax.ptMaxSize),
          wine_dbgstr_point(&minmax.ptMaxPosition), wine_dbgstr_point(&minmax.ptMinTrackSize), wine_dbgstr_point(&minmax.ptMaxTrackSize));

    /* if the app didn't change the values, adapt them for the window's monitor */
    if ((monitor = NtUserMonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY)))
    {
        MONITORINFO mon_info;
        RECT monitor_rect;

        mon_info.cbSize = sizeof(mon_info);
        NtUserGetMonitorInfo(monitor, &mon_info);

        if ((style & WS_MAXIMIZEBOX) && ((style & WS_CAPTION) == WS_CAPTION || !(style & WS_POPUP)))
            monitor_rect = mon_info.rcWork;
        else
            monitor_rect = mon_info.rcMonitor;

        if (minmax.ptMaxSize.x == primary_monitor_rect.right - primary_monitor_rect.left &&
            minmax.ptMaxSize.y == primary_monitor_rect.bottom - primary_monitor_rect.top)
        {
            minmax.ptMaxSize.x = (monitor_rect.right - monitor_rect.left) + 2 * xinc;
            minmax.ptMaxSize.y = (monitor_rect.bottom - monitor_rect.top) + 2 * yinc;
        }
        if (minmax.ptMaxPosition.x == -xinc && minmax.ptMaxPosition.y == -yinc)
        {
            minmax.ptMaxPosition.x = monitor_rect.left - xinc;
            minmax.ptMaxPosition.y = monitor_rect.top - yinc;
        }
    }

    minmax.ptMaxTrackSize.x = max(minmax.ptMaxTrackSize.x, minmax.ptMinTrackSize.x);
    minmax.ptMaxTrackSize.y = max(minmax.ptMaxTrackSize.y, minmax.ptMinTrackSize.y);

    TRACE("adjusted ptMaxSize %s ptMaxPosition %s ptMinTrackSize %s ptMaxTrackSize %s\n", wine_dbgstr_point(&minmax.ptMaxSize),
          wine_dbgstr_point(&minmax.ptMaxPosition), wine_dbgstr_point(&minmax.ptMinTrackSize), wine_dbgstr_point(&minmax.ptMaxTrackSize));

    if ((data = get_win_data(hwnd)) && data->cocoa_window)
    {
        RECT min_rect, max_rect;
        CGSize min_size, max_size;

        SetRect(&min_rect, 0, 0, minmax.ptMinTrackSize.x, minmax.ptMinTrackSize.y);
        min_rect = visible_rect_from_window(&data->rects, min_rect);
        min_size = CGSizeMake(min_rect.right - min_rect.left, min_rect.bottom - min_rect.top);

        if (minmax.ptMaxTrackSize.x == NtUserGetSystemMetrics(SM_CXMAXTRACK) &&
            minmax.ptMaxTrackSize.y == NtUserGetSystemMetrics(SM_CYMAXTRACK))
            max_size = CGSizeMake(CGFLOAT_MAX, CGFLOAT_MAX);
        else
        {
            SetRect(&max_rect, 0, 0, minmax.ptMaxTrackSize.x, minmax.ptMaxTrackSize.y);
            max_rect = visible_rect_from_window(&data->rects, max_rect);
            max_size = CGSizeMake(max_rect.right - max_rect.left, max_rect.bottom - max_rect.top);
        }

        constrain_window_frame(NULL, &max_size);

        TRACE("min_size (%g,%g) max_size (%g,%g)\n", min_size.width, min_size.height, max_size.width, max_size.height);
        macdrv_set_window_min_max_sizes(data->cocoa_window, min_size, max_size);
    }

    release_win_data(data);
}


/**********************************************************************
 *              create_cocoa_window
 *
 * Create the whole Mac window for a given window
 */
static void create_cocoa_window(struct macdrv_win_data *data)
{
    struct macdrv_thread_data *thread_data = macdrv_init_thread_data();
    WCHAR text[1024];
    struct macdrv_window_features wf;
    CGRect frame;
    DWORD style, ex_style;
    HRGN win_rgn;
    COLORREF key;
    BYTE alpha;
    DWORD layered_flags;

    if ((win_rgn = NtGdiCreateRectRgn(0, 0, 0, 0)) &&
        NtUserGetWindowRgnEx(data->hwnd, win_rgn, 0) == ERROR)
    {
        NtGdiDeleteObjectApp(win_rgn);
        win_rgn = 0;
    }
    data->shaped = (win_rgn != 0);

    style = NtUserGetWindowLongW(data->hwnd, GWL_STYLE);
    ex_style = NtUserGetWindowLongW(data->hwnd, GWL_EXSTYLE);

    wf = get_cocoa_window_features(data, style, ex_style);

    frame = cgrect_from_rect(data->rects.visible);
    constrain_window_frame(&frame.origin, &frame.size);
    if (frame.size.width < 1 || frame.size.height < 1)
        frame.size.width = frame.size.height = 1;

    TRACE("creating %p window %s whole %s client %s\n", data->hwnd, wine_dbgstr_rect(&data->rects.window),
          wine_dbgstr_rect(&data->rects.visible), wine_dbgstr_rect(&data->rects.client));

    data->cocoa_window = macdrv_create_cocoa_window(&wf, frame, data->hwnd, thread_data->queue);
    if (!data->cocoa_window) goto done;
    if (data->shaped) set_shape_pending(data, TRUE);

    set_cocoa_window_properties(data);

    /* set the window text */
    if (!NtUserInternalGetWindowText(data->hwnd, text, ARRAY_SIZE(text))) text[0] = 0;
    macdrv_set_cocoa_window_title(data->cocoa_window, text, wcslen(text));

    /* set the window region */
    if (win_rgn || IsRectEmpty(&data->rects.window)) sync_window_region(data, win_rgn);

    /* set the window opacity */
    if (!NtUserGetLayeredWindowAttributes(data->hwnd, &key, &alpha, &layered_flags)) layered_flags = 0;
    sync_window_opacity(data, alpha, FALSE, layered_flags);

done:
    if (win_rgn) NtGdiDeleteObjectApp(win_rgn);
}


/**********************************************************************
 *              destroy_cocoa_window
 *
 * Destroy the whole Mac window for a given window.
 */
static void destroy_cocoa_window(struct macdrv_win_data *data)
{
    if (!data->cocoa_window) return;

    TRACE("win %p Cocoa win %p\n", data->hwnd, data->cocoa_window);

    macdrv_destroy_cocoa_window(data->cocoa_window);
    data->cocoa_window = 0;
    data->on_screen = FALSE;
    data->shape_pending = FALSE;
}


/***********************************************************************
 *              macdrv_create_win_data
 *
 * Create a Mac data window structure for an existing window.
 */
static struct macdrv_win_data *macdrv_create_win_data(HWND hwnd, const struct window_rects *rects)
{
    struct macdrv_win_data *data;
    HWND parent;
    UINT dpi;

    if (NtUserGetWindowThread(hwnd, NULL) != GetCurrentThreadId()) return NULL;

    if (!(parent = NtUserGetAncestor(hwnd, GA_PARENT)))  /* desktop */
    {
        macdrv_init_thread_data();
        return NULL;
    }

    dpi = NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI);
    if (!(data = alloc_win_data(hwnd))) return NULL;
    data->rects = *rects;
    data->rects_dpi = dpi;

    if (parent == NtUserGetDesktopWindow())
        create_cocoa_window(data);

    TRACE("win %p/%p window %s whole %s client %s\n",
           hwnd, data->cocoa_window, wine_dbgstr_rect(&data->rects.window),
           wine_dbgstr_rect(&data->rects.visible), wine_dbgstr_rect(&data->rects.client));
    return data;
}


/**********************************************************************
 *              is_owned_by
 */
static BOOL is_owned_by(HWND hwnd, HWND maybe_owner)
{
    while (1)
    {
        HWND hwnd2 = NtUserGetWindowRelative(hwnd, GW_OWNER);
        if (!hwnd2)
            hwnd2 = NtUserGetAncestor(hwnd, GA_ROOT);
        if (!hwnd2 || hwnd2 == hwnd)
            break;
        if (hwnd2 == maybe_owner)
            return TRUE;
        hwnd = hwnd2;
    }

    return FALSE;
}


/**********************************************************************
 *              is_all_the_way_front
 */
static BOOL is_all_the_way_front(HWND hwnd)
{
    BOOL topmost = (NtUserGetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    HWND prev = hwnd;

    while ((prev = NtUserGetWindowRelative(prev, GW_HWNDPREV)))
    {
        if (!topmost && (NtUserGetWindowLongW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0)
            return TRUE;
        if (!is_owned_by(prev, hwnd))
            return FALSE;
    }

    return TRUE;
}


/***********************************************************************
 *              set_focus
 */
static void set_focus(HWND hwnd, BOOL raise)
{
    struct macdrv_win_data *data;

    if (!(hwnd = NtUserGetAncestor(hwnd, GA_ROOT))) return;

    if (raise && hwnd == NtUserGetForegroundWindow() && hwnd != NtUserGetDesktopWindow() && !is_all_the_way_front(hwnd))
        NtUserSetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    if (!(data = get_win_data(hwnd))) return;

    if (data->cocoa_window && data->on_screen)
    {
        BOOL activate = activate_on_focus_time && (NtGetTickCount() - activate_on_focus_time < 2000);
        /* Set Mac focus */
        macdrv_give_cocoa_window_focus(data->cocoa_window, activate);
        activate_on_focus_time = 0;
    }

    release_win_data(data);
}

/***********************************************************************
 *              show_window
 */
static void show_window(struct macdrv_win_data *data)
{
    HWND prev = NULL;
    HWND next = NULL;
    WineWindow *prev_window = NULL;
    WineWindow *next_window = NULL;
    BOOL activate = FALSE;
    GUITHREADINFO info;

    /* find window that this one must be after */
    prev = NtUserGetWindowRelative(data->hwnd, GW_HWNDPREV);
    while (prev && !((NtUserGetWindowLongW(prev, GWL_STYLE) & (WS_VISIBLE | WS_MINIMIZE)) == WS_VISIBLE &&
                     (prev_window = macdrv_get_cocoa_window(prev, TRUE))))
        prev = NtUserGetWindowRelative(prev, GW_HWNDPREV);
    if (!prev_window)
    {
        /* find window that this one must be before */
        next = NtUserGetWindowRelative(data->hwnd, GW_HWNDNEXT);
        while (next && !((NtUserGetWindowLongW(next, GWL_STYLE) & (WS_VISIBLE | WS_MINIMIZE)) == WS_VISIBLE &&
                         (next_window = macdrv_get_cocoa_window(next, TRUE))))
            next = NtUserGetWindowRelative(next, GW_HWNDNEXT);
    }

    TRACE("win %p/%p below %p/%p above %p/%p\n",
          data->hwnd, data->cocoa_window, prev, prev_window, next, next_window);

    if (!prev_window)
        activate = activate_on_focus_time && (NtGetTickCount() - activate_on_focus_time < 2000);
    macdrv_order_cocoa_window(data->cocoa_window, prev_window, next_window, activate);
    data->on_screen = TRUE;

    info.cbSize = sizeof(info);
    if (NtUserGetGUIThreadInfo(NtUserGetWindowThread(data->hwnd, NULL), &info) && info.hwndFocus &&
        (data->hwnd == info.hwndFocus || NtUserIsChild(data->hwnd, info.hwndFocus)))
        set_focus(info.hwndFocus, FALSE);
    if (activate)
        activate_on_focus_time = 0;
}


/***********************************************************************
 *              hide_window
 */
static void hide_window(struct macdrv_win_data *data)
{
    TRACE("win %p/%p\n", data->hwnd, data->cocoa_window);

    if (data->cocoa_window)
        macdrv_hide_cocoa_window(data->cocoa_window);
    data->on_screen = FALSE;
}


/***********************************************************************
 *              get_region_data
 *
 * Calls GetRegionData on the given region and converts the rectangle
 * array to CGRect format. The returned buffer must be freed by caller.
 * If hdc_lptodp is not 0, the rectangles are converted through LPtoDP.
 */
RGNDATA *get_region_data(HRGN hrgn, HDC hdc_lptodp)
{
    RGNDATA *data;
    DWORD size;
    int i;
    RECT *rect;
    CGRect *cgrect;

    if (!hrgn || !(size = NtGdiGetRegionData(hrgn, 0, NULL))) return NULL;
    if (sizeof(CGRect) > sizeof(RECT))
    {
        /* add extra size for CGRect array */
        int count = (size - sizeof(RGNDATAHEADER)) / sizeof(RECT);
        size += count * (sizeof(CGRect) - sizeof(RECT));
    }
    if (!(data = malloc(size))) return NULL;
    if (!NtGdiGetRegionData(hrgn, size, data))
    {
        free(data);
        return NULL;
    }

    rect = (RECT *)data->Buffer;
    cgrect = (CGRect *)data->Buffer;
    if (hdc_lptodp)  /* map to device coordinates */
    {
        NtGdiTransformPoints(hdc_lptodp, (POINT *)rect, (POINT *)rect,
                             data->rdh.nCount * 2, NtGdiLPtoDP);
        for (i = 0; i < data->rdh.nCount; i++)
        {
            if (rect[i].right < rect[i].left)
            {
                INT tmp = rect[i].right;
                rect[i].right = rect[i].left;
                rect[i].left = tmp;
            }
            if (rect[i].bottom < rect[i].top)
            {
                INT tmp = rect[i].bottom;
                rect[i].bottom = rect[i].top;
                rect[i].top = tmp;
            }
        }
    }

    if (sizeof(CGRect) > sizeof(RECT))
    {
        /* need to start from the end */
        for (i = data->rdh.nCount-1; i >= 0; i--)
            cgrect[i] = cgrect_from_rect(rect[i]);
    }
    else
    {
        for (i = 0; i < data->rdh.nCount; i++)
            cgrect[i] = cgrect_from_rect(rect[i]);
    }
    return data;
}


/***********************************************************************
 *              sync_window_position
 *
 * Synchronize the Mac window position with the Windows one
 */
static void sync_window_position(struct macdrv_win_data *data, UINT swp_flags, const struct window_rects *old_rects)
{
    CGRect frame = cgrect_from_rect(data->rects.visible);

    if (data->cocoa_window)
    {
        if (data->minimized) return;

        constrain_window_frame(&frame.origin, &frame.size);
        if (frame.size.width < 1 || frame.size.height < 1)
            frame.size.width = frame.size.height = 1;

        macdrv_set_cocoa_window_frame(data->cocoa_window, &frame);
    }

    if (old_rects &&
        (IsRectEmpty(&old_rects->window) != IsRectEmpty(&data->rects.window) ||
         old_rects->window.left - old_rects->visible.left != data->rects.window.left - data->rects.visible.left ||
         old_rects->window.top - old_rects->visible.top != data->rects.window.top - data->rects.visible.top))
        sync_window_region(data, (HRGN)1);

    TRACE("win %p/%p whole_rect %s frame %s\n", data->hwnd, data->cocoa_window,
          wine_dbgstr_rect(&data->rects.visible), wine_dbgstr_cgrect(frame));

    if (data->cocoa_window && data->on_screen && (!(swp_flags & SWP_NOZORDER) || (swp_flags & SWP_SHOWWINDOW)))
        show_window(data);
}


/**********************************************************************
 *              activate_on_following_focus
 */
void activate_on_following_focus(void)
{
    activate_on_focus_time = NtGetTickCount();
    if (!activate_on_focus_time) activate_on_focus_time = 1;
}


/***********************************************************************
 *              set_app_icon
 */
static void set_app_icon(void)
{
    CFArrayRef images = create_app_icon_images();
    if (images)
    {
        macdrv_set_application_icon(images);
        CFRelease(images);
    }
}


/**********************************************************************
 *		        set_capture_window_for_move
 */
static BOOL set_capture_window_for_move(HWND hwnd)
{
    HWND previous = 0;
    BOOL ret;

    SERVER_START_REQ(set_capture_window)
    {
        req->handle = wine_server_user_handle(hwnd);
        req->flags  = CAPTURE_MOVESIZE;
        if ((ret = !wine_server_call_err(req)))
        {
            previous = wine_server_ptr_handle(reply->previous);
            hwnd = wine_server_ptr_handle(reply->full_handle);
        }
    }
    SERVER_END_REQ;

    if (ret)
    {
        macdrv_SetCapture(NtUserGetAncestor(hwnd, GA_ROOT), GUI_INMOVESIZE, NtUserGetAncestor(previous, GA_ROOT));

        if (previous && previous != hwnd)
            send_message(previous, WM_CAPTURECHANGED, 0, (LPARAM)hwnd);
    }
    return ret;
}


static HMONITOR monitor_from_point(POINT pt, UINT flags)
{
    RECT rect;

    SetRect(&rect, pt.x, pt.y, pt.x + 1, pt.y + 1);
    return NtUserMonitorFromRect(&rect, flags);
}


/***********************************************************************
 *              move_window
 *
 * Based on user32's WINPOS_SysCommandSizeMove() specialized just for
 * moving top-level windows and enforcing Mac-style constraints like
 * keeping the top of the window within the work area.
 */
static LRESULT move_window(HWND hwnd, WPARAM wparam)
{
    UINT dpi = NtUserGetWinMonitorDpi(hwnd, MDT_DEFAULT);
    MSG msg;
    RECT origRect, movedRect, desktopRect;
    int hittest = (int)(wparam & 0x0f);
    POINT capturePoint;
    LONG style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    BOOL moved = FALSE;
    DWORD dwPoint = NtUserGetMessagePos();
    INT captionHeight;
    HMONITOR mon = 0;
    MONITORINFO info;

    if ((style & (WS_MINIMIZE | WS_MAXIMIZE)) || !IsWindowVisible(hwnd)) return -1;
    if (hittest && hittest != HTCAPTION) return -1;

    capturePoint.x = (short)LOWORD(dwPoint);
    capturePoint.y = (short)HIWORD(dwPoint);
    NtUserClipCursor(NULL);

    TRACE("hwnd %p hittest %d, pos %d,%d\n", hwnd, hittest, capturePoint.x, capturePoint.y);

    origRect.left = origRect.right = origRect.top = origRect.bottom = 0;
    if (NtUserAdjustWindowRect(&origRect, style, FALSE, NtUserGetWindowLongW(hwnd, GWL_EXSTYLE), dpi))
        captionHeight = -origRect.top;
    else
        captionHeight = 0;

    NtUserGetWindowRect(hwnd, &origRect, NtUserGetWinMonitorDpi(hwnd, MDT_DEFAULT));
    movedRect = origRect;

    if (!hittest)
    {
        /* Move pointer to the center of the caption */
        RECT rect = origRect;

        /* Note: to be exactly centered we should take the different types
         * of border into account, but it shouldn't make more than a few pixels
         * of difference so let's not bother with that */
        rect.top += NtUserGetSystemMetrics(SM_CYBORDER);
        if (style & WS_SYSMENU)
            rect.left += NtUserGetSystemMetrics(SM_CXSIZE) + 1;
        if (style & WS_MINIMIZEBOX)
            rect.right -= NtUserGetSystemMetrics(SM_CXSIZE) + 1;
        if (style & WS_MAXIMIZEBOX)
            rect.right -= NtUserGetSystemMetrics(SM_CXSIZE) + 1;
        capturePoint.x = (rect.right + rect.left) / 2;
        capturePoint.y = rect.top + NtUserGetSystemMetrics(SM_CYSIZE)/2;

        NtUserSetCursorPos(capturePoint.x, capturePoint.y);
        send_message(hwnd, WM_SETCURSOR, (WPARAM)hwnd, MAKELONG(HTCAPTION, WM_MOUSEMOVE));
    }

    desktopRect = rect_from_cgrect(macdrv_get_desktop_rect());
    mon = monitor_from_point(capturePoint, MONITOR_DEFAULTTONEAREST);
    info.cbSize = sizeof(info);
    if (mon && !NtUserGetMonitorInfo(mon, &info))
        mon = 0;

    /* repaint the window before moving it around */
    NtUserRedrawWindow(hwnd, NULL, 0, RDW_UPDATENOW | RDW_ALLCHILDREN);

    send_message(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    set_capture_window_for_move(hwnd);

    while(1)
    {
        POINT pt;
        int dx = 0, dy = 0;
        HMONITOR newmon;

        if (!NtUserGetMessage(&msg, 0, 0, 0)) break;
        if (NtUserCallMsgFilter(&msg, MSGF_SIZE)) continue;

        /* Exit on button-up, Return, or Esc */
        if (msg.message == WM_LBUTTONUP ||
            (msg.message == WM_KEYDOWN && (msg.wParam == VK_RETURN || msg.wParam == VK_ESCAPE)))
            break;

        if (msg.message != WM_KEYDOWN && msg.message != WM_MOUSEMOVE)
        {
            NtUserTranslateMessage(&msg, 0);
            NtUserDispatchMessage(&msg);
            continue;  /* We are not interested in other messages */
        }

        pt = msg.pt;

        if (msg.message == WM_KEYDOWN) switch(msg.wParam)
        {
        case VK_UP:    pt.y -= 8; break;
        case VK_DOWN:  pt.y += 8; break;
        case VK_LEFT:  pt.x -= 8; break;
        case VK_RIGHT: pt.x += 8; break;
        }

        pt.x = max(pt.x, desktopRect.left);
        pt.x = min(pt.x, desktopRect.right - 1);
        pt.y = max(pt.y, desktopRect.top);
        pt.y = min(pt.y, desktopRect.bottom - 1);

        if ((newmon = monitor_from_point(pt, MONITOR_DEFAULTTONULL)) && newmon != mon)
        {
            if (NtUserGetMonitorInfo(newmon, &info))
                mon = newmon;
            else
                mon = 0;
        }

        if (mon)
        {
            /* wineserver clips the cursor position to the virtual desktop rect but,
               if the display configuration is non-rectangular, that could still
               leave the logical cursor position outside of any display.  The window
               could keep moving as you push the cursor against a display edge, even
               though the visible cursor doesn't keep moving. The following keeps
               the window movement in sync with the visible cursor. */
            pt.x = max(pt.x, info.rcMonitor.left);
            pt.x = min(pt.x, info.rcMonitor.right - 1);
            pt.y = max(pt.y, info.rcMonitor.top);
            pt.y = min(pt.y, info.rcMonitor.bottom - 1);

            /* Assuming that dx will be calculated below as pt.x - capturePoint.x,
               dy will be pt.y - capturePoint.y, and movedRect will be offset by those,
               we want to enforce these constraints:
                    movedRect.left + dx < info.rcWork.right
                    movedRect.right + dx > info.rcWork.left
                    movedRect.top + captionHeight + dy < info.rcWork.bottom
                    movedRect.bottom + dy > info.rcWork.top
                    movedRect.top + dy >= info.rcWork.top
               The first four keep at least one edge barely in the work area.
               The last keeps the top (i.e. the title bar) in the work area.
               The fourth is redundant with the last, so can be ignored.

               Substituting for dx and dy and rearranging gives us...
             */
            pt.x = min(pt.x, info.rcWork.right - 1 + capturePoint.x - movedRect.left);
            pt.x = max(pt.x, info.rcWork.left + 1 + capturePoint.x - movedRect.right);
            pt.y = min(pt.y, info.rcWork.bottom - 1 + capturePoint.y - movedRect.top - captionHeight);
            pt.y = max(pt.y, info.rcWork.top + capturePoint.y - movedRect.top);
        }

        dx = pt.x - capturePoint.x;
        dy = pt.y - capturePoint.y;

        if (dx || dy)
        {
            moved = TRUE;

            if (msg.message == WM_KEYDOWN) NtUserSetCursorPos(pt.x, pt.y);
            else
            {
                OffsetRect(&movedRect, dx, dy);
                capturePoint = pt;

                send_message(hwnd, WM_MOVING, 0, (LPARAM)&movedRect);
                set_window_pos(hwnd, 0, movedRect.left, movedRect.top, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
            }
        }
    }

    set_capture_window_for_move(0);

    send_message(hwnd, WM_EXITSIZEMOVE, 0, 0);
    send_message(hwnd, WM_SETVISIBLE, TRUE, 0L);

    /* if the move is canceled, restore the previous position */
    if (moved && msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE)
    {
        set_window_pos(hwnd, 0, origRect.left, origRect.top, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
    }

    return 0;
}


/***********************************************************************
 *              perform_inactive_window_command
 */
static void perform_inactive_window_command(HWND hwnd, WORD command, WORD hittest)
{
    LRESULT ma;

    TRACE("win %p command 0x%04x hittest 0x%04x\n", hwnd, command, hittest);

    ma = send_message(hwnd, WM_MOUSEACTIVATE, (WPARAM)NtUserGetAncestor(hwnd, GA_ROOT),
                      MAKELPARAM(hittest, WM_NCLBUTTONDOWN));
    switch (ma)
    {
        case MA_NOACTIVATEANDEAT:
        case MA_ACTIVATEANDEAT:
            TRACE("not changing win %p mouse-activate result %ld\n", hwnd, ma);
            return;
        case MA_NOACTIVATE:
            break;
        case MA_ACTIVATE:
        case 0:
            NtUserSetActiveWindow(hwnd);
            break;
        default:
            WARN("unknown WM_MOUSEACTIVATE code %ld\n", ma);
            break;
    }

    TRACE("changing win %p\n", hwnd);
    NtUserPostMessage(hwnd, WM_SYSCOMMAND, command, 0);
}


/***********************************************************************
 *              perform_window_command
 */
static void perform_window_command(HWND hwnd, unsigned int style_any, unsigned int style_none, WORD command, WORD hittest)
{
    unsigned int style;

    TRACE("win %p style_any 0x%08x style_none 0x%08x command 0x%04x hittest 0x%04x\n",
          hwnd, style_any, style_none, command, hittest);

    style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    if ((style_any && !(style & style_any)) || (style & (WS_DISABLED | style_none)))
    {
        TRACE("not changing win %p style 0x%08x\n", hwnd, style);
        return;
    }

    if (get_active_window(NtUserGetWindowThread(hwnd, NULL)) != hwnd)
    {
        NtUserPostMessage(hwnd, WM_MACDRV_INACTIVE_WINDOW_COMMAND, command, hittest);
        return;
    }

    TRACE("changing win %p\n", hwnd);
    NtUserPostMessage(hwnd, WM_SYSCOMMAND, command, 0);
}

static void macdrv_client_surface_destroy(struct client_surface *client)
{
    struct macdrv_client_surface *surface = impl_from_client_surface(client);

    TRACE("%s\n", debugstr_client_surface(client));

    if (surface->metal_swapchain) macdrv_destroy_swapchain(surface->metal_swapchain);
}

static void update_remote_layers(HWND hwnd);

/* client surfaces of windows of other processes whose views show in a
 * toplevel of this process (show_foreign_client_view), guarded by the
 * window data lock */
static struct list foreign_client_surfaces = LIST_INIT(foreign_client_surfaces);

static void macdrv_client_surface_detach(struct client_surface *client)
{
    struct macdrv_client_surface *surface = impl_from_client_surface(client);

    TRACE("%s\n", debugstr_client_surface(client));

    pthread_mutex_lock(&win_data_mutex);
    if (surface->foreign_shown)
    {
        list_remove(&surface->foreign_entry);
        surface->foreign_shown = false;
    }
    pthread_mutex_unlock(&win_data_mutex);

    if (surface->cocoa_view)
    {
        struct macdrv_win_data *data;
        bool toplevel_view = false;

        if ((data = get_win_data(client->hwnd)))
        {
            if (data->client_view == surface->cocoa_view)
            {
                data->client_view = NULL;
                data->client_surface = NULL;
                toplevel_view = !!data->cocoa_window;
            }
            release_win_data(data);
        }

        /* the surface is going away; WineMetalLayer and mtld3d read it from the view */
        macdrv_set_view_d3dmetal_client_surface(surface->cocoa_view, NULL);
        macdrv_dispose_view(surface->cocoa_view);

        /* the views of the remote layers of the toplevel's child windows were in it */
        if (toplevel_view) update_remote_layers(client->hwnd);
    }
}

/* A layer that another process renders into a child window of this process
 * (macdrv_create_offscreen_swapchain), hosted in a view of the toplevel's
 * Cocoa window, since a child window has none. */
struct remote_layer
{
    unsigned int     context_id;
    WineContentView *view;
};

/* windows with remote layers, guarded by the window data lock */
static unsigned int remote_layer_window_count;

static void hand_on_remote_layers(HWND hwnd);

/* The lowest view of a child window among the client views of its
 * toplevel: the view of its first remote layer, which goes below the others
 * and below its client view (place_remote_layers), or its client view. The
 * caller holds the window data. */
static WineContentView *get_lowest_client_view(const struct macdrv_win_data *data)
{
    return data->remote_layer_count ? data->remote_layers[0].view : data->client_view;
}

struct client_view_list
{
    HWND         hwnd;
    unsigned int count;
    struct
    {
        HWND             hwnd;
        WineContentView *view;
    } *entries;
};

static void collect_client_view(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct client_view_list *list = context;
    WineContentView *view = get_lowest_client_view(data);

    /* skip toplevels, the only windows with a Cocoa window */
    if (!view || data->cocoa_window || data->hwnd == list->hwnd) return;
    list->entries[list->count].hwnd = data->hwnd;
    list->entries[list->count].view = view;
    list->count++;
}

/* Fill chain with hwnd and its ancestors, ending with its toplevel. */
static unsigned int get_window_ancestors(HWND hwnd, HWND *chain, unsigned int size)
{
    HWND desktop = NtUserGetDesktopWindow();
    unsigned int count = 0;

    while (hwnd && hwnd != desktop)
    {
        if (count == size) return 0;
        chain[count++] = hwnd;
        hwnd = NtUserGetAncestor(hwnd, GA_PARENT);
    }
    return count;
}

/* Whether a window and all its ancestors up to its toplevel are visible. */
static BOOL is_chain_visible(const HWND *chain, unsigned int count)
{
    while (count--)
        if (!(NtUserGetWindowLongW(chain[count], GWL_STYLE) & WS_VISIBLE)) return FALSE;
    return TRUE;
}

/* The descendants of a toplevel in z-order, each window followed by its own
 * descendants, so siblings keep their order. One list serves all the
 * comparisons of an update. Not lists of a window and the siblings below
 * it: the server never finishes listing the siblings of a child that
 * destroy_window has unlinked, and win32u updates the toplevel's window
 * state, which compares windows, after unlinking a child it destroys. An
 * unlinked window is in no list, so it is above no sibling. */
struct window_order
{
    HWND  buffer[64];
    HWND *list;
    ULONG count;
};

static void get_window_order(HWND toplevel, struct window_order *order)
{
    ULONG size = ARRAY_SIZE(order->buffer);
    NTSTATUS status;

    order->list = order->buffer;
    order->count = 0;
    while ((status = NtUserBuildHwndList(0, toplevel, TRUE, FALSE, 0, size, order->list, &size)) ==
           STATUS_BUFFER_TOO_SMALL)
    {
        if (order->list != order->buffer) free(order->list);
        if (!(order->list = malloc(size * sizeof(*order->list))))
        {
            order->list = order->buffer;
            return;
        }
    }
    if (!status) order->count = size - 1; /* without the HWND_BOTTOM at the end */
    TRACE("%p: %u windows\n", toplevel, (unsigned int)order->count);
}

static void free_window_order(struct window_order *order)
{
    if (order->list != order->buffer) free(order->list);
}

/* Whether hwnd is above its sibling. */
static BOOL is_sibling_above(const struct window_order *order, HWND hwnd, HWND sibling)
{
    BOOL found = FALSE;
    ULONG i;

    for (i = 0; i < order->count; i++)
    {
        if (order->list[i] == hwnd) found = TRUE;
        else if (order->list[i] == sibling) return found;
    }
    return FALSE;
}

/* Whether a window is above another of the same toplevel, given the ancestor
 * chains of both: a child is above its ancestors, and windows with different
 * parents are ordered as their ancestors are where the chains diverge. */
static BOOL is_window_above(const struct window_order *order, const HWND *chain, unsigned int count,
                            const HWND *other, unsigned int other_count)
{
    while (count > 1 && other_count > 1 && chain[count - 2] == other[other_count - 2])
    {
        count--;
        other_count--;
    }
    if (count == 1) return FALSE;
    if (other_count == 1) return TRUE;
    return is_sibling_above(order, chain[count - 2], other[other_count - 2]);
}

/* Get the window data of hwnd, if d3dmetal is not set or surface is still
 * one of its client surfaces created through macdrv_functions. For a
 * surface of a window of another process, which has no window data here,
 * get the data of its toplevel, whose Cocoa window shows the view. */
static struct macdrv_win_data *get_surface_win_data(HWND hwnd, struct macdrv_client_surface *surface, bool d3dmetal)
{
    struct macdrv_win_data *data;

    if (!d3dmetal && surface->foreign) return get_win_data(surface->client.toplevel);
    if (!(data = get_win_data(hwnd))) return NULL;
    if (!d3dmetal || (data->d3dmetal_client_surfaces &&
                      CFArrayContainsValue(data->d3dmetal_client_surfaces,
                                           CFRangeMake(0, CFArrayGetCount(data->d3dmetal_client_surfaces)),
                                           &surface->client)))
        return data;
    release_win_data(data);
    return NULL;
}

/***********************************************************************
 *              update_client_view_hidden
 *
 * The client view of a child window is a subview of a view of its
 * toplevel, not of its parent, so hiding the window or an ancestor hides
 * nothing in Cocoa. Hide the view itself while the window or an ancestor
 * below the toplevel is hidden. The toplevel's own WS_VISIBLE does not
 * count: its Cocoa window holds the views, and WM_SETREDRAW clears the
 * style without hiding that window. With d3dmetal set, surface is one of
 * the surfaces of hwnd created through macdrv_functions, without a
 * reference, and is only used while the window data still holds it. The
 * window data lock must not be held.
 */
static void update_client_view_hidden(HWND hwnd, struct macdrv_client_surface *surface, bool d3dmetal)
{
    struct macdrv_win_data *data;
    unsigned int count, serial;
    HWND chain[32];
    bool hidden;

    /* checks can finish out of order: only the one that started last sets the state */
    if (!(data = get_surface_win_data(hwnd, surface, d3dmetal))) return;
    serial = ++surface->hidden_serial;
    release_win_data(data);

    /* a chain too deep to follow counts as visible */
    count = get_window_ancestors(hwnd, chain, ARRAY_SIZE(chain));
    hidden = count > 1 && !is_chain_visible(chain, count - 1);

    if (!(data = get_surface_win_data(hwnd, surface, d3dmetal))) return;
    /* DXMT updates its surface for every frame, so only a change goes to Cocoa */
    if (surface->hidden_serial == serial && surface->hidden != hidden)
    {
        TRACE("%s: %s client view %p\n", debugstr_client_surface(&surface->client), hidden ? "hiding" : "showing",
              surface->cocoa_view);
        surface->hidden = hidden;
        if (surface->foreign ? surface->foreign_shown : data->client_view == surface->cocoa_view)
            macdrv_set_view_hidden(surface->cocoa_view, hidden);
    }
    release_win_data(data);
}

/* client surfaces created through macdrv_functions, guarded by the window data lock */
static unsigned int d3dmetal_surface_count;

/* whether the process ever created a Vulkan surface or presented with an
 * OpenGL context of its own, guarded by the window data lock */
bool has_win32u_client_surface;

struct d3dmetal_surface_list
{
    unsigned int count;
    struct
    {
        HWND                          hwnd;
        struct macdrv_client_surface *surface;
    } *entries;
};

/* Count the client surfaces created through macdrv_functions, or list
 * each with its window if entries is set. */
static void collect_d3dmetal_surfaces(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct d3dmetal_surface_list *list = context;
    CFIndex i, count;

    if (!data->d3dmetal_client_surfaces) return;
    count = CFArrayGetCount(data->d3dmetal_client_surfaces);
    for (i = 0; i < count; i++)
    {
        struct client_surface *client = (struct client_surface *)CFArrayGetValueAtIndex(data->d3dmetal_client_surfaces, i);

        if (list->entries)
        {
            list->entries[list->count].hwnd = data->hwnd;
            list->entries[list->count].surface = impl_from_client_surface(client);
        }
        list->count++;
    }
}

/* List the client surfaces created through macdrv_functions with their
 * windows, without references. The window data lock must not be held. */
static bool get_d3dmetal_surfaces(struct d3dmetal_surface_list *list)
{
    pthread_mutex_lock(&win_data_mutex);
    if (d3dmetal_surface_count && win_datas) CFDictionaryApplyFunction(win_datas, collect_d3dmetal_surfaces, list);
    if (list->count && (list->entries = malloc(list->count * sizeof(*list->entries))))
    {
        list->count = 0;
        CFDictionaryApplyFunction(win_datas, collect_d3dmetal_surfaces, list);
    }
    pthread_mutex_unlock(&win_data_mutex);
    return list->entries != NULL;
}

/***********************************************************************
 *              update_d3dmetal_client_views
 *
 * win32u updates the client surfaces created through macdrv_functions
 * only when they present, and a consumer may stop presenting while its
 * window is hidden. Hide or show the client views of those surfaces of
 * the toplevel of hwnd, which was hidden or shown or had its WS_VISIBLE
 * style changed. The window data lock must not be held.
 */
static void update_d3dmetal_client_views(HWND hwnd)
{
    struct d3dmetal_surface_list list = {0};
    HWND toplevel;
    unsigned int i;

    if (!(toplevel = NtUserGetAncestor(hwnd, GA_ROOT))) return;
    if (!get_d3dmetal_surfaces(&list)) return;

    /* Take no reference: releasing one could free the surface here, which
     * takes win32u's surface lock and disposes of the view on the main
     * thread. update_client_view_hidden checks that the surface is still
     * there instead. */
    for (i = 0; i < list.count; i++)
    {
        if (NtUserGetAncestor(list.entries[i].hwnd, GA_ROOT) != toplevel) continue;
        update_client_view_hidden(list.entries[i].hwnd, list.entries[i].surface, true);
    }
    free(list.entries);
}

/***********************************************************************
 *              reattach_d3dmetal_client_views
 *
 * A window that becomes a child loses its Cocoa window and the client
 * views in it, and one that moves to another toplevel keeps its client
 * views in the old one. win32u updates the client surfaces created
 * through macdrv_functions only when they present, and DXMT gets no
 * drawables for a view outside a window, so update those surfaces of hwnd,
 * and of its descendants if descendants is set, now, which is not a
 * present. The window data that holds the surfaces of a window only goes
 * away on the window's thread, so this thread updates the surfaces of its
 * own windows without a reference, and posts WM_MACDRV_REATTACH_CLIENT_VIEWS
 * to the thread of any other window to update that window's. The window
 * data lock must not be held.
 */
static void reattach_d3dmetal_client_views(HWND hwnd, bool descendants)
{
    struct d3dmetal_surface_list list = {0};
    DWORD thread = GetCurrentThreadId();
    unsigned int i, j, count;
    HWND window, posted = NULL, chain[32];

    if (!get_d3dmetal_surfaces(&list)) return;
    for (i = 0; i < list.count; i++)
    {
        if ((window = list.entries[i].hwnd) != hwnd)
        {
            if (!descendants) continue;
            count = get_window_ancestors(window, chain, ARRAY_SIZE(chain));
            for (j = 0; j < count; j++) if (chain[j] == hwnd) break;
            if (j == count) continue;
        }
        if (NtUserGetWindowThread(window, NULL) == thread)
            client_surface_update(&list.entries[i].surface->client);
        else if (window != posted)
        {
            /* the surfaces of a window are listed one after the other */
            NtUserPostMessage(window, WM_MACDRV_REATTACH_CLIENT_VIEWS, 0, 0);
            posted = window;
        }
    }
    free(list.entries);
}

/***********************************************************************
 *              find_client_view_above
 *
 * Find the view that the client view of a child window goes directly
 * below: the lowest view (get_lowest_client_view) of the lowest visible
 * window of the same toplevel that is above the window. The window data
 * lock must not be held.
 */
static WineContentView *find_client_view_above(HWND hwnd, HWND toplevel, HWND *above_hwnd)
{
    struct client_view_list list = {.hwnd = hwnd};
    struct window_order order;
    HWND chain[32], other[32], best[32];
    unsigned int i, count, other_count, best_count = 0;
    WineContentView *ret = NULL;

    pthread_mutex_lock(&win_data_mutex);
    if (win_datas && (list.entries = malloc(CFDictionaryGetCount(win_datas) * sizeof(*list.entries))))
        CFDictionaryApplyFunction(win_datas, collect_client_view, &list);
    pthread_mutex_unlock(&win_data_mutex);

    if (list.count && (count = get_window_ancestors(hwnd, chain, ARRAY_SIZE(chain))) &&
        chain[count - 1] == toplevel)
    {
        get_window_order(toplevel, &order);
        for (i = 0; i < list.count; i++)
        {
            if (!(other_count = get_window_ancestors(list.entries[i].hwnd, other, ARRAY_SIZE(other)))) continue;
            if (other[other_count - 1] != toplevel) continue;
            /* WM_SETREDRAW clears the toplevel's WS_VISIBLE without hiding its Cocoa window */
            if (!is_chain_visible(other, other_count - 1)) continue;
            if (is_window_above(&order, chain, count, other, other_count)) continue;
            if (ret && is_window_above(&order, other, other_count, best, best_count)) continue;

            memcpy(best, other, other_count * sizeof(*other));
            best_count = other_count;
            *above_hwnd = list.entries[i].hwnd;
            ret = list.entries[i].view;
        }
        free_window_order(&order);
    }

    free(list.entries);
    return ret;
}

/* one bit each in client_overlay.pending */
#define MAX_CLIENT_OVERLAY_RECTS 32

static struct macdrv_client_surface *get_d3dmetal_client_view_surface(const struct macdrv_win_data *data);
static bool is_d3dmetal_client_view_presenting(struct macdrv_win_data *data);

struct overlay_window
{
    HWND         chain[32];         /* the window and its ancestors */
    unsigned int count;
    DWORD        style;
    RECT         rect;              /* window rect in the toplevel's content view, clipped by the ancestors */
    POINT        origin;            /* top left of the window rect there, not clipped */
    RECT         view_rect;         /* frame of the client view, if the window has one */
    HRGN         region;            /* window region there, if the window has one */
    bool         client_view;
    bool         presenting;        /* the client view shows frames of DXMT, mtld3d, Vulkan or the program's OpenGL */
};

struct overlay_window_list
{
    unsigned int           count;
    struct overlay_window *windows;
};

static void collect_overlay_window(const void *key, const void *value, void *context)
{
    struct macdrv_win_data *data = (struct macdrv_win_data *)value;
    struct overlay_window_list *list = context;
    struct overlay_window *window = &list->windows[list->count++];

    window->chain[0] = data->hwnd;
    window->client_view = !!data->client_view;
    /* the last frame of Vulkan or OpenGL shows until a flush hides the view, also without a swapchain or context */
    window->presenting = is_d3dmetal_client_view_presenting(data) ||
                         (data->client_view && (data->client_surface->vulkan || data->client_surface->opengl) &&
                          data->client_surface->presented);
    if (window->presenting) window->view_rect = data->client_surface->view_rect;
}

/* Get the window rect and the client rect of a window in its toplevel's
 * content view, the space of the client view frames, clipped by the client
 * rects of its ancestors, and the top left of its window rect there. The
 * caller holds the window data lock. */
static bool get_content_view_rects(const HWND *chain, unsigned int count, RECT *window, RECT *client,
                                   POINT *origin)
{
    const struct macdrv_win_data *data;
    unsigned int i;

    if (!(data = CFDictionaryGetValue(win_datas, chain[0]))) return false;
    *window = data->rects.window;
    *client = data->rects.client;
    origin->x = window->left;
    origin->y = window->top;
    for (i = 1; i < count; i++)
    {
        if (!(data = CFDictionaryGetValue(win_datas, chain[i]))) return false;
        OffsetRect(window, data->rects.client.left, data->rects.client.top);
        OffsetRect(client, data->rects.client.left, data->rects.client.top);
        origin->x += data->rects.client.left;
        origin->y += data->rects.client.top;
        intersect_rect(window, window, &data->rects.client);
        intersect_rect(client, client, &data->rects.client);
    }
    OffsetRect(window, -data->rects.visible.left, -data->rects.visible.top);
    OffsetRect(client, -data->rects.visible.left, -data->rects.visible.top);
    origin->x -= data->rects.visible.left;
    origin->y -= data->rects.visible.top;
    return true;
}

/* Get the window region of a window, if it has one, in its toplevel's
 * content view. The window data lock must not be held. */
static HRGN get_content_view_region(const struct overlay_window *window)
{
    HWND hwnd = window->chain[0];
    HRGN hrgn = NtGdiCreateRectRgn(0, 0, 0, 0), ret = 0;
    float scale = (float)NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI) / NtUserGetDpiForWindow(hwnd);
    XFORM xform = {scale, 0, 0, scale, window->origin.x, window->origin.y};
    RGNDATA *data;
    DWORD size;

    /* the region is relative to the window rect, at the window's DPI */
    if (NtUserGetWindowRgnEx(hwnd, hrgn, 0) != ERROR && (size = NtGdiGetRegionData(hrgn, 0, NULL)) &&
        (data = malloc(size)))
    {
        if (NtGdiGetRegionData(hrgn, size, data)) ret = NtGdiExtCreateRegion(&xform, size, data);
        free(data);
    }
    NtGdiDeleteObjectApp(hrgn);
    return ret;
}

static struct overlay_window *find_overlay_window(struct overlay_window *windows, unsigned int count, HWND hwnd)
{
    unsigned int i;

    for (i = 0; i < count; i++)
        if (windows[i].count && windows[i].chain[0] == hwnd) return &windows[i];
    return NULL;
}

/* Pass the rects of the client overlay that no flush waits for to the Cocoa
 * window. The caller holds the window data. */
static void show_client_overlay(struct macdrv_win_data *data)
{
    struct client_overlay *overlay = &data->client_overlay;
    CGRect shown[MAX_CLIENT_OVERLAY_RECTS];
    unsigned int i, count = 0;

    for (i = 0; i < overlay->count; i++)
        if (!(overlay->pending & (1u << i))) shown[count++] = overlay->rects[i];
    macdrv_window_set_client_overlay(data->cocoa_window, shown, count);
}

/* Set the rects of the client overlay of a toplevel. A rect that lies
 * inside one that shows already shows at once. Any other waits for a flush
 * to paint it if it meets the area of a window that may not have painted
 * its new place yet, or a rect that still waits, so a child window that
 * was just shown does not show unpainted. A child that does not paint
 * after it is shown or moved keeps its rects waiting until a flush paints
 * into them. The caller holds the window data. */
static void set_client_overlay(struct macdrv_win_data *data, const CGRect *rects, unsigned int count)
{
    struct client_overlay *overlay = &data->client_overlay;
    CGRect *copy = NULL;
    unsigned int i, j, pending = 0;
    bool shown;

    if (count == overlay->count && (!count || !memcmp(rects, overlay->rects, count * sizeof(*rects))))
        return;
    if (count && !(copy = malloc(count * sizeof(*copy)))) return;

    for (i = 0; i < count; i++)
    {
        copy[i] = rects[i];
        for (j = 0, shown = false; j < overlay->count && !shown; j++)
            shown = !(overlay->pending & (1u << j)) && CGRectContainsRect(overlay->rects[j], rects[i]);
        if (shown) continue;
        if (CGRectIntersectsRect(rects[i], overlay->unpainted)) pending |= 1u << i;
        for (j = 0; j < overlay->count; j++)
            if ((overlay->pending & (1u << j)) && CGRectIntersectsRect(overlay->rects[j], rects[i]))
                pending |= 1u << i;
    }

    TRACE("%p: %u rects, pending %#x\n", data->hwnd, count, pending);
    for (i = 0; i < count; i++) TRACE("    %s\n", wine_dbgstr_cgrect(rects[i]));
    free(overlay->rects);
    overlay->rects = copy;
    overlay->count = count;
    overlay->pending = pending;
    show_client_overlay(data);
}

/* The window order of the toplevel, listed on its first use: a toplevel with
 * one presenting client view and no other child windows compares no
 * windows on its moves and makes no server call for them. */
static const struct window_order *use_window_order(struct window_order *order, HWND toplevel)
{
    if (!order->list) get_window_order(toplevel, order);
    return order;
}

/***********************************************************************
 *              update_client_overlay
 *
 * Child windows without a client view of their own draw into the window
 * surface of their toplevel, which shows below every client view. On
 * Windows, the presents of a window with WS_CLIPCHILDREN leave out its
 * children, and those of a window with WS_CLIPSIBLINGS leave out its
 * siblings above it, and so do those of its descendants, as the server
 * clips visible regions: not for windows with WS_EX_TRANSPARENT, and only
 * within window regions. Find those parts of the client views of DXMT, mtld3d,
 * Vulkan and OpenGL, less any client view above them, for the window surface
 * to show there above the client views. Do it for the toplevel of hwnd, which may
 * not have painted its new place yet if unpainted is set. The window data
 * lock must not be held.
 */
static void update_client_overlay(HWND hwnd, bool unpainted)
{
    struct overlay_window_list list = {0};
    struct window_order order = {.list = NULL};
    struct overlay_window *window, *view, *other, *ancestor;
    unsigned int i, j, k, count, serial, rect_count = 0;
    struct macdrv_win_data *data;
    HRGN region, part, rgn;
    RGNDATA *region_data;
    const CGRect *rects = NULL;
    bool surfaces, presenting = false;
    HWND toplevel, chain[32];
    unsigned int chain_count = 0;

    pthread_mutex_lock(&win_data_mutex);
    surfaces = d3dmetal_surface_count || has_win32u_client_surface;
    pthread_mutex_unlock(&win_data_mutex);
    if (!surfaces || !(toplevel = NtUserGetAncestor(hwnd, GA_ROOT))) return;

    if (unpainted && (chain_count = get_window_ancestors(hwnd, chain, ARRAY_SIZE(chain))) &&
        (chain[chain_count - 1] != toplevel || !is_chain_visible(chain, chain_count)))
        chain_count = 0;

    if (!(data = get_win_data(toplevel))) return;
    /* updates can finish out of order: only the one that started last sets the rects */
    serial = ++data->client_overlay.serial;
    if (data->cocoa_window && (list.windows = malloc(CFDictionaryGetCount(win_datas) * sizeof(*list.windows))))
        CFDictionaryApplyFunction(win_datas, collect_overlay_window, &list);
    for (i = 0; i < list.count; i++) presenting |= list.windows[i].presenting;
    if (!presenting && !data->client_overlay.count)
    {
        /* no rects to set, so none to hold back for the earlier updates */
        data->client_overlay.unpainted = CGRectZero;
        list.count = 0;
    }
    /* Keep the place of the window for the update that sets the rects, which
     * may be another one, from the same moment as the serial. */
    if (list.count && chain_count)
    {
        RECT rect, client;
        POINT origin;

        if (get_content_view_rects(chain, chain_count, &rect, &client, &origin) && !IsRectEmpty(&rect))
        {
            CGRect moved = cgrect_from_rect(rect), *area = &data->client_overlay.unpainted;
            *area = CGRectIsEmpty(*area) ? moved : CGRectUnion(*area, moved);
        }
    }
    release_win_data(data);
    if (!list.count)
    {
        free(list.windows);
        return;
    }

    /* keep the visible windows of the toplevel */
    for (i = count = 0; i < list.count; i++)
    {
        window = &list.windows[count];
        *window = list.windows[i];
        if (!(window->count = get_window_ancestors(window->chain[0], window->chain, ARRAY_SIZE(window->chain))))
            continue;
        if (window->chain[window->count - 1] != toplevel || !is_chain_visible(window->chain, window->count))
            continue;
        window->style = NtUserGetWindowLongW(window->chain[0], GWL_STYLE);
        count++;
    }

    /* a client view that presents has the frame of its surface */
    pthread_mutex_lock(&win_data_mutex);
    for (i = 0; i < count; i++)
    {
        RECT client;

        window = &list.windows[i];
        if (!get_content_view_rects(window->chain, window->count, &window->rect, &client, &window->origin))
        {
            window->count = 0;
            continue;
        }
        if (!window->presenting) window->view_rect = client;
    }
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < count; i++)
    {
        window = &list.windows[i];
        window->region = window->count > 1 && !window->client_view ? get_content_view_region(window) : 0;
    }

    region = NtGdiCreateRectRgn(0, 0, 0, 0);
    part = NtGdiCreateRectRgn(0, 0, 0, 0);
    rgn = NtGdiCreateRectRgn(0, 0, 0, 0);
    for (i = 0; i < count; i++)
    {
        bool found = false;

        window = &list.windows[i];
        if (window->count < 2 || window->client_view) continue;

        NtGdiSetRectRgn(part, 0, 0, 0, 0);
        for (j = 0; j < count; j++)
        {
            unsigned int depth = window->count, view_depth;
            RECT rect;

            view = &list.windows[j];
            if (!view->count || !view->presenting) continue;

            /* Find the window, or its ancestor, that is a child of the view's
             * window, or a sibling of it or of one of its ancestors. */
            view_depth = view->count;
            while (depth > 1 && view_depth > 1 && window->chain[depth - 2] == view->chain[view_depth - 2])
            {
                depth--;
                view_depth--;
            }
            if (depth == 1) continue; /* the window holds the view */
            if (view_depth == 1)
            {
                if (!(view->style & WS_CLIPCHILDREN)) continue;
            }
            else if (!(NtUserGetWindowLongW(view->chain[view_depth - 2], GWL_STYLE) & WS_CLIPSIBLINGS) ||
                     !is_sibling_above(use_window_order(&order, toplevel), window->chain[depth - 2],
                                       view->chain[view_depth - 2]))
                continue;
            if (NtUserGetWindowLongW(window->chain[depth - 2], GWL_EXSTYLE) & WS_EX_TRANSPARENT) continue;

            if (!intersect_rect(&rect, &window->rect, &view->view_rect)) continue;
            NtGdiSetRectRgn(rgn, rect.left, rect.top, rect.right, rect.bottom);
            /* the window regions of the window and of its ancestors up to there clip it */
            for (k = 0; k <= depth - 2; k++)
                if ((ancestor = find_overlay_window(list.windows, count, window->chain[k])) && ancestor->region)
                    NtGdiCombineRgn(rgn, rgn, ancestor->region, RGN_AND);
            NtGdiCombineRgn(part, part, rgn, RGN_OR);
            found = true;
        }
        if (!found) continue;

        for (j = 0; j < count; j++)
        {
            other = &list.windows[j];
            if (!other->count || !other->client_view || IsRectEmpty(&other->view_rect)) continue;
            if (!is_window_above(use_window_order(&order, toplevel), other->chain, other->count,
                                 window->chain, window->count))
                continue;
            NtGdiSetRectRgn(rgn, other->view_rect.left, other->view_rect.top,
                            other->view_rect.right, other->view_rect.bottom);
            NtGdiCombineRgn(part, part, rgn, RGN_DIFF);
        }
        NtGdiCombineRgn(region, region, part, RGN_OR);
    }
    if (order.list) free_window_order(&order);
    for (i = 0; i < count; i++)
        if (list.windows[i].region) NtGdiDeleteObjectApp(list.windows[i].region);
    free(list.windows);

    if ((region_data = get_region_data(region, 0)))
    {
        rects = (const CGRect *)region_data->Buffer;
        rect_count = region_data->rdh.nCount;
        if (rect_count > MAX_CLIENT_OVERLAY_RECTS)
        {
            static int once;
            if (!once++) WARN("client overlay of %p has %u rects, showing %u\n", toplevel, rect_count,
                              MAX_CLIENT_OVERLAY_RECTS);
            rect_count = MAX_CLIENT_OVERLAY_RECTS;
        }
    }
    NtGdiDeleteObjectApp(rgn);
    NtGdiDeleteObjectApp(part);
    NtGdiDeleteObjectApp(region);

    if ((data = get_win_data(toplevel)))
    {
        if (data->client_overlay.serial != serial)
            TRACE("%p: a later update sets the rects\n", toplevel);
        else if (data->cocoa_window)
        {
            set_client_overlay(data, rects, rect_count);
            data->client_overlay.unpainted = CGRectZero;
        }
        release_win_data(data);
    }
    free(region_data);
}

/***********************************************************************
 *              flush_client_overlay
 *
 * Show the rects of the client overlay that waited for a flush to paint
 * them once one has painted into them. A flush comes for each frame while a
 * child window above a client view that presents repaints, as for
 * an edit control that the game redraws, so this does nothing else. The
 * caller holds the window data.
 */
void flush_client_overlay(struct macdrv_win_data *data, const RECT *dirty)
{
    struct client_overlay *overlay = &data->client_overlay;
    unsigned int i, pending = overlay->pending;
    CGRect rect;

    if (!pending) return;

    rect = cgrect_from_rect(*dirty);
    for (i = 0; i < overlay->count; i++)
        if (CGRectIntersectsRect(rect, overlay->rects[i])) pending &= ~(1u << i);
    if (pending == overlay->pending) return;

    TRACE("%p: painted %s, pending %#x\n", data->hwnd, wine_dbgstr_rect(dirty), pending);
    overlay->pending = pending;
    show_client_overlay(data);
}

struct overlay_toplevels
{
    unsigned int count;
    HWND         hwnds[16];
};

static void collect_overlay_toplevel(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct overlay_toplevels *toplevels = context;

    if (data->client_overlay.count && toplevels->count < ARRAY_SIZE(toplevels->hwnds))
        toplevels->hwnds[toplevels->count++] = data->hwnd;
}

/* Update every client overlay, for a child window that went away without
 * being hidden first, whose toplevel is no longer known. The window data
 * lock must not be held. */
static void update_client_overlays(void)
{
    struct overlay_toplevels toplevels = {0};
    unsigned int i;

    pthread_mutex_lock(&win_data_mutex);
    if ((d3dmetal_surface_count || has_win32u_client_surface) && win_datas)
        CFDictionaryApplyFunction(win_datas, collect_overlay_toplevel, &toplevels);
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < toplevels.count; i++) update_client_overlay(toplevels.hwnds[i], false);
}

static void macdrv_client_surface_update(struct client_surface *client)
{
    struct macdrv_client_surface *surface = impl_from_client_surface(client);
    HWND hwnd = client->hwnd, toplevel = client->toplevel, above_hwnd = NULL;
    WineContentView *above_view = NULL;
    struct macdrv_win_data *data;
    bool moved;

    TRACE("%s\n", debugstr_client_surface(client));

    if (surface->remote) macdrv_set_offscreen_swapchain_bounds(surface->metal_swapchain, cgrect_from_rect(client->monitor_rect));

    /* The client views of a toplevel's child windows share a superview, so
     * order them as their windows are ordered. Raising the view on every
     * update instead swaps the views of child windows that present in turn. */
    if (toplevel != hwnd) above_view = find_client_view_above(hwnd, toplevel, &above_hwnd);
    update_client_view_hidden(hwnd, surface, false);

    if (!(data = get_win_data(toplevel))) return;

    /* The view may have been replaced or detached since it was found. Keep
     * holding the window data until the view is passed on, so it stays alive. */
    if (above_view)
    {
        struct macdrv_win_data *above_data = get_win_data(above_hwnd);

        if (!above_data || get_lowest_client_view(above_data) != above_view)
        {
            TRACE("client view %p of %p is gone\n", above_view, above_hwnd);
            above_view = NULL;
        }
        release_win_data(above_data);
    }

    /* DXMT updates its surface for every frame, so only a view that moves
     * moves the client overlay. */
    moved = surface->presented && !EqualRect(&surface->view_rect, &client->monitor_rect);
    surface->view_rect = client->monitor_rect;

    macdrv_set_view_frame(surface->cocoa_view, cgrect_from_rect(client->monitor_rect));
    macdrv_set_view_superview(surface->cocoa_view, toplevel == hwnd ? NULL : data->client_view, data->cocoa_window,
                              above_view, NULL);
    release_win_data(data);

    if (moved) update_client_overlay(toplevel, false);
}

/* Make the surface's cocoa view the one the window shows. Returns whether it
 * was not already. The caller holds the window data. */
static bool show_client_view(struct macdrv_client_surface *surface, struct macdrv_win_data *data)
{
    if (data->client_view == surface->cocoa_view) return false;
    if (data->client_view) macdrv_set_view_hidden(data->client_view, TRUE);
    macdrv_set_view_hidden(surface->cocoa_view, surface->hidden);
    data->client_view = surface->cocoa_view;
    data->client_surface = surface;
    return true;
}

/***********************************************************************
 *              show_foreign_client_view
 *
 * Show the view of a client surface of a child window of another process
 * in a toplevel of this process at its first present, as show_client_view
 * does for a window of this process. Such a surface is how win32u presents
 * frames that a process renders with Apple's OpenGL into a child window of
 * another process (create_opengl_swapchain), which no view of this process
 * shows otherwise, since this process has no window data for that window.
 * A surface that renders into a layer of create_remote_swapchain, one in a
 * toplevel of another process, or one of a window that is gone, keeps its
 * view hidden. The window data lock must not be held.
 */
static void show_foreign_client_view(struct macdrv_client_surface *surface)
{
    struct macdrv_win_data *data;
    bool shown;

    if (!surface->foreign || surface->remote || !surface->cocoa_view) return;
    if (!(data = get_surface_win_data(surface->client.hwnd, surface, false))) return;
    shown = surface->foreign_shown;
    release_win_data(data);
    /* a renderer can present on after the window went, see hide_gone_foreign_client_views */
    if (shown || !NtUserGetWindowThread(surface->client.hwnd, NULL)) return;

    if (!(data = get_surface_win_data(surface->client.hwnd, surface, false))) return;
    if (!surface->foreign_shown)
    {
        TRACE("%s: showing client view %p of a window of another process\n",
              debugstr_client_surface(&surface->client), surface->cocoa_view);
        surface->foreign_shown = true;
        surface->foreign_toplevel = data->hwnd;
        list_add_tail(&foreign_client_surfaces, &surface->foreign_entry);
        macdrv_set_view_hidden(surface->cocoa_view, surface->hidden);
    }
    release_win_data(data);
}

/***********************************************************************
 *              hide_gone_foreign_client_views
 *
 * Hide the views that show_foreign_client_view showed in the toplevel for
 * windows that are gone or have left the toplevel. win32u frees such a
 * surface when the window's process invalidates the swapchain it presents
 * through. A thread that exits or a process that ends or is killed with the
 * window does not, so the view would keep showing the last frame. The
 * window's process tells the toplevel's process when it destroys the window,
 * also when the window goes with its thread (macdrv_DestroyWindow), and when
 * the window moves to another toplevel (notify_foreign_toplevel). For a
 * window of a process that ends or is killed, the toplevel's next change
 * finds it gone. The window data lock must not be held.
 */
static void hide_gone_foreign_client_views(HWND toplevel)
{
    struct macdrv_client_surface *surface, *next;
    unsigned int i, count = 0;
    HWND *gone = NULL;

    pthread_mutex_lock(&win_data_mutex);
    if (!list_empty(&foreign_client_surfaces) && (gone = malloc(list_count(&foreign_client_surfaces) * sizeof(*gone))))
    {
        LIST_FOR_EACH_ENTRY(surface, &foreign_client_surfaces, struct macdrv_client_surface, foreign_entry)
            if (surface->foreign_toplevel == toplevel) gone[count++] = surface->client.hwnd;
    }
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < count; i++)
        if (NtUserGetWindowThread(gone[i], NULL) && NtUserGetAncestor(gone[i], GA_ROOT) == toplevel) gone[i] = NULL;

    pthread_mutex_lock(&win_data_mutex);
    LIST_FOR_EACH_ENTRY_SAFE(surface, next, &foreign_client_surfaces, struct macdrv_client_surface, foreign_entry)
    {
        if (surface->foreign_toplevel != toplevel) continue;
        for (i = 0; i < count; i++) if (gone[i] && gone[i] == surface->client.hwnd) break;
        if (i == count) continue;
        TRACE("%s: hiding client view %p of a window that is gone or left %p\n",
              debugstr_client_surface(&surface->client), surface->cocoa_view, toplevel);
        macdrv_set_view_hidden(surface->cocoa_view, TRUE);
        list_remove(&surface->foreign_entry);
        surface->foreign_shown = false;
    }
    pthread_mutex_unlock(&win_data_mutex);
    free(gone);
}

static void macdrv_client_surface_present(struct client_surface *client, HDC hdc)
{
    struct macdrv_client_surface *surface = impl_from_client_surface(client);
    struct macdrv_win_data *data;
    bool shown, presented, update, toplevel;

    TRACE("%s\n", debugstr_client_surface(client));

    if (!(data = get_win_data(surface->client.hwnd)))
    {
        show_foreign_client_view(surface);
        return;
    }
    toplevel = !!data->cocoa_window;
    presented = surface->presented;
    /* mtld3d presents its surface itself: once when a device attaches, which
     * finds the view that creating the surface showed, and after that only
     * once that surface's device has drawn a frame, to show the view again or
     * to size it. So every present but the first comes with a frame, and the
     * first one counts only if it had to show the view. DXMT marks its frames
     * through CLIENT_SURFACE_PRESENTED instead. A Vulkan surface counts from
     * its first vkQueuePresentKHR on, also if that one failed, and one of a
     * program's own OpenGL context from its first swap on. The window data lock
     * guards present_count and presented. */
    if ((surface->opengl = !!client->context)) has_win32u_client_surface = true;
    shown = show_client_view(surface, data);
    if (surface->present_count++ || shown || surface->vulkan || surface->opengl) surface->presented = true;
    /* a view that starts to show frames goes into the client overlay */
    update = surface->presented && (shown || !presented);
    release_win_data(data);

    if (update) update_client_overlay(surface->client.hwnd, false);
    /* the views of the remote layers of a toplevel's child windows go into its client view */
    if (shown && toplevel) update_remote_layers(surface->client.hwnd);
}

static const struct client_surface_funcs macdrv_client_surface_funcs =
{
    .size = sizeof(struct macdrv_client_surface),
    .destroy = macdrv_client_surface_destroy,
    .detach = macdrv_client_surface_detach,
    .update = macdrv_client_surface_update,
    .present = macdrv_client_surface_present,
};

struct macdrv_client_surface *impl_from_client_surface(struct client_surface *client)
{
    assert(client->funcs == &macdrv_client_surface_funcs);
    return CONTAINING_RECORD(client, struct macdrv_client_surface, client);
}

struct client_surface *macdrv_CreateClientSurface(HWND hwnd, int pixel_format, BOOL raw)
{
    struct macdrv_client_surface *surface;

    surface = client_surface_create(&macdrv_client_surface_funcs, hwnd, pixel_format, raw);

    if (surface)
    {
        struct macdrv_win_data *data;
        bool toplevel_view = false;
        DWORD pid;

        surface->foreign = NtUserGetWindowThread(hwnd, &pid) && pid != GetCurrentProcessId();
        surface->cocoa_view = macdrv_create_view(cgrect_from_rect(surface->client.monitor_rect));
        macdrv_set_view_hidden(surface->cocoa_view, TRUE);
        macdrv_client_surface_update(&surface->client);
        if ((data = get_win_data(hwnd)))
        {
            toplevel_view = show_client_view(surface, data) && data->cocoa_window;
            release_win_data(data);
        }
        /* the views of the remote layers of a toplevel's child windows go into its client view */
        if (toplevel_view) update_remote_layers(hwnd);
    }

    return surface ? &surface->client : NULL;
}

/* Whether hwnd and its toplevel are windows of this process, so that a view
 * of this process can show in the toplevel's Cocoa window at the window's
 * client area (macdrv_client_surface_update). The window data lock must not
 * be held. */
static bool can_show_client_view(HWND hwnd)
{
    struct macdrv_win_data *data;

    if (!(data = get_win_data(hwnd))) return false;
    release_win_data(data);
    if (!(data = get_win_data(NtUserGetAncestor(hwnd, GA_ROOT)))) return false;
    release_win_data(data);
    return true;
}

/* Create a layer that the process of the toplevel of hwnd hosts at the
 * window's client area (macdrv_create_remote_layer), for a window that
 * can_show_client_view rules out. */
static WineMetalSwapChain_id create_remote_swapchain(HWND hwnd, bool follow_window)
{
    CGRect bounds;

    if (!macdrv_get_remote_layer_bounds(hwnd, &bounds)) return NULL;
    return macdrv_create_offscreen_swapchain(hwnd, bounds, follow_window);
}

/* The size of the layer of create_remote_swapchain: the client rect of hwnd. */
bool macdrv_get_remote_layer_bounds(void *hwnd, CGRect *bounds)
{
    RECT rect;

    if (!NtUserGetClientRect(hwnd, &rect, NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI))) return false;
    *bounds = cgrect_from_rect(rect);
    return true;
}

bool macdrv_client_surface_acquire_metal_swapchain(struct macdrv_client_surface *surface)
{
    HWND hwnd = surface->client.hwnd;

    if (surface->metal_swapchain) return true;

    if (can_show_client_view(hwnd))
        surface->metal_swapchain = macdrv_create_view_swapchain(surface->cocoa_view);
    else
    {
        /* MoltenVK and KosmicKrisp take drawables on threads of their own,
         * which must not call win32u, so macdrv_client_surface_update sizes
         * the layer instead of nextDrawable */
        surface->metal_swapchain = create_remote_swapchain(hwnd, false);
        surface->remote = surface->metal_swapchain != NULL;
    }

    return surface->metal_swapchain != NULL;
}

/* Get the client rect of a window in its toplevel's content view, not
 * clipped by its ancestors, where win32u puts the client surfaces of a
 * child window. The caller holds the window data lock. */
static bool get_content_view_client_rect(const HWND *chain, unsigned int count, RECT *rect)
{
    const struct macdrv_win_data *data;
    RECT window, client;
    POINT origin;

    if (!get_content_view_rects(chain, count, &window, &client, &origin)) return false;
    data = CFDictionaryGetValue(win_datas, chain[0]);
    *rect = data->rects.client;
    OffsetRect(rect, origin.x - data->rects.window.left, origin.y - data->rects.window.top);
    return true;
}

/* The window whose process has a Cocoa window to show hwnd in: hwnd for a
 * toplevel or for a child in a toplevel of the same process, otherwise the
 * toplevel. */
static HWND get_remote_layer_host(HWND hwnd)
{
    HWND toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    DWORD pid, toplevel_pid;

    if (toplevel && toplevel != hwnd && NtUserGetWindowThread(hwnd, &pid) &&
        NtUserGetWindowThread(toplevel, &toplevel_pid) && pid != toplevel_pid)
        return toplevel;
    return hwnd;
}

/***********************************************************************
 *              place_remote_layers
 *
 * Put the views of the remote layers of hwnd where the client view of a
 * child window goes (macdrv_client_surface_update): into the client view
 * of its toplevel, or its content view, at the window's client rect there,
 * ordered by window z-order through find_client_view_above, the first
 * layer lowest and the last directly below the window's own client view.
 * Hide them while the window or an ancestor below the toplevel is hidden,
 * as update_client_view_hidden does for client views. The window data lock
 * must not be held.
 */
static void place_remote_layers(HWND hwnd)
{
    const struct macdrv_win_data *toplevel_data, *above_data;
    WineContentView *above_view = NULL, *superview = NULL;
    struct macdrv_win_data *data;
    WineWindow *window = NULL;
    unsigned int i, count, serial;
    HWND chain[32], above_hwnd = NULL;
    RECT rect = {0};
    bool hidden;

    /* no process but the toplevel's has a Cocoa window to show them in */
    if (get_remote_layer_host(hwnd) != hwnd)
    {
        hand_on_remote_layers(hwnd);
        return;
    }

    /* placements can finish out of order: only the one that started last places the views */
    if (!(data = get_win_data(hwnd))) return;
    serial = ++data->remote_layer_serial;
    release_win_data(data);

    count = get_window_ancestors(hwnd, chain, ARRAY_SIZE(chain));
    hidden = count > 1 && !is_chain_visible(chain, count - 1);
    if (count > 1) above_view = find_client_view_above(hwnd, chain[count - 1], &above_hwnd);

    if (!(data = get_win_data(hwnd))) return;
    if (data->remote_layer_serial == serial && data->remote_layer_count)
    {
        if (count && (toplevel_data = CFDictionaryGetValue(win_datas, chain[count - 1])) &&
            get_content_view_client_rect(chain, count, &rect))
        {
            window = toplevel_data->cocoa_window;
            if (count > 1) superview = toplevel_data->client_view;
        }
        /* a chain too deep to follow, or a toplevel without a Cocoa window, has no place for them */
        if (!window) hidden = true;

        /* the window data lock keeps the views found above alive while they are passed on */
        if (data->client_view) above_view = data->client_view;
        else if (above_view && (!(above_data = CFDictionaryGetValue(win_datas, above_hwnd)) ||
                                get_lowest_client_view(above_data) != above_view))
            above_view = NULL;

        TRACE("%p: %u remote layers in %p/%p at %s below %p%s\n", hwnd, data->remote_layer_count, window,
              superview, window ? wine_dbgstr_rect(&rect) : "(none)", above_view, hidden ? ", hidden" : "");
        for (i = data->remote_layer_count; i--;)
        {
            WineContentView *view = data->remote_layers[i].view;

            if (window)
            {
                macdrv_set_view_superview(view, superview, window, above_view, NULL);
                macdrv_set_view_frame(view, cgrect_from_rect(rect));
            }
            macdrv_set_view_hidden(view, hidden);
            above_view = view;
        }
    }
    release_win_data(data);
}

/* A layer that a process renders into a child window of another process
 * than this one, in a toplevel of this process, which has no window data for
 * the child (WM_MACDRV_CREATE_REMOTE_LAYER with the child in wparam), as
 * WebView2's GPU process renders into a window of msedgewebview2 under the
 * host program's toplevel. */
struct foreign_layer
{
    HWND             toplevel;
    HWND             hwnd;
    unsigned int     context_id;
    unsigned int     serial;        /* of the newest placement that started, see place_foreign_layers */
    WineContentView *view;
};

/* guarded by the window data lock */
static struct foreign_layer *foreign_layers;
static unsigned int foreign_layer_count, foreign_layer_serial;

struct foreign_layer_placement
{
    HWND         hwnd;
    unsigned int context_id;
    unsigned int serial;
};

/* Stop hosting the foreign layers of the toplevel that match hwnd, unless
 * NULL, and context_id, unless 0, and dispose of their views. Returns
 * whether there was any. */
static bool remove_foreign_layers(HWND toplevel, HWND hwnd, unsigned int context_id)
{
    WineContentView **views = NULL;
    unsigned int i, count = 0;

    pthread_mutex_lock(&win_data_mutex);
    if (foreign_layer_count && (views = malloc(foreign_layer_count * sizeof(*views))))
    {
        for (i = 0; i < foreign_layer_count;)
        {
            struct foreign_layer *layer = &foreign_layers[i];

            if (layer->toplevel != toplevel || (hwnd && layer->hwnd != hwnd) ||
                (context_id && layer->context_id != context_id))
            {
                i++;
                continue;
            }
            views[count++] = layer->view;
            memmove(layer, layer + 1, (foreign_layer_count - i - 1) * sizeof(*layer));
            foreign_layer_count--;
        }
        if (!foreign_layer_count)
        {
            free(foreign_layers);
            foreign_layers = NULL;
        }
    }
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < count; i++) macdrv_dispose_view(views[i]);
    free(views);
    return count != 0;
}

/* Whether a placement of place_foreign_layers is the newest of the layer. The
 * caller holds the window data lock. */
static bool is_newest_placement(const struct foreign_layer *layer, const struct foreign_layer_placement *placements,
                                unsigned int count)
{
    unsigned int i;

    for (i = 0; i < count; i++)
        if (placements[i].hwnd == layer->hwnd && placements[i].context_id == layer->context_id)
            return placements[i].serial == layer->serial;
    return false;
}

/***********************************************************************
 *              place_foreign_window_layers
 *
 * Put the views of the foreign layers of hwnd where place_remote_layers
 * puts those of a child window of this process, from the window's rects as
 * win32u has them. Hide them while the window or an ancestor below the
 * toplevel is hidden, or while the window is not in the toplevel. The
 * window data lock must not be held.
 */
static void place_foreign_window_layers(HWND toplevel, HWND hwnd, const struct foreign_layer_placement *placements,
                                        unsigned int placement_count)
{
    const struct macdrv_win_data *toplevel_data, *above_data;
    WineContentView *above_view = NULL, *superview = NULL;
    WineWindow *window = NULL;
    unsigned int i, count;
    HWND chain[32], above_hwnd = NULL;
    RECT rect = {0};
    UINT dpi;
    bool hidden;

    count = get_window_ancestors(hwnd, chain, ARRAY_SIZE(chain));
    hidden = count < 2 || chain[count - 1] != toplevel || !is_chain_visible(chain, count - 1);
    if (!hidden)
    {
        dpi = NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI);
        if (NtUserGetClientRect(hwnd, &rect, dpi))
        {
            NtUserMapWindowPoints(hwnd, toplevel, (POINT *)&rect, 2, dpi);
            above_view = find_client_view_above(hwnd, toplevel, &above_hwnd);
        }
        else hidden = true;
    }

    pthread_mutex_lock(&win_data_mutex);
    if (!hidden && win_datas && (toplevel_data = CFDictionaryGetValue(win_datas, toplevel)) &&
        toplevel_data->cocoa_window)
    {
        window = toplevel_data->cocoa_window;
        superview = toplevel_data->client_view;
        /* from the toplevel's client area to its content view, as client view frames are */
        OffsetRect(&rect, toplevel_data->rects.client.left - toplevel_data->rects.visible.left,
                   toplevel_data->rects.client.top - toplevel_data->rects.visible.top);
    }
    if (!window) hidden = true;

    /* the window data lock keeps the view found above alive while it is passed on */
    if (above_view && (!(above_data = CFDictionaryGetValue(win_datas, above_hwnd)) ||
                       get_lowest_client_view(above_data) != above_view))
        above_view = NULL;

    TRACE("%p: foreign layers in %p/%p at %s below %p%s\n", hwnd, window, superview,
          window ? wine_dbgstr_rect(&rect) : "(none)", above_view, hidden ? ", hidden" : "");
    for (i = foreign_layer_count; i--;)
    {
        struct foreign_layer *layer = &foreign_layers[i];

        if (layer->toplevel != toplevel || layer->hwnd != hwnd) continue;
        if (!is_newest_placement(layer, placements, placement_count)) continue;
        if (window)
        {
            macdrv_set_view_superview(layer->view, superview, window, above_view, NULL);
            macdrv_set_view_frame(layer->view, cgrect_from_rect(rect));
        }
        macdrv_set_view_hidden(layer->view, hidden);
        above_view = layer->view;
    }
    pthread_mutex_unlock(&win_data_mutex);
}

/* Place the foreign layers of the toplevel, and hand those of a window that
 * left it on to where the window is now. Placements can finish out of
 * order: only the one that started last places a layer. The window data
 * lock must not be held. */
static void place_foreign_layers(HWND toplevel)
{
    struct foreign_layer_placement *placements = NULL;
    unsigned int i, j, count = 0;

    pthread_mutex_lock(&win_data_mutex);
    if (foreign_layer_count && (placements = malloc(foreign_layer_count * sizeof(*placements))))
    {
        for (i = 0; i < foreign_layer_count; i++)
        {
            if (foreign_layers[i].toplevel != toplevel) continue;
            foreign_layers[i].serial = ++foreign_layer_serial;
            placements[count].hwnd = foreign_layers[i].hwnd;
            placements[count].context_id = foreign_layers[i].context_id;
            placements[count].serial = foreign_layers[i].serial;
            count++;
        }
    }
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < count; i++)
    {
        /* the layers of a window are placed together */
        for (j = 0; j < i; j++) if (placements[j].hwnd == placements[i].hwnd) break;
        if (j < i) continue;
        /* a window that went with its process */
        if (!NtUserGetWindowThread(placements[i].hwnd, NULL))
            remove_foreign_layers(toplevel, placements[i].hwnd, 0);
        else if (NtUserGetAncestor(placements[i].hwnd, GA_ROOT) != toplevel)
        {
            for (j = i; j < count; j++)
                if (placements[j].hwnd == placements[i].hwnd &&
                    remove_foreign_layers(toplevel, placements[j].hwnd, placements[j].context_id))
                    macdrv_create_remote_layer(placements[j].hwnd, placements[j].context_id);
        }
        else place_foreign_window_layers(toplevel, placements[i].hwnd, placements, count);
    }
    free(placements);
}

/* Place the foreign layers of the toplevel of hwnd, and hide the foreign
 * client views of windows gone from it, after hwnd moved, changed its size,
 * was shown or hidden, or after the client view of the toplevel changed. The
 * window data lock must not be held. */
static void update_foreign_layers(HWND hwnd)
{
    HWND toplevel = NtUserGetAncestor(hwnd, GA_ROOT);
    unsigned int count;

    pthread_mutex_lock(&win_data_mutex);
    count = foreign_layer_count;
    pthread_mutex_unlock(&win_data_mutex);

    if (count) place_foreign_layers(toplevel);
    hide_gone_foreign_client_views(toplevel);
}

/* Host the layer that another process renders into hwnd, a child window of
 * yet another process, in the toplevel, on the thread of the toplevel. */
static void add_foreign_layer(HWND toplevel, HWND hwnd, unsigned int context_id)
{
    struct foreign_layer *layers;
    WineContentView *view;

    /* macdrv_create_view and macdrv_view_create_ca_layer_host wait for the
     * main thread, so not while the window data is held */
    if (!(view = macdrv_create_view(CGRectZero))) return;
    macdrv_view_create_ca_layer_host(view, context_id);

    pthread_mutex_lock(&win_data_mutex);
    if (!(layers = realloc(foreign_layers, (foreign_layer_count + 1) * sizeof(*layers))))
    {
        pthread_mutex_unlock(&win_data_mutex);
        macdrv_dispose_view(view);
        return;
    }
    foreign_layers = layers;
    layers[foreign_layer_count].toplevel = toplevel;
    layers[foreign_layer_count].hwnd = hwnd;
    layers[foreign_layer_count].context_id = context_id;
    layers[foreign_layer_count].serial = 0;
    layers[foreign_layer_count].view = view;
    foreign_layer_count++;
    pthread_mutex_unlock(&win_data_mutex);

    place_foreign_layers(toplevel);
}

/* A process of a toplevel that hosts the layers other processes render
 * into a child window of this process (add_foreign_layer) learns nothing of
 * the moves of that window or of its ancestors in this process, so tell it.
 * The window data lock must not be held. */
static void notify_foreign_toplevel(HWND hwnd)
{
    struct macdrv_win_data *data, *toplevel_data;
    HWND toplevel, old_toplevel = NULL;

    if ((toplevel = NtUserGetAncestor(hwnd, GA_ROOT)) == hwnd) toplevel = NULL;
    if (toplevel && (toplevel_data = get_win_data(toplevel)))
    {
        release_win_data(toplevel_data);
        toplevel = NULL;
    }
    /* macdrv_DestroyWindow tells the toplevel when the window goes, which
     * it no longer can look up then */
    if ((data = get_win_data(hwnd)))
    {
        old_toplevel = data->foreign_toplevel;
        data->foreign_toplevel = toplevel;
        release_win_data(data);
    }
    if (old_toplevel && old_toplevel != toplevel)
        NtUserPostMessage(old_toplevel, WM_MACDRV_UPDATE_REMOTE_LAYERS, 0, 0);
    if (toplevel) NtUserPostMessage(toplevel, WM_MACDRV_UPDATE_REMOTE_LAYERS, 0, 0);
}

struct remote_layer_windows
{
    unsigned int count;
    HWND        *hwnds;
};

static void collect_remote_layer_window(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct remote_layer_windows *list = context;

    if (data->remote_layer_count) list->hwnds[list->count++] = data->hwnd;
}

/* Place the remote layers of hwnd and of its descendants, and the foreign
 * layers of its toplevel, after hwnd moved, changed its size or was shown or
 * hidden. The window data lock must not be held. */
static void update_remote_layers(HWND hwnd)
{
    struct remote_layer_windows list = {0};
    unsigned int i, j, count;
    HWND chain[32];

    pthread_mutex_lock(&win_data_mutex);
    if (remote_layer_window_count && win_datas &&
        (list.hwnds = malloc(remote_layer_window_count * sizeof(*list.hwnds))))
        CFDictionaryApplyFunction(win_datas, collect_remote_layer_window, &list);
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < list.count; i++)
    {
        count = get_window_ancestors(list.hwnds[i], chain, ARRAY_SIZE(chain));
        for (j = 0; j < count; j++) if (chain[j] == hwnd) break;
        if (!count || j < count) place_remote_layers(list.hwnds[i]);
    }
    free(list.hwnds);

    update_foreign_layers(hwnd);
}

/* Host the layer that another process renders into a toplevel in its Cocoa
 * window. The caller holds the window data. */
static void add_window_layer(struct macdrv_win_data *data, unsigned int context_id)
{
    unsigned int *layers;

    if (!(layers = realloc(data->window_layers, (data->window_layer_count + 1) * sizeof(*layers)))) return;
    data->window_layers = layers;
    layers[data->window_layer_count++] = context_id;
    macdrv_window_create_ca_layer_host_view(data->cocoa_window, context_id);
}

/* Stop hosting a layer of add_window_layer. The caller holds the window
 * data. Returns whether there was one. */
static bool remove_window_layer(struct macdrv_win_data *data, unsigned int context_id)
{
    unsigned int i;

    for (i = 0; i < data->window_layer_count; i++) if (data->window_layers[i] == context_id) break;
    if (i == data->window_layer_count) return false;
    data->window_layer_count--;
    memmove(&data->window_layers[i], &data->window_layers[i + 1],
            (data->window_layer_count - i) * sizeof(*data->window_layers));
    if (data->cocoa_window) macdrv_window_release_ca_layer_host_view(data->cocoa_window, context_id);
    return true;
}

/* Host the layer that another process renders into the child window hwnd,
 * on the thread of the window. */
static void add_remote_layer(HWND hwnd, unsigned int context_id)
{
    struct macdrv_win_data *data;
    struct remote_layer *layers;
    WineContentView *view;

    /* macdrv_create_view and macdrv_view_create_ca_layer_host wait for the
     * main thread, so not while the window data is held */
    if (!(view = macdrv_create_view(CGRectZero))) return;
    macdrv_view_create_ca_layer_host(view, context_id);

    if (!(data = get_win_data(hwnd)))
    {
        macdrv_dispose_view(view);
        return;
    }
    if (!(layers = realloc(data->remote_layers, (data->remote_layer_count + 1) * sizeof(*layers))))
    {
        release_win_data(data);
        macdrv_dispose_view(view);
        return;
    }
    if (!data->remote_layer_count) remote_layer_window_count++;
    data->remote_layers = layers;
    layers[data->remote_layer_count].context_id = context_id;
    layers[data->remote_layer_count].view = view;
    data->remote_layer_count++;
    release_win_data(data);

    place_remote_layers(hwnd);
}

/* Stop hosting a layer of add_remote_layer. Returns whether there was one. */
static bool remove_remote_layer(HWND hwnd, unsigned int context_id)
{
    struct macdrv_win_data *data;
    WineContentView *view = NULL;
    unsigned int i;

    if (!(data = get_win_data(hwnd))) return false;
    for (i = 0; i < data->remote_layer_count; i++)
    {
        if (data->remote_layers[i].context_id != context_id) continue;
        view = data->remote_layers[i].view;
        memmove(&data->remote_layers[i], &data->remote_layers[i + 1],
                (data->remote_layer_count - i - 1) * sizeof(*data->remote_layers));
        if (!--data->remote_layer_count)
        {
            free(data->remote_layers);
            data->remote_layers = NULL;
            remote_layer_window_count--;
        }
        break;
    }
    release_win_data(data);

    if (view) macdrv_dispose_view(view);
    return view != NULL;
}

/* Have the process of the toplevel host the layers of add_remote_layer,
 * after SetParent moved hwnd or an ancestor to another process. The window
 * data lock must not be held. */
static void hand_on_remote_layers(HWND hwnd)
{
    struct macdrv_win_data *data;
    unsigned int context_id;

    for (;;)
    {
        if (!(data = get_win_data(hwnd))) return;
        context_id = data->remote_layer_count ? data->remote_layers[0].context_id : 0;
        release_win_data(data);
        if (!context_id) return;
        if (remove_remote_layer(hwnd, context_id)) macdrv_create_remote_layer(hwnd, context_id);
    }
}

/* Pass the release of a layer that hwnd's process no longer hosts at self
 * on to the window that took it over when SetParent moved hwnd. */
static void forward_remote_layer_release(HWND self, HWND hwnd, unsigned int context_id)
{
    HWND host = get_remote_layer_host(hwnd);

    if (host != self) macdrv_release_remote_layer(host, hwnd, context_id);
}

/**********************************************************************
 *              SetDesktopWindow   (MACDRV.@)
 */
void macdrv_SetDesktopWindow(HWND hwnd)
{
    static pthread_once_t app_icon_once = PTHREAD_ONCE_INIT;
    unsigned int width, height;

    TRACE("%p\n", hwnd);

    /* retrieve the real size of the desktop */
    SERVER_START_REQ(get_window_rectangles)
    {
        req->handle = wine_server_user_handle(hwnd);
        req->relative = COORDS_CLIENT;
        wine_server_call(req);
        width  = reply->window.right;
        height = reply->window.bottom;
    }
    SERVER_END_REQ;

    if (!width && !height)  /* not initialized yet */
    {
        CGRect rect = macdrv_get_desktop_rect();

        SERVER_START_REQ(set_window_pos)
        {
            req->handle        = wine_server_user_handle(hwnd);
            req->previous      = 0;
            req->swp_flags     = SWP_NOZORDER;
            req->window.left   = CGRectGetMinX(rect);
            req->window.top    = CGRectGetMinY(rect);
            req->window.right  = CGRectGetMaxX(rect);
            req->window.bottom = CGRectGetMaxY(rect);
            req->client        = req->window;
            wine_server_call(req);
        }
        SERVER_END_REQ;
    }

    pthread_once(&app_icon_once, set_app_icon);
}

#define WM_WINE_NOTIFY_ACTIVITY WM_USER

LRESULT macdrv_DesktopWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_WINE_NOTIFY_ACTIVITY:
    {
        /* This wakes from display sleep, but doesn't affect the screen saver. */
        static IOPMAssertionID assertion;
        IOPMAssertionDeclareUserActivity(CFSTR("Wine user input"), kIOPMUserActiveLocal, &assertion);

        /* This prevents the screen saver, but doesn't wake from display sleep. */
        /* It's deprecated, but there's no better alternative. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        UpdateSystemActivity(UsrActivity);
#pragma clang diagnostic pop
        break;
    }
    }
    return NtUserMessageCall(hwnd, msg, wp, lp, 0, NtUserDefWindowProc, FALSE);
}

/***********************************************************************
 *              DestroyWindow   (MACDRV.@)
 */
void macdrv_DestroyWindow(HWND hwnd)
{
    struct macdrv_win_data *data;
    CFMutableArrayRef d3dmetal_client_surfaces;
    struct remote_layer *remote_layers;
    unsigned int i, remote_layer_count;
    HWND foreign_toplevel;
    bool child;

    TRACE("%p\n", hwnd);

    if (!(data = get_win_data(hwnd))) return;

    if (data->drag_event) NtSetEvent(data->drag_event, NULL);

    child = !data->cocoa_window;
    destroy_cocoa_window(data);

    d3dmetal_client_surfaces = data->d3dmetal_client_surfaces;
    data->d3dmetal_client_surfaces = NULL;
    if (d3dmetal_client_surfaces) d3dmetal_surface_count -= CFArrayGetCount(d3dmetal_client_surfaces);

    /* the process that renders them may still run, or may have exited
     * without releasing them */
    remote_layers = data->remote_layers;
    remote_layer_count = data->remote_layer_count;
    if (remote_layer_count) remote_layer_window_count--;
    foreign_toplevel = data->foreign_toplevel;

    CFDictionaryRemoveValue(win_datas, hwnd);
    release_win_data(data);
    free(data->client_overlay.rects);
    free(data->window_layers);
    free(data);

    for (i = 0; i < remote_layer_count; i++) macdrv_dispose_view(remote_layers[i].view);
    free(remote_layers);
    if (!child)
    {
        /* a window that left this one may have asked for that in a message
         * that is not handled any more */
        place_foreign_layers(hwnd);
        remove_foreign_layers(hwnd, NULL, 0);
    }
    /* the toplevel's process drops the layers it hosts for this window, also
     * when the window goes with its thread and the renderer does not release
     * them */
    if (foreign_toplevel) NtUserPostMessage(foreign_toplevel, WM_MACDRV_RELEASE_REMOTE_LAYER, (WPARAM)hwnd, 0);

    /* Releasing a client surface takes win32u's surface lock, and the other
     * holders of that lock (detach_client_surfaces, update_client_surfaces)
     * call back into this driver for the window data, so it must not happen
     * while the window data is held: two threads, one destroying its window
     * and one creating, moving or destroying its own, would deadlock. */
    if (d3dmetal_client_surfaces) CFRelease(d3dmetal_client_surfaces);

    /* win32u hides a window before it destroys it, but not the windows of
     * another thread that it destroys when that thread exits */
    if (child) update_client_overlays();
}


/*****************************************************************
 *              ActivateWindow   (MACDRV.@)
 *
 * Set the Mac active window.
 */
void macdrv_ActivateWindow(HWND hwnd, HWND previous)
{
    struct macdrv_thread_data *thread_data = macdrv_thread_data();

    TRACE("%p\n", hwnd);

    if (!thread_data) return;
    thread_data->dead_key_state = 0;
    set_focus(hwnd, TRUE);
}


/***********************************************************************
 *              SetLayeredWindowAttributes  (MACDRV.@)
 *
 * Set transparency attributes for a layered window.
 */
void macdrv_SetLayeredWindowAttributes(HWND hwnd, COLORREF key, BYTE alpha, DWORD flags)
{
    struct macdrv_win_data *data = get_win_data(hwnd);

    TRACE("hwnd %p key %#08x alpha %#02x flags %x\n", hwnd, key, alpha, flags);

    if (data)
    {
        data->layered = TRUE;
        data->ulw_layered = FALSE;
        if (data->cocoa_window)
        {
            sync_window_opacity(data, alpha, FALSE, flags);
            /* since layered attributes are now set, can now show the window */
            if ((NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_VISIBLE) && !data->on_screen)
                show_window(data);
        }
        release_win_data(data);
    }
    else
        FIXME("setting layered attributes on window %p of other process not supported\n", hwnd);
}


/*****************************************************************
 *              SetParent   (MACDRV.@)
 */
void macdrv_SetParent(HWND hwnd, HWND parent, HWND old_parent)
{
    unsigned int i, window_layer_count = 0, *window_layers = NULL;
    struct macdrv_win_data *data;

    TRACE("%p, %p, %p\n", hwnd, parent, old_parent);

    if (parent == old_parent) return;
    if (!(data = get_win_data(hwnd))) return;

    if (parent != NtUserGetDesktopWindow()) /* a child window */
    {
        if (old_parent == NtUserGetDesktopWindow())
        {
            /* destroy the old Mac window */
            destroy_cocoa_window(data);
            window_layers = data->window_layers;
            window_layer_count = data->window_layer_count;
            data->window_layers = NULL;
            data->window_layer_count = 0;
        }
    }
    else  /* new top level window */
    {
        create_cocoa_window(data);
    }
    release_win_data(data);

    /* The renderers do not learn of the move, so ask for their layers in the
     * toplevel that shows the window now, as they did for the old one.  In
     * this process add them at once: a release that is queued already has to
     * find them. */
    for (i = 0; i < window_layer_count; i++)
    {
        if (get_remote_layer_host(hwnd) == hwnd) add_remote_layer(hwnd, window_layers[i]);
        else macdrv_create_remote_layer(hwnd, window_layers[i]);
    }
    free(window_layers);
    place_foreign_layers(old_parent == NtUserGetDesktopWindow() ? hwnd : NtUserGetAncestor(old_parent, GA_ROOT));

    reattach_d3dmetal_client_views(hwnd, true);
}


/***********************************************************************
 *              SetWindowRgn  (MACDRV.@)
 *
 * Assign specified region to window (for non-rectangular windows)
 */
void macdrv_SetWindowRgn(HWND hwnd, HRGN hrgn, BOOL redraw)
{
    struct macdrv_win_data *data;

    TRACE("%p, %p, %d\n", hwnd, hrgn, redraw);

    if ((data = get_win_data(hwnd)))
    {
        sync_window_region(data, hrgn);
        release_win_data(data);
    }
    else
    {
        DWORD procid;

        NtUserGetWindowThread(hwnd, &procid);
        if (procid != GetCurrentProcessId())
            send_message(hwnd, WM_MACDRV_SET_WIN_REGION, 0, 0);
    }
}


/***********************************************************************
 *              SetWindowStyle   (MACDRV.@)
 *
 * Update the state of the Cocoa window to reflect a style change
 */
void macdrv_SetWindowStyle(HWND hwnd, INT offset, STYLESTRUCT *style)
{
    struct macdrv_win_data *data;

    TRACE("hwnd %p offset %d styleOld 0x%08x styleNew 0x%08x\n", hwnd, offset, style->styleOld, style->styleNew);

    if (hwnd == NtUserGetDesktopWindow()) return;
    if (!(data = get_win_data(hwnd))) return;

    if (data->cocoa_window)
    {
        DWORD changed = style->styleNew ^ style->styleOld;

        set_cocoa_window_properties(data);

        if (offset == GWL_EXSTYLE && (changed & WS_EX_LAYERED)) /* changing WS_EX_LAYERED resets attributes */
        {
            data->layered = FALSE;
            data->ulw_layered = FALSE;
            sync_window_opacity(data, 0, FALSE, 0);
        }

        if (offset == GWL_EXSTYLE && (changed & WS_EX_LAYOUTRTL))
            sync_window_region(data, (HRGN)1);
    }

    release_win_data(data);

    /* WM_SETREDRAW and ShowWindow under a hidden parent change WS_VISIBLE without SetWindowPos.
     * The WS_VISIBLE of a toplevel does not count, see update_client_view_hidden. */
    if (offset == GWL_STYLE && ((style->styleNew ^ style->styleOld) & WS_VISIBLE) &&
        NtUserGetAncestor(hwnd, GA_ROOT) != hwnd)
    {
        update_d3dmetal_client_views(hwnd);
        update_remote_layers(hwnd);
        notify_foreign_toplevel(hwnd);
    }
}


/*****************************************************************
 *              SetWindowText   (MACDRV.@)
 */
void macdrv_SetWindowText(HWND hwnd, LPCWSTR text)
{
    WineWindow *win;

    TRACE("%p, %s\n", hwnd, debugstr_w(text));

    if ((win = macdrv_get_cocoa_window(hwnd, FALSE)))
        macdrv_set_cocoa_window_title(win, text, wcslen(text));
}


/***********************************************************************
 *              ShowWindow   (MACDRV.@)
 */
UINT macdrv_ShowWindow(HWND hwnd, INT cmd, RECT *rect, UINT swp)
{
    struct macdrv_thread_data *thread_data = macdrv_thread_data();
    struct macdrv_win_data *data = get_win_data(hwnd);
    CGRect frame;

    TRACE("win %p/%p cmd %d at %s flags %08x\n",
          hwnd, data ? data->cocoa_window : NULL, cmd, wine_dbgstr_rect(rect), swp);

    if (!data || !data->cocoa_window) goto done;
    if (NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_MINIMIZE)
    {
        if (rect->left != -32000 || rect->top != -32000)
        {
            OffsetRect(rect, -32000 - rect->left, -32000 - rect->top);
            swp &= ~(SWP_NOMOVE | SWP_NOCLIENTMOVE);
        }
        goto done;
    }
    if (!data->on_screen) goto done;

    /* only fetch the new rectangle if the ShowWindow was a result of an external event */

    if (!thread_data->current_event || thread_data->current_event->window != data->cocoa_window)
        goto done;

    if (thread_data->current_event->type != WINDOW_FRAME_CHANGED &&
        thread_data->current_event->type != WINDOW_DID_UNMINIMIZE)
        goto done;

    if (!macdrv_get_cocoa_window_frame(data->cocoa_window, &frame)) goto done;
    *rect = rect_from_cgrect(frame);
    *rect = window_rect_from_visible(&data->rects, *rect);
    TRACE("rect %s -> %s\n", wine_dbgstr_cgrect(frame), wine_dbgstr_rect(rect));
    swp &= ~(SWP_NOMOVE | SWP_NOCLIENTMOVE | SWP_NOSIZE | SWP_NOCLIENTSIZE);

done:
    release_win_data(data);
    return swp;
}


/***********************************************************************
 *              SysCommand   (MACDRV.@)
 *
 * Perform WM_SYSCOMMAND handling.
 */
LRESULT macdrv_SysCommand(HWND hwnd, WPARAM wparam, LPARAM lparam, const POINT *pos)
{
    struct macdrv_win_data *data;
    LRESULT ret = -1;
    WPARAM command = wparam & 0xfff0;

    TRACE("%p, %x, %lx\n", hwnd, (unsigned)wparam, lparam);

    if (!(data = get_win_data(hwnd))) goto done;
    if (!data->cocoa_window || !data->on_screen) goto done;

    /* prevent a simple ALT press+release from activating the system menu,
       as that can get confusing */
    if (command == SC_KEYMENU && !(WCHAR)lparam &&
        !NtUserGetWindowLongPtrW(hwnd, GWLP_ID) &&
        (NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_SYSMENU))
    {
        TRACE("ignoring SC_KEYMENU wp %lx lp %lx\n", (unsigned long)wparam, lparam);
        ret = 0;
    }

    if (command == SC_MOVE)
    {
        release_win_data(data);
        return move_window(hwnd, wparam);
    }

done:
    release_win_data(data);
    return ret;
}


/***********************************************************************
 *              UpdateLayeredWindow   (MACDRV.@)
 */
void macdrv_UpdateLayeredWindow(HWND hwnd, BYTE alpha, UINT flags)
{
    struct macdrv_win_data *data;

    if ((data = get_win_data(hwnd)))
    {
        /* Since layered attributes are now set, can now show the window */
        if (data->cocoa_window && !data->on_screen && NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_VISIBLE)
            show_window(data);

        /* The ULW flags are a superset of the LWA flags. */
        sync_window_opacity(data, alpha, TRUE, flags);
        release_win_data(data);
    }
}


/**********************************************************************
 *              WindowMessage   (MACDRV.@)
 */
LRESULT macdrv_WindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct macdrv_win_data *data;

    TRACE("%p, %u, %u, %lu\n", hwnd, msg, (unsigned)wp, lp);

    switch(msg)
    {
    case WM_MACDRV_SET_WIN_REGION:
        if ((data = get_win_data(hwnd)))
        {
            sync_window_region(data, (HRGN)1);
            release_win_data(data);
        }
        return 0;
    case WM_MACDRV_ACTIVATE_ON_FOLLOWING_FOCUS:
        activate_on_following_focus();
        TRACE("WM_MACDRV_ACTIVATE_ON_FOLLOWING_FOCUS time %u\n", activate_on_focus_time);
        return 0;
    case WM_MACDRV_INACTIVE_WINDOW_COMMAND:
        perform_inactive_window_command(hwnd, wp, lp);
        return 0;
    case WM_MACDRV_CREATE_REMOTE_LAYER:
        if (wp)
        {
            TRACE("WM_MACDRV_CREATE_REMOTE_LAYER context_id %u, child %p\n", (unsigned int)lp, (HWND)wp);
            add_foreign_layer(hwnd, (HWND)wp, (unsigned int)lp);
        }
        else if ((data = get_win_data(hwnd)))
        {
            bool child = !data->cocoa_window;

            TRACE("WM_MACDRV_CREATE_REMOTE_LAYER context_id %u%s\n", (unsigned int)lp, child ? ", child" : "");
            if (data->cocoa_window) add_window_layer(data, (unsigned int)lp);
            release_win_data(data);
            if (child) add_remote_layer(hwnd, (unsigned int)lp);
        }
        return 0;
    case WM_MACDRV_RELEASE_REMOTE_LAYER:
        if (wp)
        {
            TRACE("WM_MACDRV_RELEASE_REMOTE_LAYER context_id %u, child %p\n", (unsigned int)lp, (HWND)wp);
            if (!remove_foreign_layers(hwnd, (HWND)wp, (unsigned int)lp) && lp)
                forward_remote_layer_release(hwnd, (HWND)wp, (unsigned int)lp);
            if (!lp) hide_gone_foreign_client_views(hwnd);
        }
        else if ((data = get_win_data(hwnd)))
        {
            bool found = remove_window_layer(data, (unsigned int)lp);

            TRACE("WM_MACDRV_RELEASE_REMOTE_LAYER context_id %u\n", (unsigned int)lp);
            release_win_data(data);
            /* also for a child that has become a toplevel since */
            if (!found && !remove_remote_layer(hwnd, (unsigned int)lp))
                forward_remote_layer_release(hwnd, hwnd, (unsigned int)lp);
        }
        return 0;
    case WM_MACDRV_REATTACH_CLIENT_VIEWS:
        reattach_d3dmetal_client_views(hwnd, false);
        return 0;
    case WM_MACDRV_UPDATE_REMOTE_LAYERS:
        place_foreign_layers(hwnd);
        hide_gone_foreign_client_views(hwnd);
        return 0;
    }

    FIXME("unrecognized window msg %x hwnd %p wp %lx lp %lx\n", msg, hwnd, (unsigned long)wp, lp);
    return 0;
}


/***********************************************************************
 *              macdrv_create_remote_layer
 *
 * Have a process with a Cocoa window to show it in host the layer rendered
 * into hwnd, that of get_remote_layer_host: the window gets the child in
 * wparam when it is not hwnd itself. Returns the window the request went to,
 * which macdrv_release_remote_layer takes.
 */
void* macdrv_create_remote_layer(void* hwnd_ptr, unsigned int context_id)
{
    HWND hwnd = hwnd_ptr, host = get_remote_layer_host(hwnd);

    NtUserPostMessage(host, WM_MACDRV_CREATE_REMOTE_LAYER, host == hwnd ? 0 : (WPARAM)hwnd, context_id);
    return host;
}


void macdrv_release_remote_layer(void* host, void* hwnd, unsigned int context_id)
{
    /* SetParent can have moved hwnd out of a toplevel that is gone since */
    if (!NtUserGetWindowThread((HWND)host, NULL)) host = get_remote_layer_host((HWND)hwnd);
    NtUserPostMessage((HWND)host, WM_MACDRV_RELEASE_REMOTE_LAYER, host == hwnd ? 0 : (WPARAM)hwnd, context_id);
}


/***********************************************************************
 *              WindowPosChanging   (MACDRV.@)
 */
BOOL macdrv_WindowPosChanging(HWND hwnd, UINT swp_flags, BOOL shaped, const struct window_rects *rects)
{
    struct macdrv_win_data *data = get_win_data(hwnd);
    BOOL ret = FALSE;

    TRACE("hwnd %p, swp_flags %04x, shaped %u, rects %s\n", hwnd, swp_flags, shaped, debugstr_window_rects(rects));

    if (!data && !(data = macdrv_create_win_data(hwnd, rects))) return FALSE; /* use default surface */
    if (data->cocoa_window && shaped != data->shaped) set_shape_pending(data, shaped);
    data->shaped = shaped;

    ret = !!data->cocoa_window; /* use default surface if we don't have a window */
    release_win_data(data);

    return ret;
}


/***********************************************************************
 *      GetWindowStyleMasks   (X11DRV.@)
 */
BOOL macdrv_GetWindowStyleMasks(HWND hwnd, UINT style, UINT ex_style, UINT *style_mask, UINT *ex_style_mask)
{
    struct macdrv_window_features wf = get_window_features_for_style(style, ex_style, FALSE);

    *style_mask = *ex_style_mask = 0;
    if (wf.title_bar)
    {
        *style_mask |= WS_CAPTION;
        *ex_style_mask |= WS_EX_TOOLWINDOW;
    }
    if (wf.shadow)
    {
        *style_mask |= WS_DLGFRAME | WS_THICKFRAME;
        *ex_style_mask |= WS_EX_DLGMODALFRAME;
    }

    return TRUE;
}


/***********************************************************************
 *              get_fullscreen_content_rect
 *
 * A full-screen window keeps its aspect ratio in a display mode that
 * win32u emulates, and win32u widens its visible rect to the whole screen.
 * Only then does the visible rect extend past the window rect.  Get the
 * window rect relative to the visible rect, the part of the Cocoa window
 * that the window's content covers.
 */
bool get_fullscreen_content_rect(const struct window_rects *rects, RECT *rect)
{
    if (EqualRect(&rects->window, &rects->visible)) return false;
    /* The frame of a decorated window lies outside its visible rect, and the
     * visible rect win32u had before widening it is not known here: it is
     * the window rect less the parts of the frame the Cocoa window draws,
     * which is not the client rect when the window has a menu bar or a
     * border Cocoa does not draw.  Such a window gets no bars, and its
     * surface stays at the left edge of the screen. */
    if (rects->window.left < rects->visible.left || rects->window.top < rects->visible.top ||
        rects->window.right > rects->visible.right || rects->window.bottom > rects->visible.bottom)
        return false;

    *rect = rects->window;
    OffsetRect(rect, -rects->visible.left, -rects->visible.top);
    return true;
}


struct rescaled_children
{
    UINT         dpi;
    unsigned int count;
    HWND        *hwnds;
};

static void collect_rescaled_child(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct rescaled_children *children = context;

    if (!data->cocoa_window && data->rects_dpi != children->dpi)
        children->hwnds[children->count++] = data->hwnd;
}

/***********************************************************************
 *              update_child_rects
 *
 * win32u passes the rects of a child window at the monitor scale of its
 * toplevel. When that scale changes, as when a toplevel is moved after a
 * display mode change that win32u emulates, only the toplevel gets new
 * rects, and those of its child windows keep the old scale. Get them at the
 * new scale, until a move of the child passes them again. A child's visible
 * rect is not used. The window data lock must not be held.
 */
static void update_child_rects(HWND toplevel, UINT dpi)
{
    struct rescaled_children children = {.dpi = dpi};
    struct macdrv_win_data *data;
    struct window_rects rects;
    unsigned int i;
    HWND parent;

    pthread_mutex_lock(&win_data_mutex);
    if (win_datas && (children.hwnds = malloc(CFDictionaryGetCount(win_datas) * sizeof(*children.hwnds))))
        CFDictionaryApplyFunction(win_datas, collect_rescaled_child, &children);
    pthread_mutex_unlock(&win_data_mutex);

    for (i = 0; i < children.count; i++)
    {
        HWND hwnd = children.hwnds[i];

        if (NtUserGetAncestor(hwnd, GA_ROOT) != toplevel || !(parent = NtUserGetAncestor(hwnd, GA_PARENT)))
            continue;
        if (!NtUserGetWindowRect(hwnd, &rects.window, dpi) || !NtUserGetClientRect(hwnd, &rects.client, dpi))
            continue;
        NtUserMapWindowPoints(0, parent, (POINT *)&rects.window, 2, dpi);
        NtUserMapWindowPoints(hwnd, parent, (POINT *)&rects.client, 2, dpi);
        rects.visible = rects.window;

        if (!(data = get_win_data(hwnd))) continue;
        /* a move since then has passed the rects at this scale */
        if (data->rects_dpi != dpi)
        {
            TRACE("win %p rects at dpi %u -> %u: %s\n", hwnd, data->rects_dpi, dpi, debugstr_window_rects(&rects));
            data->rects = rects;
            data->rects_dpi = dpi;
        }
        release_win_data(data);
    }
    free(children.hwnds);
}


/***********************************************************************
 *              WindowPosChanged   (MACDRV.@)
 */
void macdrv_WindowPosChanged(HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                             const struct window_rects *new_rects, struct window_surface *surface)
{
    BOOL fullscreen = !!(swp_flags & WINE_SWP_FULLSCREEN);
    struct macdrv_thread_data *thread_data;
    struct macdrv_win_data *data;
    unsigned int new_style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    UINT dpi = NtUserGetWinMonitorDpi(hwnd, MDT_RAW_DPI);
    struct window_rects old_rects;
    bool rescaled;

    if (!(data = get_win_data(hwnd))) return;

    thread_data = macdrv_thread_data();

    old_rects = data->rects;
    data->rects = *new_rects;
    rescaled = data->cocoa_window && data->rects_dpi != dpi;
    data->rects_dpi = dpi;

    TRACE("win %p/%p new_rects %s style %08x flags %08x surface %p\n", hwnd, data->cocoa_window,
          debugstr_window_rects(new_rects), new_style, swp_flags, surface);

    if (!data->cocoa_window) goto done;

    if (data->on_screen)
    {
        if ((swp_flags & SWP_HIDEWINDOW) && !(new_style & WS_VISIBLE))
            hide_window(data);
    }

    /* check if we are currently processing an event relevant to this window */
    if (!thread_data || !thread_data->current_event ||
        !data->cocoa_window || thread_data->current_event->window != data->cocoa_window ||
        (thread_data->current_event->type != WINDOW_FRAME_CHANGED &&
         thread_data->current_event->type != WINDOW_DID_UNMINIMIZE))
    {
        sync_window_position(data, swp_flags, &old_rects);
        if (data->cocoa_window)
            set_cocoa_window_properties(data);
    }

    if (new_style & WS_VISIBLE)
    {
        if (data->cocoa_window)
        {
            if (!data->on_screen || (swp_flags & (SWP_FRAMECHANGED|SWP_STATECHANGED)))
                set_cocoa_window_properties(data);

            /* layered windows are not shown until their attributes are set */
            if (!data->on_screen &&
                (data->layered || !(NtUserGetWindowLongW( hwnd, GWL_EXSTYLE ) & WS_EX_LAYERED)))
                show_window(data);
        }
    }

    if (fullscreen || fullscreen != data->fullscreen)
    {
        RECT content;
        CGRect rect = (fullscreen && get_fullscreen_content_rect(&data->rects, &content)) ? cgrect_from_rect(content) : CGRectZero;
        macdrv_set_window_mask(data->cocoa_window, rect);
        data->fullscreen = fullscreen;
    }

done:
    release_win_data(data);

    if (rescaled) update_child_rects(hwnd, dpi);
    if (swp_flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) update_d3dmetal_client_views(hwnd);
    update_remote_layers(hwnd);
    notify_foreign_toplevel(hwnd);

    /* the window may have been shown, hidden, moved or reordered above a
     * client view, or the client view may have moved */
    update_client_overlay(hwnd, true);
}


/***********************************************************************
 *              macdrv_window_close_requested
 *
 * Handler for WINDOW_CLOSE_REQUESTED events.
 */
void macdrv_window_close_requested(HWND hwnd)
{
    HMENU sysmenu;

    if (NtUserGetClassLongW(hwnd, GCL_STYLE) & CS_NOCLOSE)
    {
        TRACE("not closing win %p class style CS_NOCLOSE\n", hwnd);
        return;
    }

    sysmenu = NtUserGetSystemMenu(hwnd, FALSE);
    if (sysmenu)
    {
        UINT state = NtUserThunkedMenuItemInfo(sysmenu, SC_CLOSE, MF_BYCOMMAND,
                                               NtUserGetMenuState, NULL, NULL);
        if (state == 0xFFFFFFFF || (state & (MF_DISABLED | MF_GRAYED)))
        {
            TRACE("not closing win %p menu state 0x%08x\n", hwnd, state);
            return;
        }
    }

    perform_window_command(hwnd, 0, 0, SC_CLOSE, HTCLOSE);
}


/***********************************************************************
 *              macdrv_window_frame_changed
 *
 * Handler for WINDOW_FRAME_CHANGED events.
 */
void macdrv_window_frame_changed(HWND hwnd, const macdrv_event *event)
{
    struct macdrv_win_data *data;
    RECT rect;
    UINT flags = SWP_NOACTIVATE | SWP_NOZORDER;
    int width, height;
    BOOL being_dragged;

    if (!hwnd) return;
    if (!(data = get_win_data(hwnd))) return;
    if (!data->on_screen || data->minimized)
    {
        release_win_data(data);
        return;
    }

    /* Get geometry */

    TRACE("win %p/%p new Cocoa frame %s fullscreen %d in_resize %d\n", hwnd, data->cocoa_window,
          wine_dbgstr_cgrect(event->window_frame_changed.frame),
          event->window_frame_changed.fullscreen, event->window_frame_changed.in_resize);

    rect = rect_from_cgrect(event->window_frame_changed.frame);
    rect = window_rect_from_visible(&data->rects, rect);
    width = rect.right - rect.left;
    height = rect.bottom - rect.top;

    if (data->rects.window.left == rect.left && data->rects.window.top == rect.top)
        flags |= SWP_NOMOVE;
    else
        TRACE("%p moving from (%d,%d) to (%d,%d)\n", hwnd, data->rects.window.left,
              data->rects.window.top, rect.left, rect.top);

    if ((data->rects.window.right - data->rects.window.left == width &&
         data->rects.window.bottom - data->rects.window.top == height) ||
        (IsRectEmpty(&data->rects.window) && width == 1 && height == 1))
        flags |= SWP_NOSIZE;
    else
        TRACE("%p resizing from (%dx%d) to (%dx%d)\n", hwnd, data->rects.window.right - data->rects.window.left,
              data->rects.window.bottom - data->rects.window.top, width, height);

    being_dragged = data->drag_event != NULL;
    release_win_data(data);

    if (event->window_frame_changed.fullscreen)
        flags |= SWP_NOSENDCHANGING;
    if (!(flags & SWP_NOSIZE) || !(flags & SWP_NOMOVE))
    {
        bool send_sizemove = !event->window_frame_changed.in_resize && !being_dragged && !event->window_frame_changed.skip_size_move_loop;
        if (send_sizemove)
            send_message(hwnd, WM_ENTERSIZEMOVE, 0, 0);
        NtUserSetRawWindowPos(hwnd, rect, flags, FALSE);
        if (send_sizemove)
            send_message(hwnd, WM_EXITSIZEMOVE, 0, 0);
    }
}


/***********************************************************************
 *              macdrv_window_got_focus
 */
bool macdrv_window_got_focus(HWND hwnd, bool requested)
{
    unsigned int style = NtUserGetWindowLongW(hwnd, GWL_STYLE);

    if (!hwnd) return false;

    TRACE("win %p enabled %d visible %d style %08x fg %p\n",
          hwnd, NtUserIsWindowEnabled(hwnd), NtUserIsWindowVisible(hwnd), style,
          NtUserGetForegroundWindow());

    /* Wine made this window key because Windows had made it the foreground
     * window or restored it.  Only a foreground that went to the desktop
     * meanwhile, as it does when the application is deactivated, is taken
     * back.  This window in the foreground needs nothing, another one has a
     * request of its own on the way, which makes it the key window, and no
     * foreground at all is a hand-over to a thread that has not activated
     * its window yet. */
    if (requested)
    {
        HWND foreground = NtUserGetForegroundWindow();

        if (foreground != NtUserGetDesktopWindow())
        {
            TRACE("win %p requested by Wine, leaving the foreground with %p\n", hwnd, foreground);
            return true;
        }
    }

    if (!can_window_become_foreground(hwnd))
    {
        TRACE("win %p rejecting focus\n", hwnd);
        return false;
    }

    if (!(style & WS_MINIMIZE))
    {
        TRACE("setting foreground window to %p\n", hwnd);
        NtUserSetForegroundWindowInternal(hwnd);
    }

    return true;
}


/***********************************************************************
 *              macdrv_window_lost_focus
 */
void macdrv_window_lost_focus(HWND hwnd)
{
    HWND foreground = NtUserGetForegroundWindow();
    unsigned int style = NtUserGetWindowLongW(hwnd, GWL_STYLE);

    if (!hwnd) return;

    TRACE("win %p style %08x fg %p\n", hwnd, style, foreground);

    if (hwnd == foreground && (style & (WS_VISIBLE | WS_MINIMIZE)) == WS_VISIBLE)
    {
        send_notify_message(hwnd, WM_CANCELMODE, 0, 0);
        NtUserSetForegroundWindowInternal(NtUserGetDesktopWindow());
    }
}


/***********************************************************************
 *              macdrv_window_maximize_requested
 *
 * Handle a maximize request from Cocoa.
 */
void macdrv_window_maximize_requested(HWND hwnd)
{
    perform_window_command(hwnd, WS_MAXIMIZEBOX, WS_MAXIMIZE, SC_MAXIMIZE, HTMAXBUTTON);
}


/***********************************************************************
 *              macdrv_window_minimize_requested
 *
 * Handle a minimize request from Cocoa.
 */
void macdrv_window_minimize_requested(HWND hwnd)
{
    perform_window_command(hwnd, WS_MINIMIZEBOX, WS_MINIMIZE, SC_MINIMIZE, HTMINBUTTON);
}


/***********************************************************************
 *              macdrv_window_did_unminimize
 *
 * Handler for WINDOW_DID_UNMINIMIZE events.
 */
void macdrv_window_did_unminimize(HWND hwnd)
{
    struct macdrv_win_data *data;
    unsigned int style;

    TRACE("win %p\n", hwnd);

    if (!(data = get_win_data(hwnd))) return;
    if (!data->minimized) goto done;

    style = NtUserGetWindowLongW(hwnd, GWL_STYLE);

    data->minimized = FALSE;
    if ((style & (WS_MINIMIZE | WS_VISIBLE)) == (WS_MINIMIZE | WS_VISIBLE))
    {
        TRACE("restoring win %p/%p\n", hwnd, data->cocoa_window);
        release_win_data(data);
        if (can_window_become_foreground(hwnd))
            NtUserSetForegroundWindowInternal(hwnd);
        NtUserSetActiveWindow(hwnd);
        send_message(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
        return;
    }

    TRACE("not restoring win %p/%p style %08x\n", hwnd, data->cocoa_window, style);

done:
    release_win_data(data);
}


/***********************************************************************
 *              macdrv_window_brought_forward
 *
 * Handler for WINDOW_BROUGHT_FORWARD events.
 */
void macdrv_window_brought_forward(HWND hwnd)
{
    TRACE("win %p\n", hwnd);
    NtUserSetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}


/***********************************************************************
 *              macdrv_window_resize_ended
 *
 * Handler for WINDOW_RESIZE_ENDED events.
 */
void macdrv_window_resize_ended(HWND hwnd)
{
    TRACE("hwnd %p\n", hwnd);
    send_message(hwnd, WM_EXITSIZEMOVE, 0, 0);
}


/***********************************************************************
 *              macdrv_window_restore_requested
 *
 * Handler for WINDOW_RESTORE_REQUESTED events.  This is specifically
 * for restoring from maximized, not from minimized.
 */
void macdrv_window_restore_requested(HWND hwnd, const macdrv_event *event)
{
    if (event->window_restore_requested.keep_frame && hwnd)
    {
        DWORD style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
        struct macdrv_win_data *data;

        if ((style & WS_MAXIMIZE) && (style & WS_VISIBLE) && (data = get_win_data(hwnd)))
        {
            RECT rect = rect_from_cgrect(event->window_restore_requested.frame);
            rect = window_rect_from_visible(&data->rects, rect);
            release_win_data(data);

            NtUserSetRawWindowPos(hwnd, rect, 0, TRUE);
        }
    }

    perform_window_command(hwnd, WS_MAXIMIZE, 0, SC_RESTORE, HTMAXBUTTON);
}


/***********************************************************************
 *              macdrv_window_drag_begin
 *
 * Handler for WINDOW_DRAG_BEGIN events.
 */
void macdrv_window_drag_begin(HWND hwnd, const macdrv_event *event)
{
    DWORD style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    struct macdrv_win_data *data;
    HANDLE drag_event = NULL;
    OBJECT_ATTRIBUTES attr;
    BOOL loop = TRUE;
    MSG msg;

    TRACE("win %p\n", hwnd);

    if (style & (WS_DISABLED | WS_MAXIMIZE | WS_MINIMIZE)) return;
    if (!(style & WS_VISIBLE)) return;

    if (!(data = get_win_data(hwnd))) return;
    if (data->drag_event) goto done;

    InitializeObjectAttributes(&attr, NULL, OBJ_OPENIF, NULL, NULL);
    if (NtCreateEvent(&drag_event, EVENT_ALL_ACCESS, &attr, NotificationEvent, FALSE)) goto done;

    data->drag_event = drag_event;
    release_win_data(data);

    if (!event->window_drag_begin.no_activate && can_window_become_foreground(hwnd) &&
        NtUserGetForegroundWindow() != hwnd)
    {
        /* ask whether the window wants to be activated */
        LRESULT ma = send_message(hwnd, WM_MOUSEACTIVATE, (WPARAM)NtUserGetAncestor(hwnd, GA_ROOT),
                                  MAKELONG(HTCAPTION, WM_LBUTTONDOWN));
        if (ma != MA_NOACTIVATEANDEAT && ma != MA_NOACTIVATE)
        {
            TRACE("setting foreground window to %p\n", hwnd);
            NtUserSetForegroundWindowInternal(hwnd);
        }
    }

    NtUserClipCursor(NULL);
    send_message(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    NtUserReleaseCapture();

    while (loop)
    {
        while (!NtUserPeekMessage(&msg, 0, 0, 0, PM_REMOVE))
        {
            DWORD result = NtUserMsgWaitForMultipleObjectsEx(1, &drag_event, INFINITE, QS_ALLINPUT,
                                                             MWMO_INPUTAVAILABLE);
            if (result == WAIT_OBJECT_0)
            {
                loop = FALSE;
                break;
            }
        }
        if (!loop)
            break;

        if (msg.message == WM_QUIT)
            break;

        if (!NtUserCallMsgFilter(&msg, MSGF_SIZE) && msg.message != WM_KEYDOWN &&
            msg.message != WM_MOUSEMOVE && msg.message != WM_LBUTTONDOWN && msg.message != WM_LBUTTONUP)
        {
            NtUserTranslateMessage(&msg, 0);
            NtUserDispatchMessage(&msg);
        }
    }

    send_message(hwnd, WM_EXITSIZEMOVE, 0, 0);

    TRACE("done\n");

    if ((data = get_win_data(hwnd)))
        data->drag_event = NULL;

done:
    release_win_data(data);
    if (drag_event) NtClose(drag_event);
}


/***********************************************************************
 *              macdrv_window_drag_end
 *
 * Handler for WINDOW_DRAG_END events.
 */
void macdrv_window_drag_end(HWND hwnd)
{
    struct macdrv_win_data *data;

    TRACE("win %p\n", hwnd);

    if (!(data = get_win_data(hwnd))) return;
    if (data->drag_event)
        NtSetEvent(data->drag_event, NULL);
    release_win_data(data);
}


/***********************************************************************
 *              macdrv_reassert_window_position
 *
 * Handler for REASSERT_WINDOW_POSITION events.
 */
void macdrv_reassert_window_position(HWND hwnd)
{
    struct macdrv_win_data *data = get_win_data(hwnd);
    if (data)
    {
        if (data->cocoa_window && data->on_screen)
            sync_window_position(data, SWP_NOZORDER | SWP_NOACTIVATE, NULL);
        release_win_data(data);
    }
}


/***********************************************************************
 *              macdrv_app_quit_requested
 *
 * Handler for APP_QUIT_REQUESTED events.
 */
void macdrv_app_quit_requested(const macdrv_event *event)
{
    struct app_quit_request_params params = {.dispatch = {.callback = app_quit_request_callback}};
    void *ret_ptr;
    ULONG ret_len;

    TRACE("reason %d\n", event->app_quit_requested.reason);

    if (event->app_quit_requested.reason == QUIT_REASON_LOGOUT)
        params.flags = ENDSESSION_LOGOFF;

    KeUserDispatchCallback(&params.dispatch, sizeof(params), &ret_ptr, &ret_len);
}


/***********************************************************************
 *              query_resize_size
 *
 * Handler for QUERY_RESIZE_SIZE query.
 */
bool query_resize_size(HWND hwnd, macdrv_query *query)
{
    struct macdrv_win_data *data = get_win_data(hwnd);
    struct window_rects rects;
    RECT rect;
    int corner;

    if (!data) return false;
    rects = data->rects;
    release_win_data(data);

    rect = rect_from_cgrect(query->resize_size.rect);
    rect = window_rect_from_visible(&rects, rect);

    if (query->resize_size.from_left)
    {
        if (query->resize_size.from_top)
            corner = WMSZ_TOPLEFT;
        else
            corner = WMSZ_BOTTOMLEFT;
    }
    else if (query->resize_size.from_top)
        corner = WMSZ_TOPRIGHT;
    else
        corner = WMSZ_BOTTOMRIGHT;

    if (!send_message(hwnd, WM_SIZING, corner, (LPARAM)&rect)) return false;

    rect = visible_rect_from_window(&rects, rect);
    query->resize_size.rect = cgrect_from_rect(rect);
    return true;
}


/***********************************************************************
 *              query_resize_start
 *
 * Handler for QUERY_RESIZE_START query.
 */
bool query_resize_start(HWND hwnd)
{
    TRACE("hwnd %p\n", hwnd);

    NtUserClipCursor(NULL);

    sync_window_min_max_info(hwnd);
    send_message(hwnd, WM_ENTERSIZEMOVE, 0, 0);

    return true;
}


/***********************************************************************
 *              query_min_max_info
 *
 * Handler for QUERY_MIN_MAX_INFO query.
 */
bool query_min_max_info(HWND hwnd)
{
    TRACE("hwnd %p\n", hwnd);
    sync_window_min_max_info(hwnd);
    return true;
}


/***********************************************************************
 *              init_win_context
 */
void init_win_context(void)
{
    pthread_mutexattr_t attr;

    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&win_data_mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}


/***********************************************************************
 *              DXMT interface
 *
 * DXMT (https://github.com/3Shain/dxmt) and mtld3d (https://github.com/athei/mtld3d)
 * attach a Metal view to a window's client view through a function table exported
 * as "macdrv_functions", using the window data layout that CrossOver provides.
 */
struct dxmt_win_data
{
    HWND                    hwnd;
    WineWindow             *cocoa_window;
    WineContentView        *cocoa_view;         /* unused by the consumers, left NULL as on CrossOver */
    WineContentView        *client_cocoa_view;
    struct macdrv_win_data *data;               /* not part of the DXMT layout */
};

/* The consumers declare the first four fields and read them at these offsets. */
C_ASSERT(offsetof(struct dxmt_win_data, hwnd) == 0);
C_ASSERT(offsetof(struct dxmt_win_data, cocoa_window) == 1 * sizeof(void *));
C_ASSERT(offsetof(struct dxmt_win_data, cocoa_view) == 2 * sizeof(void *));
C_ASSERT(offsetof(struct dxmt_win_data, client_cocoa_view) == 3 * sizeof(void *));

static void cf_client_surface_release(CFAllocatorRef allocator, const void *client_surface)
{
    client_surface_release((struct client_surface *)client_surface);
}

static struct dxmt_win_data *dxmt_get_win_data(HWND hwnd)
{
    struct macdrv_client_surface *surface;
    struct client_surface *client;
    struct macdrv_win_data *data;
    struct dxmt_win_data *ret;

    TRACE("%p\n", hwnd);

    /* Create a client surface on every call, as CrossOver does: the consumers
     * call this only to attach a Metal view to the window, and the surface's
     * cocoa view, which creating it makes the one the window shows, is where
     * that view goes. Create it before taking the window data, which creating
     * it takes as well. */
    if (!(client = macdrv_CreateClientSurface(hwnd, 0, FALSE))) return NULL;
    surface = impl_from_client_surface(client);

    if (!(data = get_win_data(hwnd)))
    {
        client_surface_release(client);
        return NULL;
    }
    if (!(ret = calloc(1, sizeof(*ret))))
    {
        release_win_data(data);
        client_surface_release(client);
        return NULL;
    }

    /* Let WineMetalLayer, and mtld3d, find the surface from its cocoa view. */
    macdrv_set_view_d3dmetal_client_surface(surface->cocoa_view, client);

    /* The window data keeps the reference until macdrv_DestroyWindow. */
    if (!data->d3dmetal_client_surfaces)
    {
        static const CFArrayCallBacks callbacks = { .release = cf_client_surface_release };
        data->d3dmetal_client_surfaces = CFArrayCreateMutable(NULL, 0, &callbacks);
    }
    CFArrayAppendValue(data->d3dmetal_client_surfaces, client);
    d3dmetal_surface_count++;

    /* A window shown or hidden on another thread since the surface was
     * created had its views checked without this one. Check it now that the
     * window data holds it, and take the window data again for the caller,
     * as long as it still holds the surface. */
    release_win_data(data);
    update_client_view_hidden(hwnd, surface, true);
    if (!(data = get_surface_win_data(hwnd, surface, true)))
    {
        free(ret);
        return NULL;
    }

    ret->hwnd = data->hwnd;
    ret->cocoa_window = data->cocoa_window;
    ret->client_cocoa_view = surface->cocoa_view;
    ret->data = data;
    return ret;
}

/***********************************************************************
 *              is_d3dmetal_client_view_presenting
 *
 * Whether the window's client view is the cocoa view of a client surface
 * created through macdrv_functions that has presented a frame and still
 * holds a Metal view, one that DXMT or mtld3d has not released. Until the
 * first frame the Metal layer shows only its black background, which would
 * cover what the window draws with GDI before. The caller holds the window
 * data.
 */
static bool is_d3dmetal_client_view_presenting(struct macdrv_win_data *data)
{
    struct macdrv_client_surface *surface = get_d3dmetal_client_view_surface(data);

    return surface && surface->presented && macdrv_view_has_metal_view(data->client_view);
}

/***********************************************************************
 *              is_client_view_presenting
 *
 * Whether the window's client view shows frames that a window surface flush
 * must not hide: those of DXMT or mtld3d, of a Vulkan surface that has
 * presented and still has a swapchain, or of an OpenGL context that still
 * exists, also when it is current on no thread, since programs make it
 * current only while they draw. win32u leaves out the contexts of wined3d and
 * formats without a back buffer. There is no time limit, since a program may
 * present only when its picture changes. A window drawn through
 * UpdateLayeredWindow shows its bitmap instead of the frames of Vulkan and
 * OpenGL. The caller holds the window data.
 */
bool is_client_view_presenting(struct macdrv_win_data *data)
{
    struct macdrv_client_surface *surface = data->client_surface;

    if (data->client_view && surface->presented && !data->ulw_layered &&
        (surface->client.swapchains || surface->client.context)) return true;
    return is_d3dmetal_client_view_presenting(data);
}

/* The client surface created through macdrv_functions whose cocoa view is
 * the window's client view, if any. The caller holds the window data. */
static struct macdrv_client_surface *get_d3dmetal_client_view_surface(const struct macdrv_win_data *data)
{
    CFIndex i, count;

    if (!data->client_view || !data->d3dmetal_client_surfaces) return NULL;

    count = CFArrayGetCount(data->d3dmetal_client_surfaces);
    for (i = 0; i < count; i++)
    {
        struct client_surface *client = (struct client_surface *)CFArrayGetValueAtIndex(data->d3dmetal_client_surfaces, i);
        struct macdrv_client_surface *surface = impl_from_client_surface(client);

        if (surface->cocoa_view == data->client_view) return surface;
    }
    return NULL;
}

static void dxmt_release_win_data(struct dxmt_win_data *win_data)
{
    if (!win_data) return;
    release_win_data(win_data->data);
    free(win_data);
}

static WineWindow *dxmt_get_cocoa_window(HWND hwnd, BOOL require_on_screen)
{
    return macdrv_get_cocoa_window(hwnd, require_on_screen);
}

static void dxmt_init_display_devices(BOOL force)
{
    TRACE("%d - no-op\n", force);
}

struct find_client_surface_ctx
{
    const void *client;
    BOOL        found;
};

static void find_client_surface(const void *key, const void *value, void *context)
{
    const struct macdrv_win_data *data = value;
    struct find_client_surface_ctx *ctx = context;

    if (!ctx->found && data->d3dmetal_client_surfaces &&
        CFArrayContainsValue(data->d3dmetal_client_surfaces,
                             CFRangeMake(0, CFArrayGetCount(data->d3dmetal_client_surfaces)), ctx->client))
        ctx->found = TRUE;
}

/***********************************************************************
 *              macdrv_client_surface_presented
 *
 * Handler for CLIENT_SURFACE_PRESENTED events, which WineMetalLayer posts
 * when a Metal layer outside Wine takes a drawable from a client surface
 * created through macdrv_functions.
 */
void macdrv_client_surface_presented(const macdrv_event *event)
{
    struct find_client_surface_ctx ctx = { event->client_surface_presented.client_surface, FALSE };
    struct client_surface *client = event->client_surface_presented.client_surface;
    bool update = false;
    HWND hwnd = NULL;

    TRACE("client_surface %p\n", client);

    /* The event carries a bare pointer, and macdrv_DestroyWindow may have
     * released the surface since it was posted. Only present a surface that
     * the data of some window of this process still holds, which covers
     * swapchains on child windows, and keep a reference on it across the
     * present, which takes win32u's surface lock and then the window data,
     * so the window data must not be held then. */
    pthread_mutex_lock(&win_data_mutex);
    if (win_datas) CFDictionaryApplyFunction(win_datas, find_client_surface, &ctx);
    if (ctx.found)
    {
        struct macdrv_client_surface *surface = impl_from_client_surface(client);

        client_surface_add_ref(client);
        /* the event comes from a frame, see is_d3dmetal_client_view_presenting */
        update = !surface->presented;
        surface->presented = true;
        hwnd = client->hwnd;
    }
    pthread_mutex_unlock(&win_data_mutex);

    if (!ctx.found)
    {
        TRACE("client_surface %p is gone\n", client);
        return;
    }
    client_surface_present(client);
    client_surface_release(client);

    /* a view that starts to show frames goes into the client overlay */
    if (update) update_client_overlay(hwnd, false);
}

/***********************************************************************
 *              macdrv_create_remote_metal_layer
 *
 * For DXMT: a CAMetalLayer whose picture shows at the client area of hwnd,
 * hosted by the process of the window's toplevel as for OpenGL and Vulkan
 * (macdrv_create_remote_layer), for a window that can_show_client_view
 * rules out, as a window of another process or a child in a toplevel of
 * another process is. NULL for any other window, which the views of
 * macdrv_functions serve, and on failure. The layer lives as long as
 * *swapchain, which macdrv_release_remote_metal_layer releases.
 */
__attribute__((visibility("default"))) CAMetalLayer *macdrv_create_remote_metal_layer(HWND hwnd, WineMetalSwapChain_id *swapchain)
{
    TRACE("%p\n", hwnd);

    *swapchain = NULL;
    if (can_show_client_view(hwnd)) return NULL;
    if (!(*swapchain = create_remote_swapchain(hwnd, true))) return NULL;
    return macdrv_swapchain_get_layer(*swapchain);
}

__attribute__((visibility("default"))) void macdrv_release_remote_metal_layer(WineMetalSwapChain_id swapchain)
{
    TRACE("%p\n", swapchain);

    macdrv_destroy_swapchain(swapchain);
}

struct macdrv_functions_table
{
    void                   (*init_display_devices)(BOOL);
    struct dxmt_win_data  *(*get_win_data)(HWND);
    void                   (*release_win_data)(struct dxmt_win_data *);
    WineWindow            *(*get_cocoa_window)(HWND, BOOL);
    MTLDevice_id           (*create_metal_device)(void);
    void                   (*release_metal_device)(MTLDevice_id);
    WineMetalView         *(*view_create_metal_view)(WineContentView *, MTLDevice_id);
    CAMetalLayer          *(*view_get_metal_layer)(WineMetalView *);
    void                   (*view_release_metal_view)(WineMetalView *);
    void                   (*on_main_thread)(void *);
};

/* The consumers declare these ten entries in this order and read nothing past
 * them. CrossOver's table has more entries after on_main_thread, which only
 * D3DMetal uses. */
C_ASSERT(offsetof(struct macdrv_functions_table, get_win_data) == 1 * sizeof(void *));
C_ASSERT(offsetof(struct macdrv_functions_table, on_main_thread) == 9 * sizeof(void *));
C_ASSERT(sizeof(struct macdrv_functions_table) == 10 * sizeof(void *));

__attribute__((visibility("default"))) const struct macdrv_functions_table macdrv_functions =
{
    dxmt_init_display_devices,
    dxmt_get_win_data,
    dxmt_release_win_data,
    dxmt_get_cocoa_window,
    macdrv_create_metal_device,
    macdrv_release_metal_device,
    macdrv_view_create_metal_view,
    macdrv_view_get_metal_layer,
    macdrv_view_release_metal_view,
    macdrv_run_on_main_thread,
};
