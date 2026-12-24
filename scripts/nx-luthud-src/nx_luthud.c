/*
 * nx_luthud.c — Panasonic Lumix Real-Time LUT style overlay HUD for Samsung NX500.
 *
 * - Minimal top-center translucent pill bar leaving 90%+ of live view unobstructed.
 * - Zero-header X11 + Xft via dlopen (libX11.so.6 + libXft.so.2) for crisp CJK/Latin text.
 * - Default scope: Favorites (falls back to All if empty). Up/Down cycles Fav <-> All <-> V-Log.
 * - Left/Right & EV dial: instant 0ms name cycling with 90ms debounced async LUT hot-apply.
 * - Top-right dial: 10% step strength control (0..100%).
 * - Half-press shutter (S1), OK, or EV+WiFi toggle: exit and KEEP current LUT.
 * - MENU / BACK / Escape: cancel and REVERT to initial LUT.
 * - Fn: seamlessly launch full Metol 2.0 panel (`nxui.sh lut`).
 * - Play (XF86Tools): one-tap favorite / unfavorite current LUT.
 * - Persistent (no auto-fade). Respects `reframe-color-check.sh` anti-conflict guard.
 */
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef NX_ZIG_GLIBC213_COMPAT
extern int __xstat(int ver, const char *path, struct stat *buf);
extern int __lxstat(int ver, const char *path, struct stat *buf);
extern int __fxstat(int ver, int fd, struct stat *buf);
int stat(const char *path, struct stat *buf) { return __xstat(3, path, buf); }
int lstat(const char *path, struct stat *buf) { return __lxstat(3, path, buf); }
int fstat(int fd, struct stat *buf) { return __fxstat(3, fd, buf); }
#endif

/* ---- Camera paths ---- */
#define KS_DIR          "/opt/usr/nx-ks"
#define LUT_SCRIPT      "/opt/usr/nx-ks/lut.sh"
#define NXUI_SCRIPT     "/opt/usr/nx-ks/nxui.sh"
#define REFRAME_CHECK   "/opt/usr/nx-ks/reframe-color-check.sh"
#define LANG_FILE       "/opt/usr/nx-ks/nxui/lang"
#define CLOSE_FLAG      "/tmp/nxui-close"
#define PID_FILE        "/tmp/nx-luthud.pid"

#define SD_LOOKS_DIR    "/mnt/mmc/looks"
#define SD_VLOG_DIR     "/mnt/mmc/looks/_vlog"
#define SD_ORDER_FILE   "/mnt/mmc/lut/state/order"
#define CURRENT_FILE    "/tmp/nx/lut/current"
#define INT_LOOKS_DIR   "/opt/usr/nxwa-data/lut/looks"
#define INT_ORDER_FILE  "/opt/usr/nxwa-data/lut/state/order"

/* ---- Screen & HUD geometry (NX500 720x480) ---- */
#define SCR_W           720
#define BAR_W           480
#define BAR_H           46
#define BAR_X           ((SCR_W - BAR_W) / 2)
#define BAR_Y           44
#define DEBOUNCE_MS     90
#define MAX_LUTS        256
#define MAX_KEY         80

/* ---- Minimal 32-bit ARM Xlib / Xft ABI ---- */
typedef struct _XDisplay Display;
typedef struct _Visual Visual;
typedef unsigned long Window;
typedef unsigned long Drawable;
typedef unsigned long Pixmap;
typedef unsigned long Colormap;
typedef unsigned long Atom;
typedef unsigned long KeySym;
typedef struct _XGC *GC;
typedef int Bool;
typedef struct _XftDraw XftDraw;
typedef struct _XftFont XftFont;

typedef struct {
    unsigned long pixel;
    unsigned short red, green, blue;
    char flags;
    char pad;
} XColor;

typedef struct {
    unsigned short red, green, blue, alpha;
} XRenderColor;

typedef struct {
    unsigned long pixel;
    XRenderColor color;
} XftColor;

typedef struct {
    short width, height;
    short x, y;
    short xOff, yOff;
} XGlyphInfo;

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
    unsigned int keycode;
    Bool same_screen;
} XKeyEvent;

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
} XButtonEvent;

typedef union {
    int type;
    XKeyEvent xkey;
    XButtonEvent xbutton;
    long pad[24];
} XEventBuf;

struct input_event_arm {
    long tv_sec;
    long tv_usec;
    unsigned short type;
    unsigned short code;
    int value;
};

#define False               0
#define True                1
#define PropModeReplace     0
#define StaticGravity       10
#define RevertToParent      2
#define CurrentTime         0UL
#define KeyPress            2
#define ButtonPress         4
#define Expose              12
#define KeyPressMask        (1L << 0)
#define ButtonPressMask     (1L << 2)
#define ExposureMask        (1L << 15)
#define FocusChangeMask     (1L << 21)
#define FocusOut            10
#define EV_KEY              1
#define KEY_LEFTMETA        125

static struct {
    void *xlib;
    Display *(*XOpenDisplay)(const char *);
    int (*XCloseDisplay)(Display *);
    int (*XDefaultScreen)(Display *);
    int (*XConnectionNumber)(Display *);
    Window (*XRootWindow)(Display *, int);
    Visual *(*XDefaultVisual)(Display *, int);
    Colormap (*XDefaultColormap)(Display *, int);
    int (*XDefaultDepth)(Display *, int);
    unsigned long (*XBlackPixel)(Display *, int);
    unsigned long (*XWhitePixel)(Display *, int);
    int (*XAllocNamedColor)(Display *, Colormap, const char *, XColor *, XColor *);
    Window (*XCreateSimpleWindow)(Display *, Window, int, int, unsigned int, unsigned int,
                                  unsigned int, unsigned long, unsigned long);
    int (*XDestroyWindow)(Display *, Window);
    int (*XStoreName)(Display *, Window, const char *);
    Atom (*XInternAtom)(Display *, const char *, Bool);
    int (*XChangeProperty)(Display *, Window, Atom, Atom, int, int, const unsigned char *, int);
    int (*XSelectInput)(Display *, Window, long);
    int (*XMapRaised)(Display *, Window);
    int (*XMoveResizeWindow)(Display *, Window, int, int, unsigned int, unsigned int);
    int (*XSetInputFocus)(Display *, Window, int, unsigned long);
    int (*XSetErrorHandler)(int (*)(Display *, void *));
    Pixmap (*XCreatePixmap)(Display *, Drawable, unsigned int, unsigned int, unsigned int);
    int (*XFreePixmap)(Display *, Pixmap);
    GC (*XCreateGC)(Display *, Drawable, unsigned long, void *);
    int (*XFreeGC)(Display *, GC);
    int (*XSetForeground)(Display *, GC, unsigned long);
    int (*XFillRectangle)(Display *, Drawable, GC, int, int, unsigned int, unsigned int);
    int (*XDrawRectangle)(Display *, Drawable, GC, int, int, unsigned int, unsigned int);
    int (*XDrawString)(Display *, Drawable, GC, int, int, const char *, int);
    int (*XCopyArea)(Display *, Drawable, Drawable, GC, int, int, unsigned int, unsigned int, int, int);
    int (*XFlush)(Display *);
    int (*XSync)(Display *, Bool);
    int (*XPending)(Display *);
    int (*XNextEvent)(Display *, XEventBuf *);
    KeySym (*XKeycodeToKeysym)(Display *, unsigned char, int);
    char *(*XKeysymToString)(KeySym);
    KeySym (*XStringToKeysym)(const char *);

    void *xftlib;
    XftFont *(*XftFontOpenName)(Display *, int, const char *);
    void (*XftFontClose)(Display *, XftFont *);
    XftDraw *(*XftDrawCreate)(Display *, Drawable, Visual *, Colormap);
    void (*XftDrawDestroy)(XftDraw *);
    Bool (*XftColorAllocValue)(Display *, Visual *, Colormap, const XRenderColor *, XftColor *);
    void (*XftColorFree)(Display *, Visual *, Colormap, XftColor *);
    void (*XftTextExtentsUtf8)(Display *, XftFont *, const unsigned char *, int, XGlyphInfo *);
    void (*XftDrawStringUtf8)(XftDraw *, const XftColor *, XftFont *, int, int, const unsigned char *, int);
} X;

static int load_libs(void)
{
    X.xlib = dlopen("/usr/lib/libX11.so.6", RTLD_NOW);
    if (!X.xlib) X.xlib = dlopen("libX11.so.6", RTLD_NOW);
    if (!X.xlib) {
        fprintf(stderr, "nx-luthud: dlopen libX11 failed: %s\n", dlerror());
        return 0;
    }
#define LS(s) do { X.s = dlsym(X.xlib, #s); if (!X.s) { fprintf(stderr, "missing %s\n", #s); return 0; } } while (0)
    LS(XOpenDisplay); LS(XCloseDisplay); LS(XDefaultScreen); LS(XConnectionNumber);
    LS(XRootWindow); LS(XDefaultVisual); LS(XDefaultColormap); LS(XDefaultDepth);
    LS(XBlackPixel); LS(XWhitePixel); LS(XAllocNamedColor); LS(XCreateSimpleWindow);
    LS(XDestroyWindow); LS(XStoreName); LS(XInternAtom); LS(XChangeProperty);
    LS(XSelectInput); LS(XMapRaised); LS(XMoveResizeWindow); LS(XSetInputFocus); LS(XSetErrorHandler);
    LS(XCreatePixmap); LS(XFreePixmap); LS(XCreateGC); LS(XFreeGC);
    LS(XSetForeground); LS(XFillRectangle); LS(XDrawRectangle); LS(XDrawString);
    LS(XCopyArea); LS(XFlush); LS(XSync); LS(XPending); LS(XNextEvent);
    LS(XKeycodeToKeysym); LS(XKeysymToString); LS(XStringToKeysym);
#undef LS

    /* Optional Xft for crisp anti-aliased CJK/Latin typography */
    X.xftlib = dlopen("/usr/lib/libXft.so.2", RTLD_NOW);
    if (!X.xftlib) X.xftlib = dlopen("libXft.so.2", RTLD_NOW);
    if (X.xftlib) {
        X.XftFontOpenName    = dlsym(X.xftlib, "XftFontOpenName");
        X.XftFontClose       = dlsym(X.xftlib, "XftFontClose");
        X.XftDrawCreate      = dlsym(X.xftlib, "XftDrawCreate");
        X.XftDrawDestroy     = dlsym(X.xftlib, "XftDrawDestroy");
        X.XftColorAllocValue = dlsym(X.xftlib, "XftColorAllocValue");
        X.XftColorFree       = dlsym(X.xftlib, "XftColorFree");
        X.XftTextExtentsUtf8 = dlsym(X.xftlib, "XftTextExtentsUtf8");
        X.XftDrawStringUtf8  = dlsym(X.xftlib, "XftDrawStringUtf8");
        if (!X.XftFontOpenName || !X.XftDrawCreate || !X.XftDrawStringUtf8 ||
            !X.XftTextExtentsUtf8 || !X.XftColorAllocValue) {
            X.xftlib = NULL;
        }
    }
    return 1;
}

static volatile sig_atomic_t s_quit = 0;
static volatile sig_atomic_t s_cancel = 0;

static void on_sig(int sig)
{
    (void)sig;
    s_quit = 1;
}

static int ignore_xerr(Display *d, void *e) { (void)d; (void)e; return 0; }

static long long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + (long long)(tv.tv_usec / 1000);
}

/* ---- LUT model ---- */
typedef enum {
    SCOPE_FAV  = 0,
    SCOPE_ALL  = 1,
    SCOPE_VLOG = 2
} Scope;

typedef struct {
    char key[MAX_KEY];
    char label[MAX_KEY];
    int fav;
} LutItem;

static LutItem s_std[MAX_LUTS];
static int s_std_n = 0;
static LutItem s_vlog[MAX_LUTS];
static int s_vlog_n = 0;
static int s_fav_idx[MAX_LUTS];
static int s_fav_n = 0;

static int s_is_zh = 1;
static int s_reframe_blocked = 0;
static char s_active_key[MAX_KEY] = "";
static int s_active_pct = 100;
static char s_init_key[MAX_KEY] = "";
static int s_init_pct = 100;

static Scope s_scope = SCOPE_FAV;
static int s_idx = 0;
static int s_pct = 100;

static int s_dirty_apply = 0;
static long long s_apply_due_ms = 0;
static pid_t s_child_pid = -1;
static pid_t s_fav_pid = -1;
static char s_applied_key[MAX_KEY] = "";
static int s_applied_pct = -1;
static int s_launch_full_ui = 0;

static int is_valid_key(const char *k)
{
    size_t len = strlen(k);
    if (len == 0 || len >= MAX_KEY || k[0] == '_' || k[0] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)k[i];
        if (!(isalnum(c) || c == '_' || c == '-')) return 0;
    }
    return 1;
}

static void humanize_label(const char *key, char *out, size_t outsz)
{
    /* Strip generic brand_/com_/film_ prefixes for cleaner Lumix-like header names */
    const char *src = key;
    if (strncmp(src, "brand_", 6) == 0) src += 6;
    else if (strncmp(src, "com_", 4) == 0) src += 4;
    else if (strncmp(src, "film_", 5) == 0) src += 5;

    size_t j = 0;
    int cap = 1;
    for (size_t i = 0; src[i] && j + 1 < outsz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '_' || c == '-') {
            out[j++] = ' ';
            cap = 1;
        } else {
            out[j++] = (char)(cap ? toupper(c) : c);
            cap = isdigit(c) ? 0 : 0;
        }
    }
    out[j] = '\0';
}

static void load_lang(void)
{
    FILE *f = fopen(LANG_FILE, "r");
    if (!f) return;
    char buf[16] = "";
    if (fgets(buf, sizeof(buf), f)) {
        if (strncmp(buf, "en", 2) == 0) s_is_zh = 0;
        else s_is_zh = 1;
    }
    fclose(f);
}

static int file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int cmp_item(const void *a, const void *b)
{
    return strcmp(((const LutItem *)a)->key, ((const LutItem *)b)->key);
}

static int has_std_key(const char *key)
{
    for (int i = 0; i < s_std_n; i++) {
        if (strcmp(s_std[i].key, key) == 0) return 1;
    }
    return 0;
}

static void load_luts(void)
{
    const char *looks_dir = access(SD_LOOKS_DIR, R_OK) == 0 ? SD_LOOKS_DIR : INT_LOOKS_DIR;
    const char *order_file = access(SD_ORDER_FILE, R_OK) == 0 ? SD_ORDER_FILE : INT_ORDER_FILE;

    s_std_n = 0;
    s_fav_n = 0;
    s_vlog_n = 0;

    /* 1. Read order + fav flags */
    FILE *f = fopen(order_file, "r");
    if (f) {
        char line[160];
        while (fgets(line, sizeof(line), f) && s_std_n < MAX_LUTS) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0]) continue;
            int fav = (line[0] == '*');
            const char *k = fav ? line + 1 : line;
            if (!is_valid_key(k) || has_std_key(k)) continue;
            char binpath[256];
            snprintf(binpath, sizeof(binpath), "%s/%s.bin", looks_dir, k);
            if (!file_exists(binpath)) continue;
            snprintf(s_std[s_std_n].key, MAX_KEY, "%s", k);
            humanize_label(k, s_std[s_std_n].label, MAX_KEY);
            s_std[s_std_n].fav = fav;
            if (fav && s_fav_n < MAX_LUTS) s_fav_idx[s_fav_n++] = s_std_n;
            s_std_n++;
        }
        fclose(f);
    }

    /* 2. Append any unindexed .bin files from looks dir */
    DIR *dp = opendir(looks_dir);
    if (dp) {
        int start = s_std_n;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL && s_std_n < MAX_LUTS) {
            const char *n = de->d_name;
            size_t len = strlen(n);
            if (len <= 4 || strcmp(n + len - 4, ".bin") != 0 || n[0] == '_' || n[0] == '.') continue;
            char k[MAX_KEY];
            size_t klen = len - 4;
            if (klen >= MAX_KEY) continue;
            memcpy(k, n, klen);
            k[klen] = '\0';
            if (!is_valid_key(k) || has_std_key(k)) continue;
            snprintf(s_std[s_std_n].key, MAX_KEY, "%s", k);
            humanize_label(k, s_std[s_std_n].label, MAX_KEY);
            s_std[s_std_n].fav = 0;
            s_std_n++;
        }
        closedir(dp);
        if (s_std_n > start) {
            qsort(&s_std[start], (size_t)(s_std_n - start), sizeof(LutItem), cmp_item);
        }
    }

    /* 3. Load V-Log looks */
    dp = opendir(SD_VLOG_DIR);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL && s_vlog_n < MAX_LUTS) {
            const char *n = de->d_name;
            size_t len = strlen(n);
            if (len <= 4 || strcmp(n + len - 4, ".bin") != 0 || n[0] == '_' || n[0] == '.') continue;
            char k[MAX_KEY];
            size_t klen = len - 4;
            if (klen >= MAX_KEY) continue;
            memcpy(k, n, klen);
            k[klen] = '\0';
            if (!is_valid_key(k)) continue;
            snprintf(s_vlog[s_vlog_n].key, MAX_KEY, "%s", k);
            humanize_label(k, s_vlog[s_vlog_n].label, MAX_KEY);
            s_vlog[s_vlog_n].fav = 0;
            s_vlog_n++;
        }
        closedir(dp);
        if (s_vlog_n > 1) qsort(s_vlog, (size_t)s_vlog_n, sizeof(LutItem), cmp_item);
    }
}

static void parse_current_state(void)
{
    FILE *f = fopen(CURRENT_FILE, "r");
    if (!f) return;
    char buf[160] = "";
    if (fgets(buf, sizeof(buf), f)) {
        buf[strcspn(buf, "\r\n")] = '\0';
        if (strncmp(buf, "strength:", 9) == 0) {
            const char *p = buf + 9;
            const char *at = strchr(p, '@');
            if (at && (size_t)(at - p) < MAX_KEY) {
                memcpy(s_active_key, p, (size_t)(at - p));
                s_active_key[at - p] = '\0';
                s_active_pct = atoi(at + 1);
                if (s_active_pct < 0) s_active_pct = 0;
                if (s_active_pct > 100) s_active_pct = 100;
            }
        } else if (is_valid_key(buf)) {
            snprintf(s_active_key, MAX_KEY, "%s", buf);
            s_active_pct = 100;
        }
    }
    fclose(f);
    snprintf(s_init_key, MAX_KEY, "%s", s_active_key);
    s_init_pct = s_active_pct;
    snprintf(s_applied_key, MAX_KEY, "%s", s_active_key);
    s_applied_pct = s_active_pct;
}

static int check_reframe_conflict(void)
{
    if (access(REFRAME_CHECK, X_OK) != 0 && !file_exists(REFRAME_CHECK)) return 0;
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        char *argv[] = { "sh", (char *)REFRAME_CHECK, NULL };
        execv("/bin/sh", argv);
        _exit(0);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 0;
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0) return 1;
    return 0;
}

static int scope_count(Scope sc)
{
    if (sc == SCOPE_FAV)  return s_fav_n;
    if (sc == SCOPE_ALL)  return s_std_n;
    return s_vlog_n;
}

static const LutItem *scope_item(Scope sc, int idx)
{
    int n = scope_count(sc);
    if (n <= 0 || idx < 0 || idx >= n) return NULL;
    if (sc == SCOPE_FAV)  return &s_std[s_fav_idx[idx]];
    if (sc == SCOPE_ALL)  return &s_std[idx];
    return &s_vlog[idx];
}

static int find_in_scope(Scope sc, const char *key)
{
    if (!key[0]) return -1;
    int n = scope_count(sc);
    for (int i = 0; i < n; i++) {
        const LutItem *it = scope_item(sc, i);
        if (it && strcmp(it->key, key) == 0) return i;
    }
    return -1;
}

static void init_selection(void)
{
    /* User preference: default to Favorites, falling back to All if 0 favorites */
    if (s_fav_n > 0) {
        s_scope = SCOPE_FAV;
        int i = find_in_scope(SCOPE_FAV, s_active_key);
        s_idx = (i >= 0) ? i : 0;
    } else if (s_std_n > 0) {
        s_scope = SCOPE_ALL;
        int i = find_in_scope(SCOPE_ALL, s_active_key);
        s_idx = (i >= 0) ? i : 0;
    } else {
        s_scope = SCOPE_VLOG;
        int i = find_in_scope(SCOPE_VLOG, s_active_key);
        s_idx = (i >= 0) ? i : 0;
    }
    s_pct = s_active_key[0] ? s_active_pct : 100;
}

static void cycle_scope(int dir)
{
    const LutItem *cur = scope_item(s_scope, s_idx);
    char keep[MAX_KEY] = "";
    if (cur) snprintf(keep, MAX_KEY, "%s", cur->key);

    Scope next = s_scope;
    for (int tries = 0; tries < 3; tries++) {
        next = (Scope)(((int)next + dir + 3) % 3);
        if (scope_count(next) > 0) break;
    }
    if (next == s_scope) return;
    s_scope = next;
    int i = find_in_scope(s_scope, keep);
    s_idx = (i >= 0) ? i : 0;
}

/* ---- Async non-blocking LUT application ---- */
static void start_lut_cmd(const char *cmd, const char *key, int pct)
{
    if (s_reframe_blocked) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setpriority(PRIO_PROCESS, 0, 5);
        setenv("METOL_PWRLOG_LUT", "0", 1);
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        char pct_buf[8];
        snprintf(pct_buf, sizeof(pct_buf), "%d", pct);
        if (strcmp(cmd, "off") == 0) {
            char *argv[] = { "sh", (char *)LUT_SCRIPT, "off", NULL };
            execv("/bin/sh", argv);
        } else if (strcmp(cmd, "strength") == 0) {
            char *argv[] = { "sh", (char *)LUT_SCRIPT, "strength", (char *)key, pct_buf, NULL };
            execv("/bin/sh", argv);
        } else {
            char *argv[] = { "sh", (char *)LUT_SCRIPT, "apply", (char *)key, NULL };
            execv("/bin/sh", argv);
        }
        _exit(127);
    }
    s_child_pid = pid;
}

static void schedule_apply(void)
{
    s_dirty_apply = 1;
    s_apply_due_ms = now_ms() + DEBOUNCE_MS;
}

static void poll_apply(int force_now)
{
    if (s_child_pid > 0) {
        int status = 0;
        pid_t r = waitpid(s_child_pid, &status, force_now ? 0 : WNOHANG);
        if (r == s_child_pid) {
            s_child_pid = -1;
        } else if (!force_now) {
            return;
        }
    }
    if (!s_dirty_apply || s_reframe_blocked) return;
    if (!force_now && now_ms() < s_apply_due_ms) return;

    const LutItem *it = scope_item(s_scope, s_idx);
    if (!it) { s_dirty_apply = 0; return; }
    s_dirty_apply = 0;
    if (strcmp(s_applied_key, it->key) == 0 && s_applied_pct == s_pct) return;

    snprintf(s_applied_key, MAX_KEY, "%s", it->key);
    s_applied_pct = s_pct;
    if (s_pct >= 100) {
        start_lut_cmd("apply", it->key, 100);
    } else {
        start_lut_cmd("strength", it->key, s_pct);
    }
    if (force_now && s_child_pid > 0) {
        waitpid(s_child_pid, NULL, 0);
        s_child_pid = -1;
    }
}

static void revert_initial(void)
{
    if (s_reframe_blocked) return;
    if (s_child_pid > 0) {
        waitpid(s_child_pid, NULL, 0);
        s_child_pid = -1;
    }
    if (strcmp(s_applied_key, s_init_key) == 0 && s_applied_pct == s_init_pct) return;
    if (!s_init_key[0]) {
        start_lut_cmd("off", "", 0);
    } else if (s_init_pct >= 100) {
        start_lut_cmd("apply", s_init_key, 100);
    } else {
        start_lut_cmd("strength", s_init_key, s_init_pct);
    }
    if (s_child_pid > 0) {
        waitpid(s_child_pid, NULL, 0);
        s_child_pid = -1;
    }
}

static void rebuild_fav_index(void)
{
    s_fav_n = 0;
    for (int i = 0; i < s_std_n && s_fav_n < MAX_LUTS; i++) {
        if (s_std[i].fav) s_fav_idx[s_fav_n++] = i;
    }
}

static void toggle_favorite_current(void)
{
    /* Favorites only apply to standard LUT library (not V-Log) */
    if (s_scope == SCOPE_VLOG) return;
    const LutItem *cur = scope_item(s_scope, s_idx);
    if (!cur) return;

    int std_pos = (s_scope == SCOPE_FAV) ? s_fav_idx[s_idx] : s_idx;
    if (std_pos < 0 || std_pos >= s_std_n) return;

    char key[MAX_KEY];
    snprintf(key, sizeof(key), "%s", s_std[std_pos].key);

    /* Wait for any prior fav toggle to finish to keep order file serialized */
    if (s_fav_pid > 0) {
        waitpid(s_fav_pid, NULL, 0);
        s_fav_pid = -1;
    }

    s_std[std_pos].fav = s_std[std_pos].fav ? 0 : 1;
    rebuild_fav_index();

    if (s_scope == SCOPE_FAV) {
        if (s_fav_n == 0) {
            /* No favorites left -> switch smoothly to ALL keeping this item selected */
            s_scope = SCOPE_ALL;
            s_idx = std_pos;
        } else if (s_idx >= s_fav_n) {
            s_idx = s_fav_n - 1;
        }
    }

    /* Persist asynchronously via Metol's crash-safe `lut.sh fav <key>` */
    pid_t pid = fork();
    if (pid == 0) {
        setpriority(PRIO_PROCESS, 0, 5);
        setenv("METOL_PWRLOG_LUT", "0", 1);
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        char *argv[] = { "sh", (char *)LUT_SCRIPT, "fav", key, NULL };
        execv("/bin/sh", argv);
        _exit(127);
    } else if (pid > 0) {
        s_fav_pid = pid;
    }
}

static void launch_full_panel_detached(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        setenv("DISPLAY", ":0", 1);
        char *argv[] = { "sh", (char *)NXUI_SCRIPT, "lut", NULL };
        execv("/bin/sh", argv);
        _exit(127);
    }
}

/* ---- Rendering ---- */
typedef struct {
    Display *dpy;
    int scr;
    Visual *vis;
    Colormap cmap;
    Window win;
    Pixmap buf;
    GC gc;
    XftDraw *xft;
    XftFont *font_main;
    XftFont *font_sub;
    unsigned long c_bg, c_border, c_border_warn, c_pill, c_track, c_accent, c_warn, c_white, c_muted;
    XftColor xc_white, xc_sub, xc_accent, xc_warn;
} Ui;

static unsigned long alloc_hex(Ui *u, const char *hex, unsigned long fb)
{
    XColor sc, ex;
    if (X.XAllocNamedColor(u->dpy, u->cmap, hex, &sc, &ex)) return sc.pixel;
    return fb;
}

static void alloc_xft_rgb(Ui *u, XftColor *out, unsigned short r, unsigned short g, unsigned short b)
{
    if (!X.xftlib) return;
    XRenderColor rc = { r, g, b, 0xFFFF };
    X.XftColorAllocValue(u->dpy, u->vis, u->cmap, &rc, out);
}

static void draw_utf8(Ui *u, int x, int baseline_y, XftFont *font, XftColor *xc, unsigned long fb_px, const char *s)
{
    if (!s || !*s) return;
    int len = (int)strlen(s);
    if (X.xftlib && u->xft && font) {
        X.XftDrawStringUtf8(u->xft, xc, font, x, baseline_y, (const unsigned char *)s, len);
    } else {
        X.XSetForeground(u->dpy, u->gc, fb_px);
        X.XDrawString(u->dpy, u->buf, u->gc, x, baseline_y, s, len);
    }
}

static int text_width(Ui *u, XftFont *font, const char *s)
{
    if (!s || !*s) return 0;
    int len = (int)strlen(s);
    if (X.xftlib && font && X.XftTextExtentsUtf8) {
        XGlyphInfo gi;
        memset(&gi, 0, sizeof(gi));
        X.XftTextExtentsUtf8(u->dpy, font, (const unsigned char *)s, len, &gi);
        return gi.xOff > 0 ? gi.xOff : gi.width;
    }
    return len * 6;
}

static void render_hud(Ui *u)
{
    X.XSetForeground(u->dpy, u->gc, u->c_bg);
    X.XFillRectangle(u->dpy, u->buf, u->gc, 0, 0, BAR_W, BAR_H);

    /* Outer hairline border */
    X.XSetForeground(u->dpy, u->gc, s_reframe_blocked ? u->c_border_warn : u->c_border);
    X.XDrawRectangle(u->dpy, u->buf, u->gc, 0, 0, BAR_W - 1, BAR_H - 1);

    if (s_reframe_blocked) {
        const char *msg = s_is_zh ? "请先关闭 Reframe 画面向导 LUT 覆盖" : "Close Reframe LUT coverage first";
        int tw = text_width(u, u->font_main, msg);
        draw_utf8(u, (BAR_W - tw) / 2, 28, u->font_main, &u->xc_warn, u->c_warn, msg);
        X.XCopyArea(u->dpy, u->buf, u->win, u->gc, 0, 0, BAR_W, BAR_H, 0, 0);
        X.XFlush(u->dpy);
        return;
    }

    int count = scope_count(s_scope);
    const LutItem *it = scope_item(s_scope, s_idx);

    /* Left pill: Scope + index */
    const char *sc_name =
        s_scope == SCOPE_FAV  ? (s_is_zh ? "收藏" : "FAV") :
        s_scope == SCOPE_ALL  ? (s_is_zh ? "全部" : "ALL") :
                                (s_is_zh ? "V-Log" : "VLOG");
    char left_txt[48];
    if (count > 0) snprintf(left_txt, sizeof(left_txt), "%s %d/%d", sc_name, s_idx + 1, count);
    else snprintf(left_txt, sizeof(left_txt), "%s 0/0", sc_name);

    X.XSetForeground(u->dpy, u->gc, u->c_pill);
    X.XFillRectangle(u->dpy, u->buf, u->gc, 8, 8, 102, BAR_H - 18);
    int lw = text_width(u, u->font_sub, left_txt);
    draw_utf8(u, 8 + (102 - lw) / 2, 27, u->font_sub, &u->xc_sub, u->c_muted, left_txt);

    /* Right pill: Strength % (with subtle accent dot while applying) */
    char right_txt[24];
    snprintf(right_txt, sizeof(right_txt), "%d%%", s_pct);
    X.XSetForeground(u->dpy, u->gc, u->c_pill);
    X.XFillRectangle(u->dpy, u->buf, u->gc, BAR_W - 70, 8, 62, BAR_H - 18);
    if (s_dirty_apply || s_child_pid > 0) {
        X.XSetForeground(u->dpy, u->gc, u->c_accent);
        X.XFillRectangle(u->dpy, u->buf, u->gc, BAR_W - 65, 20, 5, 5);
    }
    int rw = text_width(u, u->font_sub, right_txt);
    draw_utf8(u, BAR_W - 70 + (62 - rw) / 2 + 2, 27, u->font_sub, &u->xc_accent, u->c_accent, right_txt);

    /* Center: LUT name (prominent, bigger font, golden star if favorited) */
    char center_txt[96];
    if (it) {
        if (it->fav) snprintf(center_txt, sizeof(center_txt), "★ %s", it->label);
        else snprintf(center_txt, sizeof(center_txt), "%s", it->label);
    } else {
        snprintf(center_txt, sizeof(center_txt), "%s", s_is_zh ? "无 LUT" : "No LUT");
    }
    int cw = text_width(u, u->font_main, center_txt);
    int cx = (BAR_W - cw) / 2;
    if (cx < 118) cx = 118;
    draw_utf8(u, cx, 30, u->font_main, (it && it->fav) ? &u->xc_warn : &u->xc_white,
              (it && it->fav) ? u->c_warn : u->c_white, center_txt);

    /* Bottom 2px progress hairline */
    X.XSetForeground(u->dpy, u->gc, u->c_track);
    X.XFillRectangle(u->dpy, u->buf, u->gc, 1, BAR_H - 3, BAR_W - 2, 2);
    if (count > 0) {
        int seg_w = (BAR_W - 2) / count;
        if (seg_w < 8) seg_w = 8;
        int pos_x = 1 + ((BAR_W - 2 - seg_w) * s_idx) / (count > 1 ? count - 1 : 1);
        X.XSetForeground(u->dpy, u->gc, u->c_accent);
        X.XFillRectangle(u->dpy, u->buf, u->gc, pos_x, BAR_H - 3, seg_w, 2);
    }

    X.XCopyArea(u->dpy, u->buf, u->win, u->gc, 0, 0, BAR_W, BAR_H, 0, 0);
    X.XFlush(u->dpy);
}

static void configure_hud_window(Ui *u)
{
    Atom cardinal = 6, atom_t = 4;
    unsigned long opacity = (unsigned long)((86ULL * 0xFFFFFFFFULL) / 100ULL);
    unsigned long bypass = 2;
    unsigned long wm_hints[9] = { 1, 1, 0, 0, 0, 0, 0, 0, 0 }; /* InputHint = True (needs dials/keys) */
    unsigned long motif[5] = { 2, 0, 0, 0, 0 }; /* borderless */
    /* Use NOTIFICATION type (like nx-hist) so Enlightenment obeys exact top (x,y)
     * instead of auto-centering DIALOG windows in the middle of the screen! */
    Atom wtype = X.XInternAtom(u->dpy, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
    Atom states[3] = {
        X.XInternAtom(u->dpy, "_NET_WM_STATE_ABOVE", False),
        X.XInternAtom(u->dpy, "_NET_WM_STATE_SKIP_TASKBAR", False),
        X.XInternAtom(u->dpy, "_NET_WM_STATE_SKIP_PAGER", False),
    };
    Atom a_nh = X.XInternAtom(u->dpy, "WM_NORMAL_HINTS", False);
    Atom a_sh = X.XInternAtom(u->dpy, "WM_SIZE_HINTS", False);
    long geom[18] = {
        1 | 2 | 4 | 8 | 16 | 32 | 256 | 512,
        BAR_X, BAR_Y, BAR_W, BAR_H, BAR_W, BAR_H, BAR_W, BAR_H, 0, 0, 0, 0, 0, 0, BAR_W, BAR_H, StaticGravity
    };
    X.XStoreName(u->dpy, u->win, "NX-LutHUD");
    X.XChangeProperty(u->dpy, u->win, X.XInternAtom(u->dpy, "_NET_WM_WINDOW_TYPE", False),
                      atom_t, 32, PropModeReplace, (const unsigned char *)&wtype, 1);
    X.XChangeProperty(u->dpy, u->win, X.XInternAtom(u->dpy, "_NET_WM_STATE", False),
                      atom_t, 32, PropModeReplace, (const unsigned char *)states, 3);
    X.XChangeProperty(u->dpy, u->win, X.XInternAtom(u->dpy, "_NET_WM_BYPASS_COMPOSITOR", False),
                      cardinal, 32, PropModeReplace, (const unsigned char *)&bypass, 1);
    X.XChangeProperty(u->dpy, u->win, X.XInternAtom(u->dpy, "_NET_WM_WINDOW_OPACITY", False),
                      cardinal, 32, PropModeReplace, (const unsigned char *)&opacity, 1);
    Atom a_wm = X.XInternAtom(u->dpy, "WM_HINTS", False);
    X.XChangeProperty(u->dpy, u->win, a_wm, a_wm, 32, PropModeReplace, (const unsigned char *)wm_hints, 9);
    Atom a_m = X.XInternAtom(u->dpy, "_MOTIF_WM_HINTS", False);
    X.XChangeProperty(u->dpy, u->win, a_m, a_m, 32, PropModeReplace, (const unsigned char *)motif, 5);
    X.XChangeProperty(u->dpy, u->win, a_nh, a_sh, 32, PropModeReplace, (const unsigned char *)geom, 18);
    X.XMoveResizeWindow(u->dpy, u->win, BAR_X, BAR_Y, BAR_W, BAR_H);
}

static void write_pid_file(void)
{
    FILE *f = fopen(PID_FILE, "w");
    if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
}

static int handle_key(XKeyEvent *ev)
{
    unsigned int kc = ev->keycode;
    KeySym ks = X.XKeycodeToKeysym(ev->display, (unsigned char)kc, 0);
    const char *name = ks ? X.XKeysymToString(ks) : NULL;
    int need_redraw = 0;
    int handled_fav = 0;

    if (name) {
        if (strcmp(name, "Left") == 0 || strcmp(name, "KP_Left") == 0 ||
            strcmp(name, "XF86AudioPrev") == 0 || strcmp(name, "XF86Reload") == 0) {
            int n = scope_count(s_scope);
            if (n > 0) { s_idx = (s_idx - 1 + n) % n; schedule_apply(); need_redraw = 1; }
        } else if (strcmp(name, "Right") == 0 || strcmp(name, "KP_Right") == 0 ||
                   strcmp(name, "XF86AudioNext") == 0 || strcmp(name, "XF86Favorites") == 0) {
            int n = scope_count(s_scope);
            if (n > 0) { s_idx = (s_idx + 1) % n; schedule_apply(); need_redraw = 1; }
        } else if (strcmp(name, "Up") == 0 || strcmp(name, "KP_Up") == 0) {
            cycle_scope(-1); schedule_apply(); need_redraw = 1;
        } else if (strcmp(name, "Down") == 0 || strcmp(name, "KP_Down") == 0) {
            cycle_scope(1); schedule_apply(); need_redraw = 1;
        } else if (strcmp(name, "XF86ScrollDown") == 0) {
            if (s_pct > 0) { s_pct -= 10; if (s_pct < 0) s_pct = 0; schedule_apply(); need_redraw = 1; }
        } else if (strcmp(name, "XF86ScrollUp") == 0) {
            if (s_pct < 100) { s_pct += 10; if (s_pct > 100) s_pct = 100; schedule_apply(); need_redraw = 1; }
        } else if (strcmp(name, "Return") == 0 || strcmp(name, "KP_Enter") == 0 || strcmp(name, "space") == 0) {
            s_quit = 1; /* Keep current LUT */
        } else if (strcmp(name, "Menu") == 0 || strcmp(name, "KP_Delete") == 0 || strcmp(name, "Escape") == 0) {
            s_cancel = 1; s_quit = 1; /* Revert initial LUT */
        } else if (strcmp(name, "XF86Tools") == 0 || strcmp(name, "F1") == 0) {
            toggle_favorite_current(); handled_fav = 1; need_redraw = 1; /* Play button: one-tap favorite toggle */
        } else if (strcmp(name, "XF86HomePage") == 0) {
            s_launch_full_ui = 1; s_quit = 1; /* Fn button: full Metol 2.0 panel */
        } else if (strcmp(name, "XF86Mail") == 0) {
            s_quit = 1;
        }
    }

    if (kc == 191 && !handled_fav) { toggle_favorite_current(); need_redraw = 1; } /* Play fallback by keycode */
    if (kc == 223) { s_quit = 1; } /* WiFi toggle */
    return need_redraw;
}

int main(void)
{
    setpriority(PRIO_PROCESS, 0, 2);
    signal(SIGTERM, on_sig);
    signal(SIGINT,  on_sig);
    signal(SIGHUP,  on_sig);
    signal(SIGPIPE, SIG_IGN);

    write_pid_file();
    load_lang();
    s_reframe_blocked = check_reframe_conflict();
    load_luts();
    parse_current_state();
    init_selection();

    if (!load_libs()) { unlink(PID_FILE); return 1; }
    X.XSetErrorHandler(ignore_xerr);

    Ui u;
    memset(&u, 0, sizeof(u));
    u.dpy = X.XOpenDisplay(NULL);
    if (!u.dpy) u.dpy = X.XOpenDisplay(":0");
    if (!u.dpy) { fprintf(stderr, "nx-luthud: cannot open X display\n"); unlink(PID_FILE); return 1; }

    u.scr  = X.XDefaultScreen(u.dpy);
    u.vis  = X.XDefaultVisual(u.dpy, u.scr);
    u.cmap = X.XDefaultColormap(u.dpy, u.scr);
    int depth = X.XDefaultDepth(u.dpy, u.scr);
    Window root = X.XRootWindow(u.dpy, u.scr);

    u.c_bg          = alloc_hex(&u, "#14161A", X.XBlackPixel(u.dpy, u.scr));
    u.c_border      = alloc_hex(&u, "#3C424B", X.XWhitePixel(u.dpy, u.scr));
    u.c_border_warn = alloc_hex(&u, "#D9822B", X.XWhitePixel(u.dpy, u.scr));
    u.c_pill        = alloc_hex(&u, "#242830", X.XBlackPixel(u.dpy, u.scr));
    u.c_track       = alloc_hex(&u, "#2B3038", X.XBlackPixel(u.dpy, u.scr));
    u.c_accent      = alloc_hex(&u, "#E07A47", X.XWhitePixel(u.dpy, u.scr));
    u.c_warn        = alloc_hex(&u, "#F2B84B", X.XWhitePixel(u.dpy, u.scr));
    u.c_white       = alloc_hex(&u, "#F5F5F7", X.XWhitePixel(u.dpy, u.scr));
    u.c_muted       = alloc_hex(&u, "#B8BDC6", X.XWhitePixel(u.dpy, u.scr));

    alloc_xft_rgb(&u, &u.xc_white,  0xF5F5, 0xF5F5, 0xF7F7);
    alloc_xft_rgb(&u, &u.xc_sub,    0xC8C8, 0xCDCD, 0xD4D4);
    alloc_xft_rgb(&u, &u.xc_accent, 0xF0F0, 0x9898, 0x6868);
    alloc_xft_rgb(&u, &u.xc_warn,   0xF2F2, 0xB8B8, 0x4B4B);

    u.win = X.XCreateSimpleWindow(u.dpy, root, BAR_X, BAR_Y, BAR_W, BAR_H, 0, u.c_border, u.c_bg);
    configure_hud_window(&u);
    X.XSelectInput(u.dpy, u.win, KeyPressMask | ButtonPressMask | ExposureMask | FocusChangeMask);
    u.buf = X.XCreatePixmap(u.dpy, u.win, BAR_W, BAR_H, (unsigned int)depth);
    u.gc  = X.XCreateGC(u.dpy, u.buf, 0, NULL);

    if (X.xftlib) {
        u.xft = X.XftDrawCreate(u.dpy, u.buf, u.vis, u.cmap);
        u.font_main = X.XftFontOpenName(u.dpy, u.scr, "sans:pixelsize=21:weight=bold");
        if (!u.font_main) u.font_main = X.XftFontOpenName(u.dpy, u.scr, "fixed");
        u.font_sub = X.XftFontOpenName(u.dpy, u.scr, "sans:pixelsize=12");
        if (!u.font_sub) u.font_sub = u.font_main;
    }

    X.XMapRaised(u.dpy, u.win);
    X.XMoveResizeWindow(u.dpy, u.win, BAR_X, BAR_Y, BAR_W, BAR_H);
    X.XSetInputFocus(u.dpy, u.win, RevertToParent, CurrentTime);
    X.XSync(u.dpy, False);
    render_hud(&u);

    int xfd = X.XConnectionNumber(u.dpy);
    int ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    long long last_flag_check = 0;

    /* Clear any stale close flag left behind */
    unlink(CLOSE_FLAG);

    while (!s_quit) {
        int redraw = 0;
        long long now = now_ms();

        /* Half-press shutter S1 via evdev */
        if (ev_fd >= 0) {
            struct input_event_arm iev;
            while (read(ev_fd, &iev, sizeof(iev)) == (ssize_t)sizeof(iev)) {
                if (iev.type == EV_KEY && iev.code == KEY_LEFTMETA && iev.value == 1) {
                    s_quit = 1;
                }
            }
        }
        /* EV_S1.sh fallback flag */
        if (now - last_flag_check >= 80) {
            last_flag_check = now;
            if (access(CLOSE_FLAG, F_OK) == 0) {
                unlink(CLOSE_FLAG);
                s_quit = 1;
            }
        }

        while (X.XPending(u.dpy)) {
            XEventBuf ev;
            X.XNextEvent(u.dpy, &ev);
            if (ev.type == Expose) {
                redraw = 1;
            } else if (ev.type == KeyPress) {
                if (handle_key(&ev.xkey)) redraw = 1;
            } else if (ev.type == ButtonPress) {
                int bx = ev.xbutton.x;
                int n = scope_count(s_scope);
                if (bx < BAR_W / 3 && n > 0) {
                    s_idx = (s_idx - 1 + n) % n;
                    schedule_apply();
                    redraw = 1;
                } else if (bx > (BAR_W * 2) / 3 && n > 0) {
                    s_idx = (s_idx + 1) % n;
                    schedule_apply();
                    redraw = 1;
                } else {
                    cycle_scope(1);
                    schedule_apply();
                    redraw = 1;
                }
            } else if (ev.type == FocusOut && !s_quit) {
                X.XSetInputFocus(u.dpy, u.win, RevertToParent, CurrentTime);
            }
        }

        int prev_busy = (s_dirty_apply || s_child_pid > 0);
        if (s_fav_pid > 0 && waitpid(s_fav_pid, NULL, WNOHANG) == s_fav_pid) {
            s_fav_pid = -1;
        }
        poll_apply(0);
        int now_busy = (s_dirty_apply || s_child_pid > 0);
        if (redraw || prev_busy != now_busy) {
            render_hud(&u);
        }

        if (s_quit) break;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(xfd, &rfds);
        int maxfd = xfd;
        if (ev_fd >= 0) { FD_SET(ev_fd, &rfds); if (ev_fd > maxfd) maxfd = ev_fd; }
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = (s_dirty_apply || s_child_pid > 0) ? 25000 : 80000;
        select(maxfd + 1, &rfds, NULL, NULL, &tv);
    }

    if (s_cancel) {
        revert_initial();
    } else if (s_dirty_apply || s_child_pid > 0) {
        /* Flush pending LUT before exit so half-press shoots what the bar shows */
        poll_apply(1);
    }
    if (s_fav_pid > 0) {
        waitpid(s_fav_pid, NULL, 0);
        s_fav_pid = -1;
    }

    if (ev_fd >= 0) close(ev_fd);
    if (X.xftlib) {
        if (u.font_sub && u.font_sub != u.font_main) X.XftFontClose(u.dpy, u.font_sub);
        if (u.font_main) X.XftFontClose(u.dpy, u.font_main);
        if (u.xft) X.XftDrawDestroy(u.xft);
    }
    if (u.gc) X.XFreeGC(u.dpy, u.gc);
    if (u.buf) X.XFreePixmap(u.dpy, u.buf);
    if (u.win) X.XDestroyWindow(u.dpy, u.win);
    X.XCloseDisplay(u.dpy);
    unlink(PID_FILE);

    if (s_launch_full_ui) {
        launch_full_panel_detached();
    }
    return 0;
}
