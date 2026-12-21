/*
 * nx_hist.c — Real-time pre-capture luma histogram overlay for Samsung NX500.
 *
 * - Read-only /dev/mem NV12 Y-plane sampling (4x4 stride, row-by-row burst memcpy)
 * - Zero-header X11 via dlopen("/usr/lib/libX11.so.6")
 * - Passive non-focus-stealing compositor overlay (_NET_WM_WINDOW_TYPE_NOTIFICATION,
 *   _NET_WM_STATE_ABOVE, WM_HINTS.input=0, _NET_WM_WINDOW_OPACITY)
 * - Touch drag anywhere + quick-tap to cycle 4 corners + position persistence
 * - Batched XFillRectangles rendering into double-buffered Pixmap
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef NX_ZIG_GLIBC213_COMPAT
extern int __xstat(int ver, const char *path, struct stat *buf);
extern int __lxstat(int ver, const char *path, struct stat *buf);
extern int __fxstat(int ver, int fd, struct stat *buf);
int stat(const char *path, struct stat *buf) { return __xstat(3, path, buf); }
int lstat(const char *path, struct stat *buf) { return __lxstat(3, path, buf); }
int fstat(int fd, struct stat *buf) { return __fxstat(3, fd, buf); }
#endif

/* ---- NX500 NV12 /dev/mem layout ---- */
#define FRAME_W     720
#define FRAME_H     480
#define STEP_Y      4
#define STEP_X      4
#define SAMP_ROWS   (FRAME_H / STEP_Y)
#define Y_BYTES     (FRAME_W * FRAME_H)
#define MMAP_BYTES  (Y_BYTES + 4096)

static const off_t s_nx500_addrs[4] = {
    0xbbaea500,
    0xbbb68e00,
    0xbbbe7700,
    0xbba6bc00,
};

/* ---- Overlay geometry ---- */
#define WIN_W       200
#define WIN_H       80
#define PLOT_X      4
#define PLOT_Y      18
#define PLOT_W      192   /* 64 bins * 3 px */
#define PLOT_H      56
#define MARGIN_X    12
#define MARGIN_Y    46

#define DEFAULT_POS_FILE "/mnt/mmc/nx-ks/hist.pos"

/* ---- Minimal 32-bit ARM Xlib ABI ---- */
typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef unsigned long Drawable;
typedef unsigned long Pixmap;
typedef unsigned long Colormap;
typedef unsigned long Atom;
typedef struct _XGC *GC;
typedef int Bool;
typedef int Status;

typedef struct {
    unsigned long pixel;
    unsigned short red, green, blue;
    char flags;
    char pad;
} XColor;

typedef struct {
    short x, y;
    unsigned short width, height;
} XRectangle;

typedef struct {
    int width, height;
    int xoffset;
    int format;
    char *data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
} XImageHead;

/* Standard 32-bit ARM layout shared by XButtonEvent (4/5) and XMotionEvent (6) */
typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    Window root;
    Window subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    unsigned int button;
    Bool same_screen;
} XPtrEvent;

typedef union {
    int type;
    XPtrEvent ptr;
    long pad[24];
} XEventBuf;

#define False               0
#define True                1
#define PropModeReplace     0
#define StaticGravity       10
#define ButtonPress         4
#define ButtonRelease       5
#define MotionNotify        6
#define Expose              12
#define ButtonPressMask     (1L << 2)
#define ButtonReleaseMask   (1L << 3)
#define Button1MotionMask   (1L << 8)
#define ExposureMask        (1L << 15)

typedef Display *(*fn_XOpenDisplay)(const char *);
typedef int (*fn_XCloseDisplay)(Display *);
typedef int (*fn_XDefaultScreen)(Display *);
typedef int (*fn_XConnectionNumber)(Display *);
typedef Window (*fn_XRootWindow)(Display *, int);
typedef Colormap (*fn_XDefaultColormap)(Display *, int);
typedef int (*fn_XDefaultDepth)(Display *, int);
typedef unsigned long (*fn_XBlackPixel)(Display *, int);
typedef unsigned long (*fn_XWhitePixel)(Display *, int);
typedef Status (*fn_XAllocNamedColor)(Display *, Colormap, const char *, XColor *, XColor *);
typedef Window (*fn_XCreateSimpleWindow)(Display *, Window, int, int, unsigned int, unsigned int,
                                         unsigned int, unsigned long, unsigned long);
typedef int (*fn_XDestroyWindow)(Display *, Window);
typedef int (*fn_XStoreName)(Display *, Window, const char *);
typedef Atom (*fn_XInternAtom)(Display *, const char *, Bool);
typedef int (*fn_XChangeProperty)(Display *, Window, Atom, Atom, int, int, const unsigned char *, int);
typedef int (*fn_XMoveResizeWindow)(Display *, Window, int, int, unsigned int, unsigned int);
typedef int (*fn_XSelectInput)(Display *, Window, long);
typedef int (*fn_XMapRaised)(Display *, Window);
typedef int (*fn_XUnmapWindow)(Display *, Window);
typedef Status (*fn_XWithdrawWindow)(Display *, Window, int);
typedef int (*fn_XGetWindowProperty)(Display *, Window, Atom, long, long, Bool, Atom,
                                     Atom *, int *, unsigned long *, unsigned long *, unsigned char **);
typedef int (*fn_XFree)(void *);
typedef Status (*fn_XFetchName)(Display *, Window, char **);
typedef int (*XErrorHandler)(Display *, void *);
typedef XErrorHandler (*fn_XSetErrorHandler)(XErrorHandler);
typedef XImageHead *(*fn_XGetImage)(Display *, Drawable, int, int, unsigned int, unsigned int,
                                    unsigned long, int);
typedef int (*fn_XDestroyImage)(XImageHead *);
typedef Pixmap (*fn_XCreatePixmap)(Display *, Drawable, unsigned int, unsigned int, unsigned int);
typedef int (*fn_XFreePixmap)(Display *, Pixmap);
typedef GC (*fn_XCreateGC)(Display *, Drawable, unsigned long, void *);
typedef int (*fn_XFreeGC)(Display *, GC);
typedef int (*fn_XSetGraphicsExposures)(Display *, GC, Bool);
typedef int (*fn_XSetForeground)(Display *, GC, unsigned long);
typedef int (*fn_XFillRectangle)(Display *, Drawable, GC, int, int, unsigned int, unsigned int);
typedef int (*fn_XFillRectangles)(Display *, Drawable, GC, XRectangle *, int);
typedef int (*fn_XDrawRectangle)(Display *, Drawable, GC, int, int, unsigned int, unsigned int);
typedef int (*fn_XDrawLine)(Display *, Drawable, GC, int, int, int, int);
typedef int (*fn_XCopyArea)(Display *, Drawable, Drawable, GC, int, int, unsigned int, unsigned int, int, int);
typedef int (*fn_XFlush)(Display *);
typedef int (*fn_XSync)(Display *, Bool);
typedef int (*fn_XPending)(Display *);
typedef int (*fn_XNextEvent)(Display *, void *);

struct x11_api {
    void *lib;
    fn_XOpenDisplay          XOpenDisplay;
    fn_XCloseDisplay         XCloseDisplay;
    fn_XDefaultScreen        XDefaultScreen;
    fn_XConnectionNumber     XConnectionNumber;
    fn_XRootWindow           XRootWindow;
    fn_XDefaultColormap      XDefaultColormap;
    fn_XDefaultDepth         XDefaultDepth;
    fn_XBlackPixel           XBlackPixel;
    fn_XWhitePixel           XWhitePixel;
    fn_XAllocNamedColor      XAllocNamedColor;
    fn_XCreateSimpleWindow   XCreateSimpleWindow;
    fn_XDestroyWindow        XDestroyWindow;
    fn_XStoreName            XStoreName;
    fn_XInternAtom           XInternAtom;
    fn_XChangeProperty       XChangeProperty;
    fn_XMoveResizeWindow     XMoveResizeWindow;
    fn_XSelectInput          XSelectInput;
    fn_XMapRaised            XMapRaised;
    fn_XUnmapWindow          XUnmapWindow;
    fn_XWithdrawWindow       XWithdrawWindow;
    fn_XGetWindowProperty    XGetWindowProperty;
    fn_XFree                 XFree;
    fn_XFetchName            XFetchName;
    fn_XSetErrorHandler      XSetErrorHandler;
    fn_XGetImage             XGetImage;
    fn_XDestroyImage         XDestroyImage;
    fn_XCreatePixmap         XCreatePixmap;
    fn_XFreePixmap           XFreePixmap;
    fn_XCreateGC             XCreateGC;
    fn_XFreeGC               XFreeGC;
    fn_XSetGraphicsExposures XSetGraphicsExposures;
    fn_XSetForeground        XSetForeground;
    fn_XFillRectangle        XFillRectangle;
    fn_XFillRectangles       XFillRectangles;
    fn_XDrawRectangle        XDrawRectangle;
    fn_XDrawLine             XDrawLine;
    fn_XCopyArea             XCopyArea;
    fn_XFlush                XFlush;
    fn_XSync                 XSync;
    fn_XPending              XPending;
    fn_XNextEvent            XNextEvent;
};

static struct x11_api X;

static int load_x11(void)
{
    X.lib = dlopen("/usr/lib/libX11.so.6", RTLD_NOW);
    if (!X.lib) X.lib = dlopen("libX11.so.6", RTLD_NOW);
    if (!X.lib) {
        fprintf(stderr, "nx-hist: dlopen(libX11.so.6) failed: %s\n", dlerror());
        return 0;
    }
#define LOAD_SYM(name) do { \
    X.name = (fn_##name)dlsym(X.lib, #name); \
    if (!X.name) { fprintf(stderr, "nx-hist: missing symbol %s\n", #name); return 0; } \
} while (0)
    LOAD_SYM(XOpenDisplay);
    LOAD_SYM(XCloseDisplay);
    LOAD_SYM(XDefaultScreen);
    LOAD_SYM(XConnectionNumber);
    LOAD_SYM(XRootWindow);
    LOAD_SYM(XDefaultColormap);
    LOAD_SYM(XDefaultDepth);
    LOAD_SYM(XBlackPixel);
    LOAD_SYM(XWhitePixel);
    LOAD_SYM(XAllocNamedColor);
    LOAD_SYM(XCreateSimpleWindow);
    LOAD_SYM(XDestroyWindow);
    LOAD_SYM(XStoreName);
    LOAD_SYM(XInternAtom);
    LOAD_SYM(XChangeProperty);
    LOAD_SYM(XMoveResizeWindow);
    LOAD_SYM(XSelectInput);
    LOAD_SYM(XMapRaised);
    LOAD_SYM(XUnmapWindow);
    LOAD_SYM(XWithdrawWindow);
    LOAD_SYM(XGetWindowProperty);
    LOAD_SYM(XFree);
    LOAD_SYM(XFetchName);
    LOAD_SYM(XSetErrorHandler);
    LOAD_SYM(XGetImage);
    X.XDestroyImage = (fn_XDestroyImage)dlsym(X.lib, "XDestroyImage");
    LOAD_SYM(XCreatePixmap);
    LOAD_SYM(XFreePixmap);
    LOAD_SYM(XCreateGC);
    LOAD_SYM(XFreeGC);
    LOAD_SYM(XSetGraphicsExposures);
    LOAD_SYM(XSetForeground);
    LOAD_SYM(XFillRectangle);
    LOAD_SYM(XFillRectangles);
    LOAD_SYM(XDrawRectangle);
    LOAD_SYM(XDrawLine);
    LOAD_SYM(XCopyArea);
    LOAD_SYM(XFlush);
    LOAD_SYM(XSync);
    LOAD_SYM(XPending);
    LOAD_SYM(XNextEvent);
#undef LOAD_SYM
    return 1;
}

/* ---- Signal handling ---- */
static volatile sig_atomic_t s_running = 1;

static int ignore_xerror(Display *d, void *e)
{
    (void)d;
    (void)e;
    return 0;
}

static void on_signal(int sig)
{
    (void)sig;
    s_running = 0;
}

static long long now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000000LL + (long long)tv.tv_usec;
}

/* ---- Position helpers & persistence ---- */
static void clamp_pos(int *x, int *y)
{
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x > FRAME_W - WIN_W) *x = FRAME_W - WIN_W;
    if (*y > FRAME_H - WIN_H) *y = FRAME_H - WIN_H;
}

static void corner_coords(int idx, int *x, int *y)
{
    switch (idx & 3) {
        case 0: /* tr */ *x = FRAME_W - WIN_W - MARGIN_X; *y = MARGIN_Y; break;
        case 1: /* br */ *x = FRAME_W - WIN_W - MARGIN_X; *y = FRAME_H - WIN_H - MARGIN_Y; break;
        case 2: /* bl */ *x = MARGIN_X;                   *y = FRAME_H - WIN_H - MARGIN_Y; break;
        default:/* tl */ *x = MARGIN_X;                   *y = MARGIN_Y; break;
    }
}

static int nearest_corner(int x, int y)
{
    int best = 0;
    long best_d = 1L << 30;
    for (int i = 0; i < 4; i++) {
        int cx, cy;
        corner_coords(i, &cx, &cy);
        long dx = (long)(x - cx);
        long dy = (long)(y - cy);
        long d = dx * dx + dy * dy;
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

static int load_pos_file(const char *path, int *x, int *y)
{
    if (!path || !path[0]) return 0;
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    int rx = 0, ry = 0;
    int ok = (fscanf(fp, "%d %d", &rx, &ry) == 2);
    fclose(fp);
    if (!ok) return 0;
    clamp_pos(&rx, &ry);
    *x = rx;
    *y = ry;
    return 1;
}

static void save_pos_file(const char *path, int x, int y)
{
    if (!path || !path[0]) return;
    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        size_t dlen = (size_t)(slash - path);
        if (dlen < 256) {
            char dir[256];
            memcpy(dir, path, dlen);
            dir[dlen] = '\0';
            mkdir(dir, 0755);
        }
    }
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "%d %d\n", x, y);
    fclose(fp);
}

/* ---- Tiny 5x7 bitmap font (batched via XFillRectangles) ---- */
static const uint8_t *glyph_5x7(char c)
{
    static const uint8_t g_0[7] = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E};
    static const uint8_t g_1[7] = {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E};
    static const uint8_t g_2[7] = {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F};
    static const uint8_t g_3[7] = {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E};
    static const uint8_t g_4[7] = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02};
    static const uint8_t g_5[7] = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E};
    static const uint8_t g_6[7] = {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E};
    static const uint8_t g_7[7] = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08};
    static const uint8_t g_8[7] = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E};
    static const uint8_t g_9[7] = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C};
    static const uint8_t g_H[7] = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const uint8_t g_I[7] = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E};
    static const uint8_t g_L[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const uint8_t g_O[7] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const uint8_t g_P[7] = {0x19,0x1A,0x02,0x04,0x08,0x0B,0x13};
    static const uint8_t g_sp[7] = {0,0,0,0,0,0,0};

    switch (c) {
        case '0': return g_0;
        case '1': return g_1;
        case '2': return g_2;
        case '3': return g_3;
        case '4': return g_4;
        case '5': return g_5;
        case '6': return g_6;
        case '7': return g_7;
        case '8': return g_8;
        case '9': return g_9;
        case 'H': return g_H;
        case 'I': return g_I;
        case 'L': return g_L;
        case 'O': return g_O;
        case '%': return g_P;
        default:  return g_sp;
    }
}

static void draw_text_batched(Display *dpy, Drawable drw, GC gc, int x, int y, const char *s)
{
    XRectangle rects[256];
    int n = 0;
    for (; *s; s++, x += 6) {
        const uint8_t *g = glyph_5x7(*s);
        for (int row = 0; row < 7; row++) {
            uint8_t bits = g[row];
            for (int col = 0; col < 5; col++) {
                if ((bits & (1u << (4 - col))) && n < 256) {
                    rects[n].x = (short)(x + col);
                    rects[n].y = (short)(y + row);
                    rects[n].width = 1;
                    rects[n].height = 1;
                    n++;
                }
            }
        }
    }
    if (n > 0) {
        X.XFillRectangles(dpy, drw, gc, rects, n);
    }
}

/* ---- X11 color & passive overlay setup ---- */
static unsigned long alloc_color(Display *dpy, int scr, const char *hex, unsigned long fallback)
{
    XColor sc, ex;
    if (X.XAllocNamedColor(dpy, X.XDefaultColormap(dpy, scr), hex, &sc, &ex)) {
        return sc.pixel;
    }
    return fallback;
}

static Atom s_atom_normal_hints;
static Atom s_atom_size_hints;
static Atom s_atom_opacity;

static void set_overlay_opacity(Display *dpy, Window win, int alpha_pct)
{
    Atom cardinal = 6;
    unsigned long opacity = (unsigned long)(((uint64_t)alpha_pct * 0xFFFFFFFFULL) / 100ULL);
    X.XChangeProperty(dpy, win, s_atom_opacity, cardinal, 32,
                      PropModeReplace, (const unsigned char *)&opacity, 1);
}

static void move_overlay(Display *dpy, Window win, int x, int y, int w, int h)
{
    long geom[18] = {
        1 | 2 | 4 | 8 | 16 | 32 | 256 | 512,
        x, y, w, h, w, h, w, h, 0, 0, 0, 0, 0, 0, w, h, StaticGravity
    };
    X.XChangeProperty(dpy, win, s_atom_normal_hints, s_atom_size_hints,
                      32, PropModeReplace, (const unsigned char *)geom, 18);
    X.XMoveResizeWindow(dpy, win, x, y, (unsigned int)w, (unsigned int)h);
}

static void configure_passive_overlay(Display *dpy, Window win, int x, int y, int w, int h, int alpha_pct)
{
    Atom cardinal = 6;
    Atom atom_t = 4;
    unsigned long opacity = (unsigned long)(((uint64_t)alpha_pct * 0xFFFFFFFFULL) / 100ULL);
    unsigned long bypass = 2; /* keep compositor active for opacity */
    unsigned long wm_hints[9] = { 1, 0, 0, 0, 0, 0, 0, 0, 0 }; /* InputHint, input=False */
    unsigned long motif[5] = { 2, 0, 0, 0, 0 }; /* borderless */
    Atom wtype = X.XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
    Atom states[3] = {
        X.XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False),
        X.XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False),
        X.XInternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", False),
    };

    s_atom_normal_hints = X.XInternAtom(dpy, "WM_NORMAL_HINTS", False);
    s_atom_size_hints   = X.XInternAtom(dpy, "WM_SIZE_HINTS", False);
    s_atom_opacity      = X.XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", False);

    X.XStoreName(dpy, win, "NX-Hist");
    X.XChangeProperty(dpy, win, X.XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False),
                      atom_t, 32, PropModeReplace, (const unsigned char *)&wtype, 1);
    X.XChangeProperty(dpy, win, X.XInternAtom(dpy, "_NET_WM_STATE", False),
                      atom_t, 32, PropModeReplace, (const unsigned char *)states, 3);
    X.XChangeProperty(dpy, win, X.XInternAtom(dpy, "_NET_WM_BYPASS_COMPOSITOR", False),
                      cardinal, 32, PropModeReplace, (const unsigned char *)&bypass, 1);
    X.XChangeProperty(dpy, win, X.XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", False),
                      cardinal, 32, PropModeReplace, (const unsigned char *)&opacity, 1);

    Atom a_wm_hints = X.XInternAtom(dpy, "WM_HINTS", False);
    X.XChangeProperty(dpy, win, a_wm_hints, a_wm_hints,
                      32, PropModeReplace, (const unsigned char *)wm_hints, 9);
    Atom a_motif = X.XInternAtom(dpy, "_MOTIF_WM_HINTS", False);
    X.XChangeProperty(dpy, win, a_motif, a_motif,
                      32, PropModeReplace, (const unsigned char *)motif, 5);

    move_overlay(dpy, win, x, y, w, h);
}

static Window get_active_window(Display *dpy, Window root, Atom a_active)
{
    Atom type = 0;
    int format = 0;
    unsigned long n = 0, left = 0;
    unsigned char *data = NULL;
    Window w = 0;
    if (X.XGetWindowProperty(dpy, root, a_active, 0, 1, False, 33 /* XA_WINDOW */,
                             &type, &format, &n, &left, &data) == 0 && data) {
        if (format == 32 && n == 1) w = *(unsigned long *)data;
        X.XFree(data);
    }
    return w;
}

static void destroy_ximage(XImageHead *img)
{
    if (!img) return;
    if (X.XDestroyImage) {
        X.XDestroyImage(img);
    } else {
        free(img->data);
        X.XFree(img);
    }
}

static int probe_osd_lines(Display *dpy, Window target,
                           int *out_depth, int *out_bpp,
                           int *out_alpha_pct, int *out_rgb_pct)
{
    static const int ys[3] = { 140, 240, 340 };
    const int sx = 120, sw = 480;
    int alpha_nz = 0, rgb_nz = 0, total = 0;
    *out_depth = 0;
    *out_bpp = 0;

    for (int i = 0; i < 3; i++) {
        XImageHead *img = X.XGetImage(dpy, target, sx, ys[i], (unsigned int)sw, 1,
                                      0xFFFFFFFFUL, 2 /* ZPixmap */);
        if (!img) return 0;
        *out_depth = img->depth;
        *out_bpp = img->bits_per_pixel;
        if (img->data && img->bits_per_pixel == 32) {
            const unsigned char *p = (const unsigned char *)img->data;
            for (int x = 0; x < sw; x++) {
                unsigned char b = p[x * 4 + 0];
                unsigned char g = p[x * 4 + 1];
                unsigned char r = p[x * 4 + 2];
                unsigned char a = p[x * 4 + 3];
                if (a > 16) alpha_nz++;
                if ((b | g | r) != 0) rgb_nz++;
                total++;
            }
        } else if (img->data && img->bits_per_pixel == 16) {
            const uint16_t *p = (const uint16_t *)img->data;
            for (int x = 0; x < sw; x++) {
                if (p[x] != 0) rgb_nz++;
                total++;
            }
        }
        destroy_ximage(img);
    }
    *out_alpha_pct = total ? (alpha_nz * 100 / total) : 0;
    *out_rgb_pct   = total ? (rgb_nz * 100 / total) : 0;
    return 1;
}

static void run_menu_probe(Display *dpy, Window root, const unsigned char *ptrs[4], int secs)
{
    Atom a_active = X.XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    uint32_t hashes[4] = { 0, 0, 0, 0 };
    const int row_offsets[4] = {
        16 * FRAME_W, (FRAME_H / 3) * FRAME_W,
        (FRAME_H * 2 / 3) * FRAME_W, (FRAME_H - 16) * FRAME_W
    };
    long long t_start = now_us();
    long long t_end = t_start + (long long)secs * 1000000LL;
    printf("t_ms,active_wid,nv12_chg,depth,bpp,alpha_nz_pct,rgb_nz_pct,getimg_us\n");
    fflush(stdout);

    while (s_running && now_us() < t_end) {
        int chg = 0;
        for (int i = 0; i < 4; i++) {
            const unsigned char *p = ptrs[i];
            uint32_t h = 2166136261u;
            for (int b = 0; b < 4; b++) {
                const uint32_t *wp = (const uint32_t *)(p + row_offsets[b]);
                for (int x = 0; x < FRAME_W / 4; x += 16) {
                    h ^= wp[x];
                    h *= 16777619u;
                }
            }
            if (h == 0) h = 1;
            if (hashes[i] != 0 && h != hashes[i]) chg = 1;
            hashes[i] = h;
        }
        Window aw = get_active_window(dpy, root, a_active);
        int dp = 0, bpp = 0, ap = 0, rp = 0;
        long long g0 = now_us();
        if (aw) probe_osd_lines(dpy, aw, &dp, &bpp, &ap, &rp);
        long long g1 = now_us();
        printf("%lld,0x%lx,%d,%d,%d,%d,%d,%lld\n",
               (now_us() - t_start) / 1000LL, (unsigned long)aw,
               chg, dp, bpp, ap, rp, (g1 - g0));
        fflush(stdout);
        usleep(500000);
    }
}

int main(int argc, char **argv)
{
    int fps = 10;
    int alpha_pct = 82;
    int duration_s = 0;
    int show_stats = 0;
    int probe_menu = 0;
    int auto_hide = 1;
    int pos_x = -1, pos_y = -1;
    int explicit_pos = 0;
    const char *pos_name = NULL;
    const char *pos_file = DEFAULT_POS_FILE;

    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--fps=", 6) == 0) {
            fps = atoi(argv[i] + 6);
            if (fps < 1) fps = 1;
            if (fps > 20) fps = 20;
        } else if (strncmp(argv[i], "--alpha=", 8) == 0) {
            alpha_pct = atoi(argv[i] + 8);
            if (alpha_pct < 20) alpha_pct = 20;
            if (alpha_pct > 100) alpha_pct = 100;
        } else if (strncmp(argv[i], "--duration=", 11) == 0) {
            duration_s = atoi(argv[i] + 11);
            if (duration_s < 0) duration_s = 0;
        } else if (strncmp(argv[i], "--pos=", 6) == 0) {
            pos_name = argv[i] + 6;
            explicit_pos = 1;
        } else if (strncmp(argv[i], "--x=", 4) == 0) {
            pos_x = atoi(argv[i] + 4);
            explicit_pos = 1;
        } else if (strncmp(argv[i], "--y=", 4) == 0) {
            pos_y = atoi(argv[i] + 4);
            explicit_pos = 1;
        } else if (strncmp(argv[i], "--pos-file=", 11) == 0) {
            pos_file = argv[i] + 11;
        } else if (strcmp(argv[i], "--stats") == 0) {
            show_stats = 1;
        } else if (strcmp(argv[i], "--probe-menu") == 0) {
            probe_menu = 1;
        } else if (strcmp(argv[i], "--no-auto-hide") == 0) {
            auto_hide = 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--fps=10] [--pos=tr|tl|br|bl] [--x=N --y=N] [--alpha=82] [--pos-file=PATH] [--no-auto-hide] [--duration=0] [--stats]\n", argv[0]);
            return 0;
        }
    }

    if (!explicit_pos && load_pos_file(pos_file, &pos_x, &pos_y)) {
        /* Restored previous user-dragged position */
    } else if (pos_x < 0 || pos_y < 0) {
        if (pos_name && strcmp(pos_name, "tl") == 0) corner_coords(3, &pos_x, &pos_y);
        else if (pos_name && strcmp(pos_name, "bl") == 0) corner_coords(2, &pos_x, &pos_y);
        else if (pos_name && strcmp(pos_name, "br") == 0) corner_coords(1, &pos_x, &pos_y);
        else corner_coords(0, &pos_x, &pos_y);
    } else {
        clamp_pos(&pos_x, &pos_y);
    }

    setpriority(PRIO_PROCESS, 0, 5);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (!load_x11()) return 1;

    /* Map /dev/mem NV12 Y planes read-only */
    long page_sz = sysconf(_SC_PAGE_SIZE);
    if (page_sz <= 0) page_sz = 4096;
    int mem_fd = open("/dev/mem", O_RDONLY);
    if (mem_fd < 0) {
        fprintf(stderr, "nx-hist: open(/dev/mem) failed: %s\n", strerror(errno));
        return 1;
    }

    void *raw_maps[4] = { NULL, NULL, NULL, NULL };
    const unsigned char *ptrs[4] = { NULL, NULL, NULL, NULL };
    uint32_t hashes[4] = { 0, 0, 0, 0 };

    for (int i = 0; i < 4; i++) {
        off_t pa = s_nx500_addrs[i] & ~((off_t)page_sz - 1);
        off_t off = s_nx500_addrs[i] - pa;
        void *m = mmap(NULL, MMAP_BYTES, PROT_READ, MAP_SHARED, mem_fd, pa);
        if (m == MAP_FAILED) {
            fprintf(stderr, "nx-hist: mmap[%d] failed: %s\n", i, strerror(errno));
            for (int j = 0; j < i; j++) munmap(raw_maps[j], MMAP_BYTES);
            close(mem_fd);
            return 1;
        }
        raw_maps[i] = m;
        ptrs[i] = (const unsigned char *)m + off;
    }

    unsigned char *row_buf = (unsigned char *)malloc(SAMP_ROWS * FRAME_W);
    if (!row_buf) {
        fprintf(stderr, "nx-hist: malloc failed\n");
        for (int i = 0; i < 4; i++) munmap(raw_maps[i], MMAP_BYTES);
        close(mem_fd);
        return 1;
    }

    Display *dpy = X.XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "nx-hist: XOpenDisplay failed (check DISPLAY=:0)\n");
        free(row_buf);
        for (int i = 0; i < 4; i++) munmap(raw_maps[i], MMAP_BYTES);
        close(mem_fd);
        return 1;
    }

    X.XSetErrorHandler(ignore_xerror);
    int scr = X.XDefaultScreen(dpy);
    int xfd = X.XConnectionNumber(dpy);
    Window root = X.XRootWindow(dpy, scr);
    if (probe_menu) {
        run_menu_probe(dpy, root, ptrs, duration_s > 0 ? duration_s : 15);
        X.XCloseDisplay(dpy);
        dlclose(X.lib);
        free(row_buf);
        for (int i = 0; i < 4; i++) munmap(raw_maps[i], MMAP_BYTES);
        close(mem_fd);
        return 0;
    }
    unsigned int depth = (unsigned int)X.XDefaultDepth(dpy, scr);
    unsigned long black = X.XBlackPixel(dpy, scr);
    unsigned long white = X.XWhitePixel(dpy, scr);

    unsigned long c_bg      = alloc_color(dpy, scr, "#14181E", black);
    unsigned long c_grid    = alloc_color(dpy, scr, "#2C333C", black);
    unsigned long c_border  = alloc_color(dpy, scr, "#56606C", white);
    unsigned long c_drag    = alloc_color(dpy, scr, "#21C9EE", white);
    unsigned long c_bar     = alloc_color(dpy, scr, "#E2E8F0", white);
    unsigned long c_muted   = alloc_color(dpy, scr, "#98A4B0", white);
    unsigned long c_hi      = alloc_color(dpy, scr, "#FF3B30", white);
    unsigned long c_lo      = alloc_color(dpy, scr, "#29B6F6", white);

    Window win = X.XCreateSimpleWindow(dpy, root, pos_x, pos_y, WIN_W, WIN_H, 0, c_border, c_bg);
    X.XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | Button1MotionMask);
    configure_passive_overlay(dpy, win, pos_x, pos_y, WIN_W, WIN_H, alpha_pct);

    Pixmap back = X.XCreatePixmap(dpy, win, WIN_W, WIN_H, depth);
    GC gc = X.XCreateGC(dpy, back, 0, NULL);
    X.XSetGraphicsExposures(dpy, gc, False);

    X.XMapRaised(dpy, win);
    X.XSync(dpy, False);

    int last_idx = 0;
    const int row_offsets[4] = {
        16 * FRAME_W,
        (FRAME_H / 3) * FRAME_W,
        (FRAME_H * 2 / 3) * FRAME_W,
        (FRAME_H - 16) * FRAME_W
    };

    /* Touch drag state */
    int dragging = 0;
    int drag_moved = 0;
    int drag_off_x = 0, drag_off_y = 0;
    int press_rx = 0, press_ry = 0;

    Atom a_active = X.XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    int hidden = 0;

    long long interval_us = 1000000LL / fps;
    long long t_start = now_us();
    long long t_end = (duration_s > 0) ? (t_start + (long long)duration_s * 1000000LL) : 0;
    long long next_frame_us = t_start;
    long long next_vis_us = t_start;
    long long last_stat_us = t_start;
    int stat_frames = 0;
    long long stat_copy_us = 0, stat_draw_us = 0;
    int force_redraw = 1;

    while (s_running) {
        long long now = now_us();
        if (t_end > 0 && now >= t_end) break;

        /* Auto-hide when native menu/playback (OSD alpha >= 50%) or non-fullscreen UI (nxui) is active */
        if (auto_hide && !dragging && now >= next_vis_us) {
            next_vis_us = now + 250000LL;
            Window aw = get_active_window(dpy, root, a_active);
            int want_hide = hidden;
            int ap = -1;
            if (aw != 0 && aw != win) {
                int dp = 0, bpp = 0, rp = 0;
                if (probe_osd_lines(dpy, aw, &dp, &bpp, &ap, &rp)) {
                    want_hide = (ap >= 50) ? 1 : 0;
                } else {
                    /* Active window smaller than 720x480 (e.g. nxui panel) */
                    want_hide = 1;
                }
            }
            if (want_hide != hidden) {
                hidden = want_hide;
                if (hidden) {
                    set_overlay_opacity(dpy, win, 0);
                    move_overlay(dpy, win, FRAME_W + 80, FRAME_H + 80, WIN_W, WIN_H);
                    X.XWithdrawWindow(dpy, win, scr);
                    X.XFlush(dpy);
                    if (show_stats) fprintf(stderr, "nx-hist: auto-hide (aw=0x%lx alpha=%d%%)\n", (unsigned long)aw, ap);
                } else {
                    set_overlay_opacity(dpy, win, alpha_pct);
                    move_overlay(dpy, win, pos_x, pos_y, WIN_W, WIN_H);
                    X.XMapRaised(dpy, win);
                    X.XFlush(dpy);
                    force_redraw = 1;
                    next_frame_us = now;
                    if (show_stats) fprintf(stderr, "nx-hist: auto-show (aw=0x%lx alpha=%d%%)\n", (unsigned long)aw, ap);
                }
            }
        }

        /* Process all pending X11 events (touch drag, quick-tap corner cycle, expose) */
        while (X.XPending(dpy) > 0) {
            XEventBuf ev;
            X.XNextEvent(dpy, &ev);
            if (ev.type == ButtonPress) {
                dragging = 1;
                drag_moved = 0;
                press_rx = ev.ptr.x_root;
                press_ry = ev.ptr.y_root;
                drag_off_x = ev.ptr.x_root - pos_x;
                drag_off_y = ev.ptr.y_root - pos_y;
                force_redraw = 1;
            } else if (ev.type == MotionNotify && dragging) {
                int rx = ev.ptr.x_root;
                int ry = ev.ptr.y_root;
                /* Coalesce queued motion events for zero drag lag */
                while (X.XPending(dpy) > 0) {
                    XEventBuf nxt;
                    X.XNextEvent(dpy, &nxt);
                    if (nxt.type == MotionNotify) {
                        rx = nxt.ptr.x_root;
                        ry = nxt.ptr.y_root;
                    } else if (nxt.type == ButtonRelease) {
                        rx = nxt.ptr.x_root;
                        ry = nxt.ptr.y_root;
                        dragging = 0;
                        break;
                    } else {
                        break;
                    }
                }
                int dx = rx - press_rx;
                int dy = ry - press_ry;
                if (dx < -12 || dx > 12 || dy < -12 || dy > 12) drag_moved = 1;
                if (drag_moved) {
                    int nx = rx - drag_off_x;
                    int ny = ry - drag_off_y;
                    clamp_pos(&nx, &ny);
                    if (nx != pos_x || ny != pos_y) {
                        pos_x = nx;
                        pos_y = ny;
                        move_overlay(dpy, win, pos_x, pos_y, WIN_W, WIN_H);
                        X.XFlush(dpy);
                    }
                }
                if (!dragging) {
                    if (!drag_moved) {
                        int next_c = (nearest_corner(pos_x, pos_y) + 1) & 3;
                        corner_coords(next_c, &pos_x, &pos_y);
                        move_overlay(dpy, win, pos_x, pos_y, WIN_W, WIN_H);
                        X.XFlush(dpy);
                        if (show_stats) fprintf(stderr, "nx-hist: tap corner=%d pos=(%d,%d)\n", next_c, pos_x, pos_y);
                    } else {
                        if (show_stats) fprintf(stderr, "nx-hist: drag end pos=(%d,%d)\n", pos_x, pos_y);
                    }
                    save_pos_file(pos_file, pos_x, pos_y);
                    force_redraw = 1;
                }
            } else if (ev.type == ButtonRelease && dragging) {
                dragging = 0;
                if (!drag_moved) {
                    /* Quick tap without drag -> cycle next preset corner */
                    int next_c = (nearest_corner(pos_x, pos_y) + 1) & 3;
                    corner_coords(next_c, &pos_x, &pos_y);
                    move_overlay(dpy, win, pos_x, pos_y, WIN_W, WIN_H);
                    X.XFlush(dpy);
                    if (show_stats) fprintf(stderr, "nx-hist: tap corner=%d pos=(%d,%d)\n", next_c, pos_x, pos_y);
                } else {
                    if (show_stats) fprintf(stderr, "nx-hist: drag end pos=(%d,%d)\n", pos_x, pos_y);
                }
                save_pos_file(pos_file, pos_x, pos_y);
                force_redraw = 1;
            } else if (ev.type == Expose) {
                force_redraw = 1;
            }
        }

        now = now_us();
        if (!hidden && (now >= next_frame_us || force_redraw)) {
            force_redraw = 0;
            long long t0 = now;

            /* 1. Pick freshest ISP DMA ring buffer */
            int chosen = -1;
            for (int k = 1; k <= 4; k++) {
                int idx = (last_idx + k) % 4;
                const unsigned char *p = ptrs[idx];
                uint32_t h = 2166136261u;
                for (int b = 0; b < 4; b++) {
                    const uint32_t *wp = (const uint32_t *)(p + row_offsets[b]);
                    for (int x = 0; x < FRAME_W / 4; x += 16) {
                        h ^= wp[x];
                        h *= 16777619u;
                    }
                }
                if (h == 0) h = 1;
                if (hashes[idx] != 0 && h != hashes[idx]) {
                    chosen = idx;
                }
                hashes[idx] = h;
            }
            if (chosen >= 0) last_idx = chosen;

            /* 2. Copy only every 4th row (86.4 KB) */
            const unsigned char *src_y = ptrs[last_idx];
            for (int ry = 0; ry < SAMP_ROWS; ry++) {
                memcpy(row_buf + ry * FRAME_W, src_y + (ry * STEP_Y) * FRAME_W, FRAME_W);
            }
            long long t1 = now_us();

            /* 3. Compute 64-bin luma histogram + HI (>=250) / LO (<=5) */
            unsigned int bins64[64];
            memset(bins64, 0, sizeof(bins64));
            unsigned int hi_cnt = 0, lo_cnt = 0;
            const unsigned int total = (FRAME_W / STEP_X) * SAMP_ROWS;

            for (int ry = 0; ry < SAMP_ROWS; ry++) {
                const unsigned char *row = row_buf + ry * FRAME_W;
                for (int x = 0; x < FRAME_W; x += STEP_X) {
                    unsigned char v = row[x];
                    bins64[v >> 2]++;
                    if (v >= 250) hi_cnt++;
                    else if (v <= 5) lo_cnt++;
                }
            }

            int hi_pct = (int)((hi_cnt * 100u + total / 2u) / total);
            int lo_pct = (int)((lo_cnt * 100u + total / 2u) / total);

            unsigned int max_mid = total / 40u;
            for (int b = 1; b <= 62; b++) {
                if (bins64[b] > max_mid) max_mid = bins64[b];
            }

            /* 4. Render into offscreen pixmap with batched XFillRectangles */
            X.XSetForeground(dpy, gc, c_bg);
            X.XFillRectangle(dpy, back, gc, 0, 0, WIN_W, WIN_H);

            X.XSetForeground(dpy, gc, c_grid);
            X.XDrawLine(dpy, back, gc, PLOT_X + PLOT_W / 4, PLOT_Y, PLOT_X + PLOT_W / 4, PLOT_Y + PLOT_H);
            X.XDrawLine(dpy, back, gc, PLOT_X + PLOT_W / 2, PLOT_Y, PLOT_X + PLOT_W / 2, PLOT_Y + PLOT_H);
            X.XDrawLine(dpy, back, gc, PLOT_X + (PLOT_W * 3) / 4, PLOT_Y, PLOT_X + (PLOT_W * 3) / 4, PLOT_Y + PLOT_H);
            X.XDrawLine(dpy, back, gc, PLOT_X, PLOT_Y + PLOT_H, PLOT_X + PLOT_W - 1, PLOT_Y + PLOT_H);

            XRectangle mid_bars[64];
            int mid_n = 0;
            unsigned int bh0 = 0, bh63 = 0;

            for (int b = 0; b < 64; b++) {
                unsigned int bh = (unsigned int)(((uint64_t)bins64[b] * (uint64_t)PLOT_H) / (uint64_t)max_mid);
                if (bh > PLOT_H) bh = PLOT_H;
                if (bins64[b] > 0 && bh == 0) bh = 1;
                if (bh == 0) continue;

                if (b == 0 && lo_pct >= 5) {
                    bh0 = bh;
                } else if (b == 63 && hi_pct >= 1) {
                    bh63 = bh;
                } else {
                    mid_bars[mid_n].x = (short)(PLOT_X + b * 3);
                    mid_bars[mid_n].y = (short)(PLOT_Y + (PLOT_H - (int)bh));
                    mid_bars[mid_n].width = 3;
                    mid_bars[mid_n].height = (unsigned short)bh;
                    mid_n++;
                }
            }

            if (mid_n > 0) {
                X.XSetForeground(dpy, gc, c_bar);
                X.XFillRectangles(dpy, back, gc, mid_bars, mid_n);
            }
            if (bh0 > 0) {
                X.XSetForeground(dpy, gc, c_lo);
                X.XFillRectangle(dpy, back, gc, PLOT_X, PLOT_Y + (PLOT_H - (int)bh0), 3, bh0);
            }
            if (bh63 > 0) {
                X.XSetForeground(dpy, gc, c_hi);
                X.XFillRectangle(dpy, back, gc, PLOT_X + 63 * 3, PLOT_Y + (PLOT_H - (int)bh63), 3, bh63);
            }

            char txt_lo[16], txt_hi[16];
            snprintf(txt_lo, sizeof(txt_lo), "LO %2d%%", lo_pct);
            snprintf(txt_hi, sizeof(txt_hi), "HI %2d%%", hi_pct);

            X.XSetForeground(dpy, gc, (lo_pct >= 15) ? c_lo : c_muted);
            draw_text_batched(dpy, back, gc, 6, 6, txt_lo);

            X.XSetForeground(dpy, gc, (hi_pct >= 2) ? c_hi : c_muted);
            draw_text_batched(dpy, back, gc, WIN_W - 6 - 6 * 6, 6, txt_hi);

            unsigned long bcol = c_border;
            int thick = 0;
            if (dragging) { bcol = c_drag; thick = 1; }
            else if (hi_pct >= 5) { bcol = c_hi; thick = 1; }
            else if (lo_pct >= 20) { bcol = c_lo; thick = 1; }

            X.XSetForeground(dpy, gc, bcol);
            X.XDrawRectangle(dpy, back, gc, 0, 0, WIN_W - 1, WIN_H - 1);
            if (thick) {
                X.XDrawRectangle(dpy, back, gc, 1, 1, WIN_W - 3, WIN_H - 3);
            }

            X.XCopyArea(dpy, back, win, gc, 0, 0, WIN_W, WIN_H, 0, 0);
            X.XFlush(dpy);

            long long t2 = now_us();
            stat_frames++;
            stat_copy_us += (t1 - t0);
            stat_draw_us += (t2 - t1);

            if (show_stats && (t2 - last_stat_us) >= 1000000LL) {
                fprintf(stderr, "nx-hist: fps=%d copy_avg=%lldus hist+draw_avg=%lldus lo=%d%% hi=%d%%\n",
                        stat_frames,
                        stat_copy_us / stat_frames,
                        stat_draw_us / stat_frames,
                        lo_pct, hi_pct);
                stat_frames = 0;
                stat_copy_us = 0;
                stat_draw_us = 0;
                last_stat_us = t2;
            }

            next_frame_us = t0 + interval_us;
            if (next_frame_us <= t2) next_frame_us = t2 + 10000LL;
        }

        /* Sleep until next frame / visibility check OR wake immediately on X11 touch event */
        long long now2 = now_us();
        long long wait_us = hidden ? (next_vis_us - now2) : (next_frame_us - now2);
        if (auto_hide && !hidden && (next_vis_us - now2) < wait_us) {
            wait_us = next_vis_us - now2;
        }
        if (t_end > 0) {
            long long rem_end = t_end - now2;
            if (rem_end <= 0) break;
            if (rem_end < wait_us) wait_us = rem_end;
        }
        if (wait_us > 0 && X.XPending(dpy) == 0) {
            struct timeval tv;
            tv.tv_sec = (long)(wait_us / 1000000LL);
            tv.tv_usec = (long)(wait_us % 1000000LL);
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(xfd, &rfds);
            select(xfd + 1, &rfds, NULL, NULL, &tv);
        }
    }

    X.XFreeGC(dpy, gc);
    X.XFreePixmap(dpy, back);
    X.XDestroyWindow(dpy, win);
    X.XSync(dpy, False);
    X.XCloseDisplay(dpy);
    dlclose(X.lib);

    free(row_buf);
    for (int i = 0; i < 4; i++) munmap(raw_maps[i], MMAP_BYTES);
    close(mem_fd);
    return 0;
}
