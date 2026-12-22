/* Focus & EV-key handoff for window-manager-less camera X11 environment. */
#include "nxui_internal.h"

/* The camera runs without a window manager: an XSetInputFocus taken by this
 * panel is never taken back by anyone else. Camera menu navigation (jog wheel
 * and arrow keys) arrives as X KeyPress, which is delivered only to the focus
 * window, so the panel has to record the previous focus and hand it back when
 * it closes. Otherwise the native menu looks like its keys stopped working. */
Window prev_focus, camera_focus;
int prev_revert = RevertToPointerRoot;
int focus_saved, focus_restored, panel_unmapped;
int focus_pending;            /* 1 = 窗口已画，正等用户松开 EV 键后再抢焦点 */
long long focus_pending_at;
KeyCode ev_keycode;           /* 机身 EV 键（XF86Reload = keycode 181） */
int ev_pressed_here;

int ignore_xerror(Display *dpy, XErrorEvent *ev) {
    (void)dpy;
    (void)ev;
    return 0;
}

int ev_key_is_down(void) {
    char kmap[32];
    if (!display || !ev_keycode) return 0;
    XQueryKeymap(display, kmap);
    return (kmap[ev_keycode >> 3] & (1 << (ev_keycode & 7))) != 0;
}

void forward_ev_release(void) {
    XErrorHandler old;
    XKeyEvent kev;
    Window target = prev_focus;
    if (!display || !ev_keycode) return;
    if (target == None || target == PointerRoot || target == window)
        target = (camera_focus != None && camera_focus != PointerRoot && camera_focus != window)
                 ? camera_focus : None;
    if (target == None) return;
    memset(&kev, 0, sizeof kev);
    kev.type = KeyRelease;
    kev.display = display;
    kev.window = target;
    kev.root = RootWindow(display, screen);
    kev.subwindow = None;
    kev.time = CurrentTime;
    kev.same_screen = True;
    kev.keycode = ev_keycode;
    old = XSetErrorHandler(ignore_xerror);
    XSendEvent(display, target, False, KeyReleaseMask, (XEvent *)&kev);
    XFlush(display);
    XSetErrorHandler(old);
    fprintf(stderr, "FOCUS forward_ev_release win=0x%lx code=%u\n",
            (unsigned long)target, (unsigned)ev_keycode);
}

void save_focus(void) {
    XErrorHandler old;
    Window got = None;
    int revert = RevertToPointerRoot;
    if (!display) return;
    old = XSetErrorHandler(ignore_xerror);
    XGetInputFocus(display, &got, &revert);
    XSetErrorHandler(old);
    /* 绝不用自己的窗口、None 或 PointerRoot 覆盖已记下的原厂相机窗口 ID，
     * 否则常驻唤醒后再关闭时把焦点还给 PointerRoot 会导致机身按键全部失效。 */
    if (got != None && got != PointerRoot && got != window) {
        prev_focus = got;
        camera_focus = got;
        prev_revert = revert;
    } else if (camera_focus != None && camera_focus != PointerRoot && camera_focus != window) {
        prev_focus = camera_focus;
    } else {
        prev_focus = got;
        prev_revert = revert;
    }
    focus_saved = 1;
    focus_restored = 0;
    ev_pressed_here = 0;
    fprintf(stderr, "FOCUS save got=0x%lx use=0x%lx\n",
            (unsigned long)got, (unsigned long)prev_focus);
}

/* 抢焦点前检查机身 EV 键（XF86Reload）是否还按着：
 * 面板常驻 60-90ms 秒唤时用户大拇指往往还按在 EV+WiFi / EV+EV 的 EV 键上，
 * 若立刻抢焦点，EV 松手时的 KeyRelease 会落到 nxui 而 di-camera-app 永远收不到，
 * 导致 di-camera-app 永久卡在 EV_State（所有按键和触屏失效，日志报
 * "disable key event: set ev state"）。所以先画窗显示，等 EV 松开（通常 50-150ms）
 * 再把焦点切给 nxui，让原厂正常收到硬件 KeyRelease(EV)。 */
void take_focus_or_defer(void) {
    if (!display) return;
    if (ev_key_is_down()) {
        focus_pending = 1;
        focus_pending_at = now_ms();
        fprintf(stderr, "FOCUS defer (EV keycode=%u held)\n", (unsigned)ev_keycode);
        return;
    }
    focus_pending = 0;
    XSetInputFocus(display, window, RevertToPointerRoot, CurrentTime);
    XFlush(display);
}

void poll_deferred_focus(void) {
    if (!focus_pending || panel_unmapped || !display) return;
    if (!ev_key_is_down() || now_ms() - focus_pending_at >= 600) {
        int timed_out = ev_key_is_down();
        focus_pending = 0;
        if (timed_out) forward_ev_release();
        XSetInputFocus(display, window, RevertToPointerRoot, CurrentTime);
        XFlush(display);
        fprintf(stderr, "FOCUS acquired after=%lldms timeout=%d\n",
                now_ms() - focus_pending_at, timed_out);
    }
}

void restore_focus(void) {
    XErrorHandler old;
    Window target;
    focus_pending = 0;
    if (!display || !focus_saved || focus_restored) return;
    focus_restored = 1;
    target = prev_focus;
    if (target == None || target == PointerRoot || target == window)
        target = (camera_focus != None && camera_focus != PointerRoot && camera_focus != window)
                 ? camera_focus : PointerRoot;
    old = XSetErrorHandler(ignore_xerror);
    /* The previous window may be gone (an entry script may have killed the old
     * menu). Fall back to PointerRoot so key events still follow the pointer
     * instead of being dropped. */
    XSetInputFocus(display, target, prev_revert, CurrentTime);
    XSync(display, False);
    XSetErrorHandler(old);
    fprintf(stderr, "FOCUS restore=0x%lx\n", (unsigned long)target);
}
