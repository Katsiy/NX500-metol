/* NX-KS menus + persistent FilmLab/LUT strip. Nuklear / Xlib / Xft, no EFL.
 * The viewfinder stays on its existing camera plane: no frame capture or blit.
 * Rendering is event driven; the only timer is backend/debounce housekeeping.
 */
#define _POSIX_C_SOURCE 200809L
#define NXUI_NK_IMPLEMENT
#include "nxui_internal.h"

#include <X11/Xft/Xft.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>

#if defined(__arm__) && defined(__GLIBC__)
/* glibc 2.13 with -nostdlib exports __xstat@@GLIBC_2.4 but omits libc_nonshared.a's stat wrapper. */
extern int __xstat(int ver, const char *path, struct stat *buf);
static int nx_stat(const char *path, struct stat *buf) { return __xstat(3, path, buf); }
#else
static int nx_stat(const char *path, struct stat *buf) { return stat(path, buf); }
#endif

/* evdev（S1 半按快门）：结构手动定义，不依赖内核头 */
struct input_event { long tv_sec, tv_usec; unsigned short type, code; int value; };
#define EV_KEY 1

struct nx_item items[NXUI_MAX_ITEMS];
const char *root = "/opt/usr/nx-ks";
int item_count, menu, page, menu_cursor, live, dirty = 1, quit;
int native_theme;

struct nx_layer layers[NLAYER];
struct nx_layer *cur = &layers[L_PW];
const char *lut_path_std, *lut_path_vlog;
int lut_scope;
char scope_key[2][96];
char return_menu[NXUI_PATH];

static int frame_ms = 100;
static int bench_frames;
static long long draw_total_ms;
static int draw_calls;

int close_after_child;
int ui_mode = UI_BROWSE;
int confirm_del;
long long confirm_del_at;
int mix_a = -1, mix_b = -1;
int mix_ra = 100, mix_rb = 100;
int mix_focus;
char mix_key_a[96], mix_key_b[96];
static int pending_blend_active, pending_blend_r, pending_blend_s;
static char pending_blend_a[64], pending_blend_b[64];

static int refresh_pending, refresh_after;
int press_active, press_x, press_y;
long long press_at;
const char *inputlog_path;
FILE *inputlog;
static int drain_on_close;

const char *state_dir;
static char last_choice[96];
static char enum_cache[16];
static long long enum_cache_ms;
static long long close_flag_check;
static int ev_fd = -1;

int busy_kind;
static int child_fd = -1, output_len, child_timed_out;
pid_t child;
static long long child_started, lifetime;
static long long service_due;
struct nx_services services;
static const char *net_dir = "/proc/net";
static int backend_phase, busy_recipe = -1, busy_layer = L_PW, pipe_eof;
static char output[65536];
char status[384] = "选择配方以预览 · 保存后保留设置";
static int output_overflow;
const char *engine_argv[9];

char banner[256];
static long long banner_until, banner_check;
char dialog[1024];
int dialog_on;
struct nk_rect dialog_close;

char menu_path[NXUI_PATH];
char parent_menu[NXUI_PATH];
static struct { char path[NXUI_PATH]; int page, cursor; } menu_history[MENU_HISTORY_MAX];
int menu_history_n;
static char pending_menu[NXUI_PATH];

static volatile sig_atomic_t interrupted;
static volatile sig_atomic_t wake_requested;
static int daemon_mode;
int lut_strength = 100;
int lut_running_strength = 100;
static long long lut_cooldown_until;
static time_t layer_mtime[NLAYER];
static off_t layer_size[NLAYER];

char exec_arg1[96], exec_arg2[96], exec_arg3[96], exec_arg4[16];
Display *display;
Window window;
int screen, width, height;
struct nk_context *ctx;

long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void on_signal(int sig) { (void)sig; interrupted = 1; }
static void on_wake(int sig) { (void)sig; wake_requested = 1; }
static void on_child(int sig) { (void)sig; }

void message(const char *s) {
    snprintf(status, sizeof status, "%s", s);
    dirty = 1;
}

const char *base_name(const char *p) {
    const char *last = strrchr(p, '/');
    return last ? last + 1 : p;
}

static int services_visible(void) {
    int i;
    if (!menu) return 0;
    for (i = page * MENU_PAGE; i < item_count && i < page * MENU_PAGE + MENU_PAGE; i++)
        if (!strcmp(base_name(items[i].command), "telnet_toggle.sh")) return 1;
    return 0;
}

static void refresh_services(int force) {
    struct nx_services next;
    char label[192];
    if (!force && (!services_visible() || now_ms() < service_due)) return;
    nx_services_read(&next, net_dir);
    service_due = now_ms() + 1000;
    if (!nx_services_equal(&services, &next)) {
        services = next;
        dirty = 1;
        nx_services_label(&services, label, sizeof label);
        fprintf(stderr, "SERVICES known=%d telnet=%d ftp=%d label=%s\n",
                services.known, services.telnet, services.ftp, label);
    }
}

void preview_status(void) {
    struct nx_layer *bl = &layers[busy_layer];
    if (child && busy_kind == 1 && bl->q.desired >= 0 && bl->q.desired != bl->q.running)
        snprintf(status, sizeof status, "已选择 %s · 等待当前预览完成", bl->rec[bl->q.desired].label);
    else if (child && busy_kind == 1 && busy_recipe >= 0) {
        if (busy_layer == L_LUT && lut_strength < 100)
            snprintf(status, sizeof status, "%s：%s（强度 %d%%）",
                     backend_phase == 2 ? "正在确认" : (bl->q.committing ? "正在保存" : "正在发送"),
                     bl->rec[busy_recipe].label, lut_strength);
        else
            snprintf(status, sizeof status, "%s：%s",
                     backend_phase == 2 ? "正在确认" : (bl->q.committing ? "正在保存" : "正在发送"),
                     bl->rec[busy_recipe].label);
    } else if (lut_mode && lut_strength < 100)
        snprintf(status, sizeof status, "强度 %d%% · %s", lut_strength, recipes[selected].label);
    else
        snprintf(status, sizeof status, "%s：%s", live ? "准备预览" : "演示选择", recipes[selected].label);
    dirty = 1;
}

int checked(const char *name) {
    char path[NXUI_PATH];
    snprintf(path, sizeof path, "%s/auto/%s", root, base_name(name));
    return access(path, F_OK) == 0;
}

int menu_rows(void) {
    int n = item_count;
    if (n > MENU_PAGE) n = MENU_PAGE;
    if (n < 1) n = 1;
    return (n + MENU_COLS - 1) / MENU_COLS;
}

int menu_pages(void) {
    return item_count > 0 ? (item_count + MENU_PAGE - 1) / MENU_PAGE : 1;
}

void resize_panel(void) {
    height = 208;
    if (menu) {
        int rows = menu_rows();
        int row_h = (rows <= 2 && menu_pages() == 1) ? 52 : (native_theme ? 44 : 40);
        height = 24 + rows * row_h + (menu_pages() > 1 ? 80 : 52);
        if (height < 208) height = 208;
    }
    if (height > DisplayHeight(display, screen)) height = DisplayHeight(display, screen);
    XMoveResizeWindow(display, window, (DisplayWidth(display, screen) - width) / 2,
                      DisplayHeight(display, screen) - height, (unsigned)width, (unsigned)height);
    nk_xsurf_resize(xlib.surf, (unsigned)width, (unsigned)height);
    dirty = 1;
}

void set_layer(int want) {
    if (want < 0 || want >= NLAYER || (!preset_view && want == (int)(cur - layers))) return;
    if (!preset_view && cur->q.desired >= 0) cur->q.due = 0;
    preset_view = 0;
    confirm_preset_op = 0;
    cur = &layers[want];
    ui_mode = UI_BROWSE;
    confirm_del = 0;
    press_active = 0;
    if (want == L_LUT) refresh_active_lut();
    else refresh_active_pw();
    fprintf(stderr, "LAYER %s entries=%d sel=%d\n", lut_mode ? "lut" : "pw", count, selected);
    message(lut_mode ? "LUT 层 · 选中即写 A18 槽" : "FilmLab 层 · 选中即推 PW");
    dirty = 1;
}

void set_preset_view(void) {
    if (preset_view) return;
    if (cur->q.desired >= 0) cur->q.due = 0;
    preset_view = 1;
    ui_mode = UI_BROWSE;
    confirm_del = 0;
    confirm_preset_op = 0;
    press_active = 0;
    refresh_active_lut();
    refresh_active_pw();
    fprintf(stderr, "LAYER preset entries=%d sel=%d\n", NXUI_MAX_PRESETS, preset_sel);
    message("我的预设 · 一键应用 LUT + FilmLab 组合");
    dirty = 1;
}

static int scope_sel(void) {
    int i, n = layers[L_LUT].n;
    if (!scope_key[lut_scope][0]) return 0;
    for (i = 0; i < n; i++)
        if (!strcmp(layers[L_LUT].rec[i].key, scope_key[lut_scope])) return i;
    return 0;
}

void toggle_lut_scope(void) {
    struct nx_layer *L = &layers[L_LUT];
    const char *path;
    int next = !lut_scope, n;
    if (child) { message("正在应用 · 完成后再切范围"); return; }
    if (next && (!lut_path_vlog || !*lut_path_vlog)) { message("没有配 vlog 表清单"); return; }
    if (L->sel >= 0 && L->sel < L->n)
        snprintf(scope_key[lut_scope], sizeof scope_key[0], "%s", L->rec[L->sel].key);
    lut_scope = next;
    path = lut_scope ? lut_path_vlog : lut_path_std;
    L->path = path;
    L->q.desired = L->q.applied = -1;
    n = nx_load_recipes(path, L->rec, NXUI_MAX_RECIPES);
    L->n = n > 0 ? n : 0;
    lut_fav_only = 0;
    load_lut_favs();
    L->sel = scope_sel();
    mix_a = mix_b = -1;
    mix_key_a[0] = mix_key_b[0] = 0;
    if (ui_mode == UI_MIX) ui_mode = UI_BROWSE;
    fprintf(stderr, "SCOPE %s entries=%d sel=%d path=%s\n",
            lut_scope ? "vlog" : "std", L->n, L->sel, path);
    if (L->n <= 0)
        message(lut_scope ? "V-Log 表目录为空 · 先导入 vlog 表" : "LUT 库为空");
    else
        message(lut_scope ? "V-Log 表 · 按对数域输入做的，配 V-Log 素材"
                          : "标准表 · 再点 LUT 页签可切到 V-Log 表");
    dirty = 1;
}

int load_menu(const char *source) {
    static struct nx_item pending[NXUI_MAX_ITEMS];
    char next[NXUI_PATH], parent[NXUI_PATH] = "";
    int n, i, kept = 0;
    if (!nx_menu_path(root, source, next, sizeof next)) {
        fprintf(stderr, "MENU FAIL path source=%s root=%s\n", source, root);
        message("菜单读取失败 · 详情见日志");
        return 0;
    }
    if ((n = nx_load_menu(next, pending, NXUI_MAX_ITEMS)) <= 0) {
        fprintf(stderr, "MENU FAIL parse file=%s items=%d\n", next, n);
        message("菜单读取失败 · 详情见日志");
        return 0;
    }
    if (strcmp(base_name(next), "gui_ini.NX500"))
        nx_menu_path(root, "gui_ini.NX500", parent, sizeof parent);
    for (i = 0; i < n; i++) {
        const struct nx_item *it = &pending[i];
        if (it->command[0] == '@' &&
            (!strcmp(it->label, "返回") || !strcmp(it->label, "GO BACK") ||
             !strcmp(it->label, "Back"))) {
            if (!nx_menu_path(root, it->command, parent, sizeof parent)) {
                message("菜单读取失败 · 详情见日志");
                return 0;
            }
            continue;
        }
        if (kept != i) pending[kept] = pending[i];
        kept++;
    }
    n = kept;
    if (!n) { message("菜单读取失败 · 详情见日志"); return 0; }
    memcpy(items, pending, (size_t)n * sizeof *items);
    snprintf(menu_path, sizeof menu_path, "%s", next);
    snprintf(parent_menu, sizeof parent_menu, "%s", parent);
    item_count = n;
    page = 0;
    menu_cursor = 0;
    menu = 1;
    fprintf(stderr, "MENU file=%s items=%d\n", menu_path, item_count);
    resize_panel();
    return 1;
}

int enter_menu(const char *source) {
    char previous[NXUI_PATH];
    int previous_page = page, previous_cursor = menu_cursor;
    if (menu_history_n >= MENU_HISTORY_MAX) {
        message("菜单层级过深 · 请先返回");
        return 0;
    }
    snprintf(previous, sizeof previous, "%s", menu_path);
    if (!load_menu(source)) return 0;
    if (previous[0] && strcmp(previous, menu_path)) {
        snprintf(menu_history[menu_history_n].path, NXUI_PATH, "%s", previous);
        menu_history[menu_history_n].page = previous_page;
        menu_history[menu_history_n++].cursor = previous_cursor;
    }
    return 1;
}

void back_menu(void) {
    if (menu_history_n) {
        int at = menu_history_n - 1;
        if (load_menu(menu_history[at].path)) {
            page = menu_history[at].page;
            if (page >= menu_pages()) page = menu_pages() - 1;
            menu_cursor = menu_history[at].cursor;
            if (menu_cursor < page * MENU_PAGE || menu_cursor >= item_count)
                menu_cursor = page * MENU_PAGE;
            menu_history_n = at;
        }
    } else if (parent_menu[0]) {
        char target[NXUI_PATH];
        snprintf(target, sizeof target, "%s", parent_menu);
        load_menu(target);
    }
}

void choose(int index) {
    int next;
    if (count <= 0 || queue.close_requested) return;
    next = ((index % count) + count) % count;
    if (lut_mode) {
        if (next != selected) lut_strength = 100;
        compare_active = 0;
    }
    selected = next;
    queue.applied = -1;
    nx_queue_select(&queue, selected, now_ms());
    preview_status();
}

void choose_step(int delta) {
    if (preset_view) {
        preset_sel = ((preset_sel + delta) % NXUI_MAX_PRESETS + NXUI_MAX_PRESETS) % NXUI_MAX_PRESETS;
        confirm_preset_op = 0;
        dirty = 1;
        return;
    }
    if (lut_mode && lut_fav_only && !lut_scope && lut_fav_count > 0) {
        int pos = lut_vis_pos(selected);
        int npos = ((pos + delta) % lut_fav_count + lut_fav_count) % lut_fav_count;
        choose(lut_fav_idx[npos]);
        return;
    }
    choose(selected + delta);
}

static void read_output(void) {
    char buf[512];
    ssize_t n;
    if (child_fd < 0) return;
    while ((n = read(child_fd, buf, sizeof buf)) > 0) {
        int keep = (int)n;
        if (keep > (int)sizeof(output) - 1 - output_len) output_overflow = 1;
        if (keep > (int)sizeof(output) - 1 - output_len) keep = (int)sizeof(output) - 1 - output_len;
        if (keep > 0) {
            memcpy(output + output_len, buf, (size_t)keep);
            output_len += keep;
        }
    }
    if (n == 0) pipe_eof = 1;
    output[output_len] = 0;
    if (busy_kind == 1 && backend_phase != 2 && strstr(output, "NXUI_STAGE restore")) {
        backend_phase = 2;
        preview_status();
    }
}

int start_child(int kind, int index, const char *command) {
    int pipefd[2];
    pid_t pid;
    if (child) return 0;
    if (!live) {
        if (kind == 1) {
            nx_queue_done(&queue, 1);
            message("演示模式 · 已选择，未写入相机");
            if (queue.committing) quit = 1;
        } else {
            message("演示模式 · 未执行菜单命令");
        }
        return 1;
    }
    if (pipe(pipefd) < 0) return 0;
    pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return 0; }
    if (pid == 0) {
        char envpath[1024];
        const char *old = getenv("PATH");
        setpgid(0, 0);
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        close(ConnectionNumber(display));
        if (chdir(root) != 0) _exit(126);
        snprintf(envpath, sizeof envpath, "%s:%s", root, old ? old : "/usr/bin:/bin");
        setenv("PATH", envpath, 1);
        if (kind == 1 && enum_cache[0]) setenv("FILMLAB_ENUM_CACHE", enum_cache, 1);
        if (kind == 1) {
            if (lut_mode) setpriority(PRIO_PROCESS, 0, 5);
            if (lut_mode && live && lut_strength < 100) {
                char pbuf[8];
                snprintf(pbuf, sizeof pbuf, "%d", lut_strength < 0 ? 0 : lut_strength);
                execl("/bin/sh", "sh", engine, "strength", recipes[index].key, pbuf, (char *)0);
            } else {
                const char *action = lut_mode ? (live ? "apply" : "status")
                                    : (queue.committing ? "commit" : "preview");
                execl("/bin/sh", "sh", engine, action, recipes[index].key, (char *)0);
            }
        } else if (kind == 12 || kind == 14 || kind == 15 || kind == 16) {
            if (kind == 14 || kind == 15) setpriority(PRIO_PROCESS, 0, 5);
            execv("/bin/sh", (char *const *)engine_argv);
        } else if (kind == 7) {
            execl("/bin/sh", "sh", engine, "neutral", (char *)0);
        } else if (kind == 8 || kind == 13) {
            setpriority(PRIO_PROCESS, 0, 5);
            execl("/bin/sh", "sh", layers[L_LUT].eng, "off", (char *)0);
        } else {
            execl("/bin/bash", "bash", "-c", command, (char *)0);
        }
        _exit(127);
    }
    setpgid(pid, pid);
    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
    child_fd = pipefd[0];
    child = pid;
    busy_kind = kind;
    busy_recipe = index;
    busy_layer = (int)(cur - layers);
    backend_phase = 0;
    pipe_eof = 0;
    if (kind == 1 && busy_layer == L_LUT) lut_running_strength = lut_strength;
    child_started = now_ms();
    child_timed_out = 0;
    output_len = 0;
    output_overflow = 0;
    output[0] = 0;
    if (kind == 1) preview_status();
    else message("正在执行…");
    return 1;
}

static int lut_unsettled(void) {
    struct nx_queue *q = &layers[L_LUT].q;
    return q->desired >= 0 && q->desired != q->applied;
}

static void dispatch_pending(void) {
    int L, saved = (int)(cur - layers), idx;
    long long now = now_ms();
    for (L = 0; L < NLAYER && !child; L++) {
        cur = &layers[L];
        if (L == L_LUT && !queue.close_requested && now < lut_cooldown_until) continue;
        while (!child && (idx = nx_queue_take(&queue, now)) >= 0) {
            if (lut_mode && queue.close_requested) drain_on_close = 1;
            if (!start_child(1, idx, NULL)) {
                drain_on_close = 0;
                nx_queue_done(&queue, 0);
                message("后端启动失败");
            }
        }
    }
    cur = &layers[saved];
}

static int rebuild_lut_list(const char *text);
static int reload_recipes_file(void);

static void poll_child(void) {
    int code, success, was_commit;
    pid_t result;
    if (!child) return;
    read_output();
    result = waitpid(child, &code, WNOHANG);
    if (result == 0) {
        long long age = now_ms() - child_started;
        int slow = (busy_layer == L_LUT && (busy_kind == 1 || busy_kind == 8)) ||
                   busy_kind == 9 || busy_kind == 13 || busy_kind == 14 || busy_kind == 15;
        long long limit = slow ? 30000 : 12000;
        long long grace = slow ? 5000 : 1000;
        if (age > limit && !child_timed_out) {
            child_timed_out = 1;
            kill(-child, SIGTERM);
            message("后端超时 · 正在停止，请检查相机状态");
        }
        if (age > limit + grace) kill(-child, SIGKILL);
        return;
    }
    if (result < 0 && errno == EINTR) return;
    read_output();
    close(child_fd);
    child_fd = -1;
    child = 0;
    success = result > 0 && !child_timed_out && !output_overflow &&
              WIFEXITED(code) && WEXITSTATUS(code) == 0 &&
              !strstr(output, "VERIFY-FAIL") && !strstr(output, "REJECT");
    fprintf(stderr, "BACKEND kind=%d ok=%d elapsed_ms=%lld output=%s\n",
            busy_kind, success, now_ms() - child_started, output);
    if (busy_kind == 1) {
        struct nx_layer *bl = &layers[busy_layer];
        was_commit = bl->q.committing;
        nx_queue_done(&bl->q, success);
        if (busy_layer == L_LUT) {
            lut_cooldown_until = now_ms() + 80;
            if (success && busy_recipe >= 0 && busy_recipe < bl->n)
                note_lut_applied_single(bl->rec[busy_recipe].key, lut_running_strength);
            refresh_active_lut();
            if (success && bl->q.desired == busy_recipe && lut_strength != lut_running_strength) {
                bl->q.applied = -1;
                if (bl->q.due < lut_cooldown_until) bl->q.due = lut_cooldown_until;
            }
        } else {
            if (success && busy_recipe >= 0 && busy_recipe < bl->n)
                note_pw_applied(bl->rec[busy_recipe].key);
            refresh_active_pw();
        }
        if ((bl->q.desired >= 0 && bl->q.desired != busy_recipe) ||
            (busy_layer == L_LUT && bl->q.desired == busy_recipe && bl->q.applied < 0))
            preview_status();
        else if (success) {
            if (busy_layer == L_LUT && lut_running_strength < 100)
                snprintf(status, sizeof status, "已发送：%s（强度 %d%%）",
                         bl->rec[busy_recipe].label, lut_running_strength);
            else
                snprintf(status, sizeof status, "已发送：%s", bl->rec[busy_recipe].label);
            dirty = 1;
        } else {
            message("应用失败 · 可重新选择以重试");
        }
        if (was_commit && success) quit = 1;
        if (!success && drain_on_close) { quit = 1; bl->q.close_requested = 0; }
        else if (!success) { bl->q.close_requested = 0; bl->q.commit_requested = 0; }
        drain_on_close = 0;
    } else if (busy_kind == 3) {
        if (success && enter_menu(pending_menu)) message("请选择菜单项");
        else message("子菜单生成失败 · 可重新进入");
        pending_menu[0] = 0;
    } else if (busy_kind == 4) {
        refresh_services(1);
        if (!services.known) message("服务状态读取失败 · 请重试");
        else {
            snprintf(status, sizeof status, "%sTelnet 已%s · FTP 已%s",
                     success ? "" : "未完全成功 · ",
                     services.telnet ? "开启" : "关闭",
                     services.ftp ? "开启" : "关闭");
            dirty = 1;
        }
    } else if (busy_kind == 6) {
        char *p = strstr(output, "(0x");
        if (p) {
            char *q = p + 1, *e = strchr(q, ')');
            if (e && e - q < (int)sizeof enum_cache) {
                memcpy(enum_cache, q, (size_t)(e - q));
                enum_cache[e - q] = 0;
                enum_cache_ms = now_ms();
                dirty = 1;
            }
        }
    } else if (busy_kind == 7) {
        if (success) note_pw_cleared();
        refresh_active_pw();
        message(success ? "已还原中性 · 切档或重启回原厂" : "还原失败 · 详情见日志");
    } else if (busy_kind == 8) {
        compare_active = 0;
        if (success) note_lut_cleared();
        refresh_active_lut();
        message(success ? "已重置为原厂滤镜" : "还原失败 · 详情见日志");
    } else if (busy_kind == 13) {
        refresh_active_lut();
        if (success) {
            compare_active = 1;
            fprintf(stderr, "COMPARE on key=%s pct=%d\n", compare_key, compare_strength);
            message("临时对比中 · 点「返回效果」恢复 LUT");
        } else {
            message("原厂对比失败 · 详情见日志");
        }
    } else if (busy_kind == 14) {
        if (success) {
            if (compare_is_blend)
                note_lut_applied_blend(compare_key, compare_r, compare_b_key, compare_s);
            else
                note_lut_applied_single(compare_key, compare_strength);
        }
        refresh_active_lut();
        if (success) {
            compare_active = 0;
            fprintf(stderr, "COMPARE off\n");
            message("已返回 LUT 效果");
        } else {
            message("恢复 LUT 失败 · 详情见日志");
        }
    } else if (busy_kind == 15) {
        if (success && preset_apply_slot >= 0 && preset_apply_slot < NXUI_MAX_PRESETS) {
            const struct nx_preset *pr = &presets[preset_apply_slot];
            if (pr->lut_is_blend)
                note_lut_applied_blend(pr->lut_key, pr->lut_ratio, pr->lut_b_key, pr->lut_strength);
            else
                note_lut_applied_single(pr->lut_key, pr->lut_strength);
        }
        refresh_active_lut();
        if (!success) {
            preset_apply_stage = 0;
            message("预设 LUT 应用失败 · 详情见日志");
        } else if (preset_apply_slot >= 0 && preset_apply_slot < NXUI_MAX_PRESETS &&
                   presets[preset_apply_slot].pw_key[0] &&
                   strcmp(presets[preset_apply_slot].pw_key, "-") != 0) {
            const char *pk = presets[preset_apply_slot].pw_key;
            int j;
            for (j = 0; j < layers[L_PW].n; j++)
                if (!strcmp(layers[L_PW].rec[j].key, pk)) { layers[L_PW].sel = j; break; }
            snprintf(exec_arg1, sizeof exec_arg1, "%s", pk);
            engine_argv[0] = "sh";
            engine_argv[1] = layers[L_PW].eng;
            engine_argv[2] = "commit";
            engine_argv[3] = exec_arg1;
            engine_argv[4] = NULL;
            preset_apply_stage = 2;
            if (start_child(16, -1, NULL)) {
                snprintf(status, sizeof status, "2/2 应用 FilmLab：%s…", pk);
                dirty = 1;
            } else {
                preset_apply_stage = 0;
                message("预设 FilmLab 启动失败");
            }
        } else {
            preset_apply_stage = 0;
            message("预设已生效");
        }
    } else if (busy_kind == 16) {
        if (success && preset_apply_slot >= 0 && preset_apply_slot < NXUI_MAX_PRESETS)
            note_pw_applied(presets[preset_apply_slot].pw_key);
        refresh_active_pw();
        preset_apply_stage = 0;
        message(success ? "预设已生效" : "预设 FilmLab 应用失败 · 详情见日志");
    } else if (busy_kind == 9) {
        if (!success) {
            FILE *bf = fopen("/tmp/nxui-banner", "w");
            if (bf) { fprintf(bf, "%s\t5\n", "图传启动失败 · 见 /tmp/nxui-rvf.log"); fclose(bf); }
        }
        quit = 1;
    } else if (busy_kind == 10) {
        char one[160];
        size_t n = 0;
        const char *p;
        for (p = output; *p && n + 1 < sizeof one; p++)
            one[n++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
        one[n] = 0;
        if (success) { snprintf(status, sizeof status, "图传 %s", one); dirty = 1; }
        else message("图传状态读取失败");
    } else if (busy_kind == 11) {
        char cmd[256];
        if (!success) message("图传状态读取失败");
        else if (strstr(output, "running=1")) {
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh stop >/tmp/nxui-rvf.log 2>&1", root);
            if (start_child(2, -1, cmd)) message("正在停止图传…");
            else message("图传停止失败");
        } else if (!focus_saved || prev_focus == None) {
            message("找不到原厂窗口 · 无法启动图传");
        } else {
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh start %lu >/tmp/nxui-rvf.log 2>&1",
                     root, (unsigned long)prev_focus);
            if (!start_child(9, -1, cmd)) message("图传启动失败 · 无法创建进程");
            else {
                restore_focus();
                XUnmapWindow(display, window);
                XSync(display, False);
                panel_unmapped = 1;
            }
        }
    } else if (busy_kind == 5) {
        int saved = (int)(cur - layers);
        cur = &layers[L_LUT];
        if (!success) message("库列表刷新失败 · 见 /tmp/nxui.log");
        else if (rebuild_lut_list(output)) message("库已刷新");
        else message("库读空了 · 保留原列表");
        cur = &layers[saved];
    } else {
        if (busy_kind == 12) {
            if (success && pending_blend_active) {
                note_lut_applied_blend(pending_blend_a, pending_blend_r,
                                       pending_blend_b, pending_blend_s);
            }
            pending_blend_active = 0;
            refresh_active_lut();
        }
        if (!success) message(refresh_after ? "操作失败 · 详情见日志" : "命令失败 · 详情见日志");
        else if (refresh_after) { refresh_pending = refresh_after; message("已完成 · 正在刷新库"); }
        else if (close_after_child) { /* fall through to the close chain */ }
        else {
            const char *e = output, *hit = NULL;
            size_t hitlen = 0;
            while (*e) {
                const char *nl = strchr(e, '\n');
                size_t len = nl ? (size_t)(nl - e) : strlen(e);
                if ((len > 3 && (!strncmp(e, "ERR", 3) || !strncmp(e, "FAIL", 4))) ||
                    (len > 6 && !strncmp(e, "REJECT", 6)) ||
                    (len > 4 && (!strncmp(e, "RVF_", 4) || !strncmp(e, "VIDEO_", 6)))) {
                    hit = e;
                    hitlen = len;
                }
                if (!nl) break;
                e = nl + 1;
            }
            if (hit) {
                char tmp[192];
                if (hitlen > sizeof tmp - 1) hitlen = sizeof tmp - 1;
                memcpy(tmp, hit, hitlen);
                tmp[hitlen] = 0;
                message(tmp);
            } else {
                message("命令已完成");
            }
        }
        refresh_after = 0;
        if (close_after_child) {
            close_after_child = 0;
            if (success) { quit = 1; queue.close_requested = 1; }
        }
    }
    dirty = 1;
}

static int find_key(const char *k) {
    int i;
    if (!k || !*k) return -1;
    for (i = 0; i < count; i++) if (!strcmp(recipes[i].key, k)) return i;
    return -1;
}

int run_engine(const char *verb, const char *a1, const char *a2, const char *a3, int refresh) {
    return run_engine4(verb, a1, a2, a3, NULL, refresh);
}

int run_engine4(const char *verb, const char *a1, const char *a2,
                const char *a3, const char *a4, int refresh) {
    int n = 0;
    engine_argv[n++] = "sh";
    engine_argv[n++] = engine;
    engine_argv[n++] = verb;
    if (a1) engine_argv[n++] = a1;
    if (a2) engine_argv[n++] = a2;
    if (a3) engine_argv[n++] = a3;
    if (a4) engine_argv[n++] = a4;
    engine_argv[n] = NULL;
    refresh_after = refresh;
    if (!start_child(12, -1, NULL)) { refresh_after = 0; return 0; }
    return 1;
}

int busy_guard(void) {
    if (child) {
        fprintf(stderr, "LIB busy kind=%d, request ignored\n", busy_kind);
        message("正在执行 · 请稍候");
        return 1;
    }
    return 0;
}

void lib_delete(int idx) {
    if (idx < 0 || idx >= count || busy_guard()) return;
    if (!confirm_del) {
        confirm_del = 1;
        confirm_del_at = now_ms();
        snprintf(status, sizeof status, "%s下架「%s」？再点一次删除确认",
                 lut_mode ? "" : "永久删除配方「", lut_mode ? "" : recipes[idx].label);
        if (!lut_mode)
            snprintf(status, sizeof status, "永久删除「%s」？再点一次确认（有备份）", recipes[idx].label);
        dirty = 1;
        return;
    }
    confirm_del = 0;
    if (lut_mode) {
        if (run_engine("del", recipes[idx].key, NULL, NULL, 1)) message("正在移到 _trash…");
    } else if (run_engine("lib", "del", recipes[idx].key, NULL, 2)) {
        message("正在删除配方…");
    }
}

void lib_move(int idx, int delta) {
    const char *dir = delta < 0 ? "up" : "down";
    if (idx < 0 || idx >= count || busy_guard()) return;
    if (lut_mode) {
        if (run_engine("move", recipes[idx].key, dir, NULL, 1)) message("正在调整顺序…");
    } else if (run_engine("lib", "move", recipes[idx].key, dir, 2)) {
        message("正在调整顺序…");
    }
}

void mix_ratio(int *r, int *s) {
    int sum = mix_ra + mix_rb;
    if (sum <= 0) { *r = 0; *s = 0; return; }
    *r = (mix_rb * 100 + sum / 2) / sum;
    *s = sum > 100 ? 100 : sum;
}

void mix_apply(void) {
    char rbuf[8], sbuf[8];
    int r, s;
    if (!lut_mode) { message("混合只在 LUT 面板可用"); return; }
    if (mix_a < 0 || mix_b < 0) { message("先在浏览态长按标记 A 和 B"); return; }
    if (mix_a == mix_b) { message("A 和 B 是同一张 · 再标一个别的"); return; }
    if (mix_ra + mix_rb <= 0) { message("两个强度都是 0 · 没有可混合的"); return; }
    mix_ratio(&r, &s);
    if (busy_guard()) return;
    snprintf(rbuf, sizeof rbuf, "%d", r);
    snprintf(sbuf, sizeof sbuf, "%d", s);
    if (run_engine4("blend", recipes[mix_a].key, rbuf, recipes[mix_b].key, sbuf, 0)) {
        pending_blend_active = 1;
        snprintf(pending_blend_a, sizeof pending_blend_a, "%s", recipes[mix_a].key);
        snprintf(pending_blend_b, sizeof pending_blend_b, "%s", recipes[mix_b].key);
        pending_blend_r = r;
        pending_blend_s = s;
        compare_active = 0;
        queue.applied = -1;
        queue.desired = -1;
        snprintf(status, sizeof status, "正在混合 %s × %s（比例 %d%% · 强度 %d%%）…",
                 recipes[mix_a].label, recipes[mix_b].label, r, s);
        dirty = 1;
    }
}

static void write_recipes_file(void) {
    char tmp[300], line[256];
    FILE *f;
    int i;
    if (!lut_mode || !recipes_path_global) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", recipes_path_global);
    if (!(f = fopen(tmp, "w"))) return;
    for (i = 0; i < count; i++) {
        snprintf(line, sizeof line, "%s|%s|%d|0|0|0|0|0|0\n",
                 recipes[i].key, recipes[i].label, recipes[i].value[0] ? 1 : 0);
        fputs(line, f);
    }
    if (fclose(f) == 0) {
        if (rename(tmp, recipes_path_global) != 0) unlink(tmp);
    }
}

static int rebuild_lut_list(const char *text) {
    static struct nx_recipe tmp[NXUI_MAX_RECIPES];
    int n = 0;
    const char *p = text;
    char keep[96];
    int keep_idx = (selected >= 0 && selected < count) ? selected : 0;
    snprintf(keep, sizeof keep, "%s", count > 0 ? recipes[keep_idx].key : "");
    while (p && *p && n < NXUI_MAX_RECIPES) {
        size_t len = strcspn(p, "\n"), copy = len;
        if (copy >= sizeof tmp[n].key - 1) copy = sizeof tmp[n].key - 1;
        if (len > 0) {
            memcpy(tmp[n].key, p, copy);
            tmp[n].key[copy] = 0;
            tmp[n].key[strcspn(tmp[n].key, "\r")] = 0;
        }
        p += len;
        if (*p) p++;
        if (!tmp[n].key[0]) continue;
        if (!strncmp(tmp[n].key, "OK ", 3) || !strncmp(tmp[n].key, "ERR ", 4) ||
            !strncmp(tmp[n].key, "NEXT ", 5) || !strncmp(tmp[n].key, "WARN ", 5) ||
            !strncmp(tmp[n].key, "HINT ", 5) || tmp[n].key[0] == '#') continue;
        if (!nx_key_valid(tmp[n].key)) continue;
        memset(tmp[n].label, 0, sizeof tmp[n].label);
        strcpy(tmp[n].label, tmp[n].key);
        n++;
    }
    if (n <= 0) { fprintf(stderr, "REFRESH lut: empty list, keeping %d entries\n", count); return 0; }
    memcpy(recipes, tmp, (size_t)n * sizeof *recipes);
    count = n;
    selected = find_key(keep);
    if (selected < 0) selected = 0;
    mix_a = find_key(mix_key_a);
    mix_b = find_key(mix_key_b);
    load_lut_favs();
    write_recipes_file();
    fprintf(stderr, "REFRESH lut: entries=%d sel=%d fav=%d mix=%d/%d\n",
            count, selected, lut_fav_count, mix_a, mix_b);
    return 1;
}

static int reload_recipes_file(void) {
    static struct nx_recipe tmp[NXUI_MAX_RECIPES];
    char keep[96];
    int n, keep_idx = (selected >= 0 && selected < count) ? selected : 0;
    snprintf(keep, sizeof keep, "%s", count > 0 ? recipes[keep_idx].key : "");
    n = nx_load_recipes(recipes_path_global, tmp, NXUI_MAX_RECIPES);
    if (n <= 0) { fprintf(stderr, "REFRESH recipes: reload failed (%d)\n", n); return 0; }
    memcpy(recipes, tmp, (size_t)n * sizeof *recipes);
    count = n;
    selected = find_key(keep);
    if (selected < 0) selected = 0;
    mix_a = find_key(mix_key_a);
    mix_b = find_key(mix_key_b);
    fprintf(stderr, "REFRESH recipes: entries=%d sel=%d\n", count, selected);
    return 1;
}

void toggle_mix(void) {
    if (!lut_mode) { message("混合只在 LUT 面板可用"); return; }
    if (ui_mode == UI_MIX) {
        ui_mode = UI_BROWSE;
        mix_focus = 0;
        confirm_del = 0;
        message("已退出混合（未应用）");
        dirty = 1;
        return;
    }
    ui_mode = UI_MIX;
    mix_focus = 0;
    confirm_del = 0;
    if (mix_a < 0 && count > 0) {
        mix_a = selected;
        snprintf(mix_key_a, sizeof mix_key_a, "%s", recipes[mix_a].key);
    }
    if (mix_b < 0 && count > 1) {
        mix_b = (selected + 1 < count) ? selected + 1 : 0;
        if (mix_b == mix_a) mix_b = (mix_a + 1) % count;
        snprintf(mix_key_b, sizeof mix_key_b, "%s", recipes[mix_b].key);
    }
    message("左右键切 A/B · 滑杆或拨盘调强度 · 设好按应用混合");
    dirty = 1;
}

static int copy_file(const char *from, const char *to) {
    FILE *in = fopen(from, "rb"), *out;
    char buf[4096];
    size_t n;
    int ok = 1;
    if (!in) return 0;
    out = fopen(to, "wb");
    if (!out) { fclose(in); return 0; }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { ok = 0; break; }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (ok && chmod(to, 0755) != 0) ok = 0;
    if (!ok) unlink(to);
    return ok;
}

void activate_item(int index) {
    struct nx_item *it = &items[index];
    char source[NXUI_PATH], target[NXUI_PATH], command[1024];
    const char *name = base_name(it->command);
    size_t i;
    fprintf(stderr, "ACTION item=%d checkbox=%d\n", index, it->checkbox);
    if (child) { message("请等待当前操作完成"); return; }
    if (strstr(it->command, "gui_exit.sh")) { queue.close_requested = 1; return; }
    if (!strncmp(it->command, "filter:", 7)) {
        int want = !strcmp(it->command + 7, "lut") ? L_LUT : L_PW;
        fprintf(stderr, "ACTION filter=%s from=%s\n", it->command + 7, menu_path);
        snprintf(return_menu, sizeof return_menu, "%s", menu_path);
        menu = 0;
        set_layer(want);
        resize_panel();
        dirty = 1;
        return;
    }
    if (!strncmp(it->command, "rvf:", 4)) {
        const char *verb = it->command + 4;
        char cmd[256];
        if (!live) { message("演示模式 · 未执行菜单命令"); return; }
        if (!strcmp(verb, "start")) {
            if (child) { message("请等待当前操作完成"); return; }
            if (!focus_saved || prev_focus == None) { message("找不到原厂窗口 · 无法启动图传"); return; }
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh start %lu >/tmp/nxui-rvf.log 2>&1",
                     root, (unsigned long)prev_focus);
            if (!start_child(9, -1, cmd)) { message("图传启动失败 · 无法创建进程"); return; }
            restore_focus();
            XUnmapWindow(display, window);
            XSync(display, False);
            panel_unmapped = 1;
            return;
        }
        if (!strcmp(verb, "stop")) {
            if (child) { message("请等待当前操作完成"); return; }
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh stop >/tmp/nxui-rvf.log 2>&1", root);
            if (start_child(2, -1, cmd)) message("正在停止图传…");
            else message("图传停止失败");
            return;
        }
        if (!strcmp(verb, "toggle")) {
            if (child) { message("请等待当前操作完成"); return; }
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh status 2>&1", root);
            if (start_child(11, -1, cmd)) message("正在检查图传状态…");
            else message("图传状态读取失败");
            return;
        }
        if (!strcmp(verb, "status")) {
            if (child) { message("请等待当前操作完成"); return; }
            snprintf(cmd, sizeof cmd, "sh %s/nxwifi-rvf.sh status 2>&1", root);
            if (start_child(10, -1, cmd)) message("正在读取图传状态…");
            else message("图传状态读取失败");
            return;
        }
        message("未知图传命令");
        return;
    }
    if (it->command[0] == '@') {
        if (strstr(it->command, "gui_filmlab1b")) { menu = 0; resize_panel(); return; }
        if (live && (!strncmp(it->command, "@/tmp/gui_br.", 13) ||
                     !strncmp(it->command, "@/tmp/gui_ramp.", 15))) {
            snprintf(pending_menu, sizeof pending_menu, "%s", it->command);
            if (!start_child(3, -1, "sed '/^sync;/d' ./br_menu.sh | /bin/bash"))
                message("无法生成子菜单");
            return;
        }
        enter_menu(it->command);
        return;
    }
    if (!strcmp(it->command, " ") || !*it->command) return;
    queue.desired = queue.applied = -1;
    if (!it->checkbox && !strcmp(name, "telnet_toggle.sh")) {
        if (!live) { message("演示模式 · 未更改服务"); return; }
        refresh_services(1);
        if (!services.known) { message("无法读取服务状态 · 请重试"); return; }
        snprintf(command, sizeof command, "./telnet_toggle.sh --ui %s",
                 services.telnet && services.ftp ? "disable" : "enable");
        if (start_child(4, -1, command))
            message(services.telnet && services.ftp ? "正在关闭 Telnet/FTP…" : "正在开启 Telnet/FTP…");
        else
            message("服务操作启动失败");
        return;
    }
    if (!it->checkbox) { start_child(2, -1, it->command); return; }
    for (i = 0; name[i]; i++)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9') || name[i] == '_' || name[i] == '-' || name[i] == '.')) return;
    if (!i || strstr(name, "..") || !strcmp(name, "a_init.sh")) return;
    if (!live) { message("演示模式 · 未更改开关"); return; }
    snprintf(target, sizeof target, "%s/auto/%s", root, name);
    if (checked(name)) {
        if (unlink(target) != 0) { message("无法关闭开关"); return; }
        snprintf(source, sizeof source, "%s/off_%s", root, name);
        snprintf(command, sizeof command, "./off_%s", name);
        if (access(source, R_OK) == 0) start_child(2, -1, command);
        else message("已关闭自动执行");
    } else {
        snprintf(source, sizeof source, "%s/%s", root, name);
        snprintf(command, sizeof command, "./auto/%s", name);
        if (!copy_file(source, target)) {
            fprintf(stderr, "COPY failed errno=%d\n", errno);
            message("无法启用开关");
            return;
        }
        start_child(2, -1, command);
    }
    dirty = 1;
}

static XFont *font_open_file(Display *dpy, const char *path, double pixels) {
    FcPattern *pat;
    XftFont *ft;
    XFont *f;
    if (!path || !*path) return NULL;
    pat = FcPatternCreate();
    if (!pat) return NULL;
    FcPatternAddString(pat, FC_FILE, (const FcChar8 *)path);
    FcPatternAddDouble(pat, FC_PIXEL_SIZE, pixels);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    ft = XftFontOpenPattern(dpy, pat);
    if (!ft) return NULL;
    f = calloc(1, sizeof *f);
    if (!f) { XftFontClose(dpy, ft); return NULL; }
    f->ft = ft;
    f->ascent = ft->ascent;
    f->descent = ft->descent;
    f->height = ft->height;
    return f;
}

static unsigned utf8_codepoint(const unsigned char **pp) {
    const unsigned char *p = *pp;
    unsigned c = *p++, cp;
    int n;
    if (c < 0x80) { *pp = p; return c; }
    if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1Fu; }
    else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0Fu; }
    else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07u; }
    else { *pp = p; return 0xFFFD; }
    while (n-- > 0) cp = (cp << 6) | (*p++ & 0x3Fu);
    *pp = p;
    return cp;
}

static int font_missing_cp;

static int font_covers(const XFont *f, const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    if (!f || !f->ft) return 0;
    while (p && *p) {
        unsigned cp = utf8_codepoint(&p);
        if (cp == 0xFFFD) { font_missing_cp = cp; return 0; }
        if (!f->ft->charset) { font_missing_cp = -1; return 0; }
        if (!FcCharSetHasChar(f->ft->charset, (FcChar32)cp)) {
            font_missing_cp = (int)cp;
            return 0;
        }
    }
    return 1;
}

static int font_covers_panel(const XFont *f) {
    int i;
    for (i = 0; i < count; i++)
        if (!font_covers(f, recipes[i].label) || !font_covers(f, recipes[i].key)) return 0;
    for (i = 0; i < item_count; i++)
        if (!font_covers(f, items[i].label)) return 0;
    for (i = 0; i < NXUI_MAX_PRESETS; i++)
        if (presets[i].name[0] && !font_covers(f, presets[i].name)) return 0;
    return 1;
}

static void last_choice_path(char *buf, size_t n, int L) {
    snprintf(buf, n, "%s/last-%s", state_dir, L == L_LUT ? "lut" : "filmlab");
}

static void last_choice_load(int L) {
    char path[256], line[sizeof last_choice], *nl;
    FILE *f;
    int i;
    if (!state_dir || !*state_dir) return;
    last_choice_path(path, sizeof path, L);
    if (!(f = fopen(path, "r"))) return;
    if (fgets(line, sizeof line, f)) {
        if ((nl = strchr(line, '\n')) != NULL) *nl = 0;
        for (i = 0; i < layers[L].n; i++) {
            if (!strcmp(layers[L].rec[i].key, line)) {
                layers[L].sel = i;
                if (L == (int)(cur - layers))
                    snprintf(last_choice, sizeof last_choice, "%s", line);
                break;
            }
        }
    }
    fclose(f);
}

static void last_choice_save(int L) {
    char path[256], tmp[264];
    FILE *f;
    if (!state_dir || !*state_dir) return;
    if (layers[L].sel < 0 || layers[L].sel >= layers[L].n) return;
    last_choice_path(path, sizeof path, L);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(f = fopen(tmp, "w"))) return;
    fprintf(f, "%s\n", layers[L].rec[layers[L].sel].key);
    if (fclose(f) != 0) { unlink(tmp); return; }
    if (rename(tmp, path) != 0) unlink(tmp);
}

int main(int argc, char **argv) {
    const char *initial_menu = NULL, *shot = NULL;
    const char *pw_recipes = "/mnt/mmc/filmlab/recipes.txt", *lut_recipes = "/tmp/nxui-look.rec";
    const char *lut_recipes_vlog = "/tmp/nxui-look-vlog.rec";
    const char *pw_engine = "/opt/usr/nx-ks/filmlab.sh", *lut_engine = "/opt/usr/nx-ks/lut.sh";
    int start_layer = L_PW, lut_alias = 0, lut_rec_given = 0, lut_eng_given = 0;
    int font_tier = 0;
    const char *font_min = getenv("NXUI_FONT_MIN");
    const char *font_gb = getenv("NXUI_FONT_GB");
    const char *font_name = "NXUI_CJK:pixelsize=19";
    const char *font_file = getenv("NXUI_FONT_FILE");
    int font_explicit = 0;
    XSetWindowAttributes attr;
    XFont *font;
    Atom wm_delete;
    int i, lockfd, render_count = 0;
    long long started, next_frame = 0, max_draw_ms = 0, process_started = now_ms();
    long long recipes_ready, display_ready, font_ready, backend_ready, font_final;
    int wakeups = 0, blits = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--live")) live = 1;
        else if (!strcmp(argv[i], "--dry-run")) live = 0;
        else if (!strcmp(argv[i], "--lut")) { start_layer = L_LUT; lut_alias = 1; }
        else if (i + 1 < argc && !strcmp(argv[i], "--tab"))
            start_layer = !strcmp(argv[++i], "lut") ? L_LUT : L_PW;
        else if (i + 1 < argc && !strcmp(argv[i], "--root")) root = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--engine")) pw_engine = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--lut-engine")) { lut_engine = argv[++i]; lut_eng_given = 1; }
        else if (i + 1 < argc && !strcmp(argv[i], "--recipes")) pw_recipes = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--lut-recipes")) { lut_recipes = argv[++i]; lut_rec_given = 1; }
        else if (i + 1 < argc && !strcmp(argv[i], "--lut-recipes-vlog")) lut_recipes_vlog = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--menu")) initial_menu = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--font")) { font_name = argv[++i]; font_explicit = 1; }
        else if (i + 1 < argc && !strcmp(argv[i], "--snapshot")) shot = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--lifetime-ms")) lifetime = atol(argv[++i]);
        else if (i + 1 < argc && !strcmp(argv[i], "--bench-frames")) bench_frames = atoi(argv[++i]);
        else if (i + 1 < argc && !strcmp(argv[i], "--inputlog")) inputlog_path = argv[++i];
        else if (!strcmp(argv[i], "--daemon")) daemon_mode = 1;
        else {
            fprintf(stderr, "Usage: nxui [--live|--dry-run] [--daemon] [--tab lut|pw] [--root dir] [--recipes file] [--lut-recipes file] [--menu gui_file] [--engine file] [--lut-engine file] [--snapshot ppm] [--lifetime-ms n] [--inputlog file]\n");
            return 2;
        }
    }
    {
        const char *th = getenv("NXUI_THEME");
        native_theme = th && !strcmp(th, "native");
    }
    if (lut_alias) {
        if (!lut_rec_given) lut_recipes = pw_recipes;
        if (!lut_eng_given) lut_engine = pw_engine;
    }
    if (getenv("NXUI_NET_DIR")) net_dir = getenv("NXUI_NET_DIR");
    if (getenv("NXUI_LUT_ORDER")) lut_order_path = getenv("NXUI_LUT_ORDER");
    if (getenv("NXUI_LUT_CURRENT")) lut_current_path = getenv("NXUI_LUT_CURRENT");
    if (getenv("NXUI_PW_CURRENT")) pw_current_path = getenv("NXUI_PW_CURRENT");
    if (getenv("NXUI_PRESETS_PATH")) presets_path = getenv("NXUI_PRESETS_PATH");
    if (!font_file || !*font_file) font_file = "/usr/share/fonts/SDIC_GP_US_20120720.ttf";
    if (!font_gb || !*font_gb) font_gb = "NXUI_CJK:pixelsize=19";
    if (getenv("NXUI_FRAME_MS")) {
        int ms = atoi(getenv("NXUI_FRAME_MS"));
        if (ms >= 20 && ms <= 1000) frame_ms = ms;
    }
    if (shot) { live = 0; daemon_mode = 0; }
    if (lifetime > 0 || bench_frames > 0 || !live) daemon_mode = 0;
    lockfd = open("/tmp/nxwa-nxui.lock", O_CREAT | O_RDWR, 0600);
    if (lockfd < 0 || flock(lockfd, LOCK_EX | LOCK_NB) != 0) return 3;
    fcntl(lockfd, F_SETFD, FD_CLOEXEC);
    unlink("/tmp/nxui-close");
    if (daemon_mode) {
        FILE *pf = fopen("/tmp/nxui.daemon.pid", "w");
        if (pf) { fprintf(pf, "%ld\n", (long)getpid()); fclose(pf); }
    }
    {
        struct sigaction action;
        memset(&action, 0, sizeof action);
        action.sa_handler = on_signal;
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, NULL);
        sigaction(SIGTERM, &action, NULL);
        action.sa_handler = on_wake;
        sigaction(SIGUSR1, &action, NULL);
        action.sa_handler = on_child;
        action.sa_flags = SA_NOCLDSTOP;
        sigaction(SIGCHLD, &action, NULL);
    }
    if (setpriority(PRIO_PROCESS, 0, 0) != 0)
        fprintf(stderr, "setpriority(0) failed errno=%d\n", errno);
    for (i = 0; i < NLAYER; i++) {
        struct stat lst;
        nx_queue_init(&layers[i].q);
        layers[i].q.debounce_ms = i == L_LUT ? NXUI_LUT_DEBOUNCE_MS : NXUI_DEBOUNCE_MS;
        layers[i].eng = i == L_LUT ? lut_engine : pw_engine;
        layers[i].path = i == L_LUT ? lut_recipes : pw_recipes;
        layers[i].n = nx_load_recipes(layers[i].path, layers[i].rec, NXUI_MAX_RECIPES);
        if (layers[i].n < 0) layers[i].n = 0;
        if (nx_stat(layers[i].path, &lst) == 0) {
            layer_mtime[i] = lst.st_mtime;
            layer_size[i] = lst.st_size;
        }
        layers[i].sel = 0;
        fprintf(stderr, "LOAD %s entries=%d path=%s\n",
                i == L_LUT ? "lut" : "pw", layers[i].n, layers[i].path);
    }
    cur = &layers[start_layer & 1];
    lut_path_std = lut_recipes;
    lut_path_vlog = lut_recipes_vlog;
    layers[L_LUT].path = lut_path_std;
    lut_scope = 0;
    if (getenv("NXUI_LUT_SCOPE") && !strcmp(getenv("NXUI_LUT_SCOPE"), "vlog")) {
        int vn;
        lut_scope = 1;
        layers[L_LUT].path = lut_path_vlog;
        vn = nx_load_recipes(lut_path_vlog, layers[L_LUT].rec, NXUI_MAX_RECIPES);
        layers[L_LUT].n = vn > 0 ? vn : 0;
        fprintf(stderr, "LOAD lut-vlog entries=%d path=%s\n", layers[L_LUT].n, lut_path_vlog);
    }
    if (getenv("NXUI_STATE_DIR")) state_dir = getenv("NXUI_STATE_DIR");
    last_choice_load(L_PW);
    last_choice_load(L_LUT);
    load_lut_favs();
    refresh_active_lut();
    refresh_active_pw();
    presets_load();
    keymap_defaults();
    keymap_load();
    fprintf(stderr, "KEYMAP entries=%d\n", keymap_n);
    if (inputlog_path && *inputlog_path && (inputlog = fopen(inputlog_path, "a")))
        fprintf(inputlog, "=== nxui inputlog %s ===\n", lut_mode ? "lut" : "filmlab");
    recipes_ready = now_ms();
    display = XOpenDisplay(NULL);
    if (!display) { fprintf(stderr, "XOpenDisplay failed\n"); return 4; }
    display_ready = now_ms();
    screen = DefaultScreen(display);
    width = 720;
    height = 208;
    if (DisplayWidth(display, screen) < width || DisplayHeight(display, screen) < height) {
        fprintf(stderr, "Display must be at least 720x208\n");
        XCloseDisplay(display);
        return 4;
    }
    memset(&attr, 0, sizeof attr);
    attr.override_redirect = True;
    attr.background_pixel = BlackPixel(display, screen);
    attr.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask |
                      ButtonPressMask | ButtonReleaseMask | Button1MotionMask | StructureNotifyMask;
    window = XCreateWindow(display, RootWindow(display, screen), 0, DisplayHeight(display, screen) - height,
                           (unsigned)width, (unsigned)height, 0, DefaultDepth(display, screen), InputOutput,
                           DefaultVisual(display, screen), CWOverrideRedirect | CWBackPixel | CWEventMask, &attr);
    XStoreName(display, window, "NXWA-Nuklear");
    wm_delete = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, window, &wm_delete, 1);
    if (font_explicit) {
        font = nk_xfont_create(display, font_name);
        font_tier = 2;
    } else if (!initial_menu && font_min && *font_min) {
        font = font_open_file(display, font_min, 19);
        font_tier = 0;
        if (!font || !font->ft) {
            fprintf(stderr, "FONT tier0 %s unavailable, trying %s\n", font_min, font_gb);
            if (font && font->ft) nk_xfont_del(display, font);
            font = nk_xfont_create(display, font_gb);
            font_tier = 1;
        }
    } else {
        font = nk_xfont_create(display, font_gb);
        font_tier = 1;
    }
    if (!font || !font->ft) {
        if (font && font->ft) nk_xfont_del(display, font);
        font = font_open_file(display, font_file, 19);
        font_tier = 2;
    }
    if (!font || !font->ft) { fprintf(stderr, "font unavailable\n"); return 5; }
    font_ready = now_ms();
    ctx = nk_xlib_init(font, display, screen, window, DefaultVisual(display, screen),
                       DefaultColormap(display, screen), (unsigned)width, (unsigned)height);
    if (!ctx) { fprintf(stderr, "Nuklear initialization failed\n"); return 5; }
    backend_ready = now_ms();
    XSetGraphicsExposures(display, xlib.surf->gc, False);
    nxui_apply_theme();
    if (initial_menu && !load_menu(initial_menu)) return 6;
    if (!font_explicit && font_tier < 2 && !font_covers_panel(font)) {
        XFont *alt = NULL;
        int covered = 0, miss0 = font_missing_cp;
        if (font_tier == 0) {
            alt = nk_xfont_create(display, font_gb);
            if (alt && alt->ft) {
                covered = font_covers_panel(alt);
                if (covered) {
                    nk_xlib_set_font(alt);
                    if (font->ft) nk_xfont_del(display, font);
                    font = alt;
                    font_tier = 1;
                    if (miss0 > 0) fprintf(stderr, "FONT tier1=%s (tier0 missing U+%04X)\n", font_gb, miss0);
                    else fprintf(stderr, "FONT tier1=%s (tier0 unusable)\n", font_gb);
                } else {
                    if (alt->ft) nk_xfont_del(display, alt); else free(alt);
                }
            } else {
                if (!alt || !alt->ft) fprintf(stderr, "FONT tier1 %s unavailable\n", font_gb);
                if (alt) { if (alt->ft) nk_xfont_del(display, alt); else free(alt); }
            }
            alt = NULL;
        }
        if (!covered) {
            alt = font_open_file(display, font_file, 19);
            if (alt && alt->ft) {
                nk_xlib_set_font(alt);
                if (font->ft) nk_xfont_del(display, font);
                font = alt;
                font_tier = 2;
                if (font_missing_cp > 0) fprintf(stderr, "FONT tier2=%s (tier1 missing U+%04X)\n", font_file, font_missing_cp);
                else fprintf(stderr, "FONT tier2=%s (tier1 unusable)\n", font_file);
            } else if (alt) {
                free(alt);
                fprintf(stderr, "FONT tier2 unavailable, keeping lower tier\n");
            }
        }
    }
    font_final = now_ms();
    {
        KeySym ev_ks = parse_keysym("XF86Reload");
        ev_keycode = (ev_ks != NoSymbol) ? XKeysymToKeycode(display, ev_ks) : 0;
    }
    save_focus();
    XMapRaised(display, window);
    XSync(display, False);
    take_focus_or_defer();
    started = now_ms();
    fprintf(stderr, "READY backend=nuklear-xft live=%d recipes=%d panel=%dx%d nice=%d tier=%d sel=%d\n",
            live, count, width, height, getpriority(PRIO_PROCESS, 0), font_tier, selected);
    fprintf(stderr, "INIT recipes_ms=%lld display_ms=%lld font_ms=%lld backend_ms=%lld map_ms=%lld font_total_ms=%lld\n",
            recipes_ready - process_started, display_ready - recipes_ready, font_ready - display_ready,
            backend_ready - font_ready, started - backend_ready, font_final - process_started);
    if (live) { ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK); }
    if (bench_frames > 0) {
        int n;
        long long bench_started = now_ms();
        XSync(display, False);
        for (n = 0; n < bench_frames; n++) {
            long long frame_started = now_ms();
            draw();
            render_count++;
            draw_total_ms += now_ms() - frame_started;
            draw_calls++;
        }
        XSync(display, False);
        fprintf(stderr, "BENCH frames=%d total_ms=%lld avg_ms=%.2f\n", bench_frames,
                now_ms() - bench_started, (double)(now_ms() - bench_started) / bench_frames);
        quit = 1;
    }
    while (!quit) {
        XEvent event;
        fd_set fds;
        struct timeval wait;
        int pending, events = 0, refresh = 0, painted = 0;
        long long tick = now_ms(), delay = 60000;
        if (interrupted || (lifetime > 0 && now_ms() - started >= lifetime)) queue.close_requested = 1;
        if (ev_fd >= 0) {
            struct input_event iev;
            while (read(ev_fd, &iev, sizeof iev) == (ssize_t)sizeof iev) {
                if (iev.type == EV_KEY && iev.code == 125 && iev.value == 1)
                    queue.close_requested = 1;
            }
        }
        if (tick - close_flag_check >= 100) {
            close_flag_check = tick;
            if (access("/tmp/nxui-close", F_OK) == 0) {
                unlink("/tmp/nxui-close");
                queue.close_requested = 1;
            }
        }
        if (tick >= next_frame) {
            nk_input_begin(ctx);
            while (events < 64 && XPending(display)) {
                XNextEvent(display, &event);
                events++;
                if (event.type == NoExpose) continue;
                if (event.type == MotionNotify) {
                    if (press_active &&
                        (abs(event.xmotion.x - press_x) > 12 || abs(event.xmotion.y - press_y) > 12))
                        press_active = 0;
                    nk_input_motion(ctx, event.xmotion.x, event.xmotion.y);
                    if (ctx->input.mouse.buttons[NK_BUTTON_LEFT].down) dirty = 1;
                    continue;
                }
                if (event.type == Expose) { refresh = 1; continue; }
                if (event.type == ConfigureNotify) {
                    if (width != event.xconfigure.width || height != event.xconfigure.height) {
                        width = event.xconfigure.width;
                        height = event.xconfigure.height;
                        nk_xsurf_resize(xlib.surf, (unsigned)width, (unsigned)height);
                        dirty = 1;
                    }
                    continue;
                }
                if (event.type == ButtonPress || event.type == ButtonRelease) dirty = 1;
                if (event.type == ClientMessage && (Atom)event.xclient.data.l[0] == wm_delete)
                    queue.close_requested = 1;
                if (event.type == KeyRelease) {
                    if (ev_keycode && event.xkey.keycode == ev_keycode) {
                        if (!ev_pressed_here) forward_ev_release();
                        ev_pressed_here = 0;
                    }
                    continue;
                }
                if (event.type == KeyPress) {
                    KeySym key = XLookupKeysym(&event.xkey, 0);
                    int ddir = dial_dir_for_key(key, event.xkey.keycode);
                    int keep = dial_accept(ddir, event.xkey.time, event.xkey.send_event);
                    if (ev_keycode && event.xkey.keycode == ev_keycode) ev_pressed_here = 1;
                    if (inputlog) {
                        char b[192];
                        snprintf(b, sizeof b, "KEY sym=%s code=%u state=0x%x t=%lu%s",
                                 XKeysymToString(key) ? XKeysymToString(key) : "?",
                                 event.xkey.keycode, event.xkey.state,
                                 (unsigned long)event.xkey.time,
                                 keep ? "" : " DROP");
                        logline(b);
                    }
                    if (keep) {
                        dirty = 1;
                        do_action(keymap_action(key, event.xkey.keycode));
                    }
                    continue;
                }
                if (inputlog && (event.type == ButtonPress || event.type == ButtonRelease)) {
                    char b[192];
                    snprintf(b, sizeof b, "%s button=%u x=%d y=%d t=%lu",
                             event.type == ButtonPress ? "BTN" : "BTNUP",
                             event.xbutton.button, event.xbutton.x, event.xbutton.y,
                             (unsigned long)event.xbutton.time);
                    logline(b);
                }
                if (dialog_on && event.type == ButtonPress) {
                    float mx = (float)event.xbutton.x, my = (float)event.xbutton.y;
                    if (mx >= dialog_close.x && mx <= dialog_close.x + dialog_close.w &&
                        my >= dialog_close.y && my <= dialog_close.y + dialog_close.h) {
                        dialog_on = 0;
                        dirty = 1;
                    }
                    continue;
                }
                if (event.type == ButtonPress && (event.xbutton.button == 4 || event.xbutton.button == 5)) {
                    int ddir = (event.xbutton.button == 4) ? -1 : 1;
                    if (!menu && dial_accept(ddir, event.xbutton.time, event.xbutton.send_event))
                        choose_step(ddir);
                    continue;
                }
                if (event.type == ButtonPress || event.type == ButtonRelease)
                    nk_input_motion(ctx, event.xbutton.x, event.xbutton.y);
                if (event.type == ButtonPress && event.xbutton.button == 1 && !menu) {
                    press_active = 1;
                    press_x = event.xbutton.x;
                    press_y = event.xbutton.y;
                    press_at = now_ms();
                    if (inputlog) {
                        char b[96];
                        snprintf(b, sizeof b, "PRESS x=%d y=%d", press_x, press_y);
                        logline(b);
                    }
                }
                if (event.type == ButtonRelease) {
                    press_active = 0;
                    if (inputlog) {
                        char b[96];
                        snprintf(b, sizeof b, "RELEASE x=%d y=%d", event.xbutton.x, event.xbutton.y);
                        logline(b);
                    }
                }
                nk_xlib_handle_event(display, screen, window, &event);
                if (event.type == ButtonPress || event.type == ButtonRelease) break;
            }
            nk_input_end(ctx);
        }
        poll_child();
        if (!child && refresh_pending) {
            int mode = refresh_pending;
            refresh_pending = 0;
            if (mode == 2) {
                int saved = (int)(cur - layers);
                cur = &layers[L_PW];
                if (reload_recipes_file()) message("配方库已刷新");
                else message("配方表重读失败 · 见日志");
                cur = &layers[saved];
            } else {
                char list_cmd[600];
                snprintf(list_cmd, sizeof list_cmd, "sh %s list%s", layers[L_LUT].eng,
                         lut_scope ? " --vlog" : "");
                if (!start_child(5, -1, list_cmd)) message("无法刷新库列表");
            }
        }
        if (press_active && !child && now_ms() - press_at >= 550) {
            press_active = 0;
            if (!preset_view && ui_mode == UI_BROWSE) do_action(ACT_EDIT);
        }
        if (confirm_del && now_ms() - confirm_del_at > 3000) { confirm_del = 0; dirty = 1; }
        if (confirm_preset_op && now_ms() - confirm_preset_at > 3000) { confirm_preset_op = 0; dirty = 1; }
        {
            long long now = now_ms();
            if (now - banner_check >= 250) {
                FILE *bf;
                char dialog_read[96];
                banner_check = now;
                if ((bf = fopen("/tmp/nxui-banner", "r")) != NULL) {
                    char bl[320];
                    if (fgets(bl, sizeof bl, bf)) {
                        char *tab;
                        int ttl = 3;
                        bl[strcspn(bl, "\r\n")] = 0;
                        if ((tab = strchr(bl, '\t')) != NULL) { *tab = 0; ttl = atoi(tab + 1); }
                        if (ttl < 1) ttl = 1;
                        if (ttl > 20) ttl = 20;
                        snprintf(banner, sizeof banner, "%s", bl);
                        banner_until = now + (long long)ttl * 1000;
                        fprintf(stderr, "BANNER %s ttl=%d\n", banner, ttl);
                        dirty = 1;
                    }
                    fclose(bf);
                    unlink("/tmp/nxui-banner");
                }
                if (banner[0] && now > banner_until) { banner[0] = 0; dirty = 1; }
                snprintf(dialog_read, sizeof dialog_read, "/tmp/nxui-dialog.read.%ld", (long)getpid());
                if (rename("/tmp/nxui-dialog", dialog_read) == 0) {
                    if ((bf = fopen(dialog_read, "r")) != NULL) {
                        size_t got = fread(dialog, 1, sizeof dialog - 1, bf);
                        dialog[got] = 0;
                        while (got && (dialog[got - 1] == '\n' || dialog[got - 1] == '\r')) dialog[--got] = 0;
                        if (got) {
                            dialog_on = 1;
                            dirty = 1;
                            fprintf(stderr, "DIALOG %u bytes\n", (unsigned)got);
                        }
                        fclose(bf);
                    }
                    unlink(dialog_read);
                }
            }
        }
        refresh_services(0);
        if (daemon_mode && wake_requested && !panel_unmapped) {
            FILE *cf;
            char cmd[32] = "", arg[256] = "";
            wake_requested = 0;
            if ((cf = fopen("/tmp/nxui.cmd", "r")) != NULL) {
                char line[300];
                if (fgets(line, sizeof line, cf)) sscanf(line, "%31s %255s", cmd, arg);
                fclose(cf);
                unlink("/tmp/nxui.cmd");
            }
            if (!strcmp(cmd, "quit")) {
                interrupted = 1;
            } else {
                int same = (!strcmp(cmd, "menu") && menu && (!arg[0] || !strcmp(base_name(menu_path), arg))) ||
                           (!strcmp(cmd, "lut") && !menu && !preset_view && lut_mode) ||
                           ((!strcmp(cmd, "filmlab") || !strcmp(cmd, "pw")) && !menu && !preset_view && !lut_mode) ||
                           (!strcmp(cmd, "preset") && !menu && preset_view);
                if (same || !cmd[0]) {
                    FILE *tf = fopen("/tmp/nxui.toggled", "w");
                    if (tf) fclose(tf);
                    queue.close_requested = 1;
                } else {
                    if (!strcmp(cmd, "menu")) {
                        preset_view = 0;
                        menu_history_n = 0;
                        load_menu(arg[0] ? arg : "gui_ini.NX500");
                    } else if (!strcmp(cmd, "lut")) {
                        menu = 0;
                        set_layer(L_LUT);
                        resize_panel();
                    } else if (!strcmp(cmd, "preset")) {
                        menu = 0;
                        set_preset_view();
                        resize_panel();
                    } else {
                        menu = 0;
                        set_layer(L_PW);
                        resize_panel();
                    }
                    {
                        FILE *rf = fopen("/tmp/nxui.ready", "w");
                        if (rf) { fprintf(rf, "%ld\n", (long)getpid()); fclose(rf); }
                    }
                    dirty = 1;
                    next_frame = 0;
                }
            }
        }
        if (queue.close_requested && !panel_unmapped) {
            restore_focus();
            XUnmapWindow(display, window);
            XSync(display, False);
            unlink("/tmp/nxui.visible");
            panel_unmapped = 1;
        }
        if (queue.close_requested && child && busy_kind == 6 && !child_timed_out) {
            child_timed_out = 1;
            kill(-child, SIGTERM);
        }
        if ((quit || (queue.close_requested && !queue.commit_requested)) && !child && !lut_unsettled()) {
            if (!daemon_mode || interrupted || (lifetime > 0 && now_ms() - started >= lifetime)) break;
            if (!panel_unmapped) {
                restore_focus();
                XUnmapWindow(display, window);
                XSync(display, False);
                unlink("/tmp/nxui.visible");
                panel_unmapped = 1;
            }
            if (!shot) { last_choice_save(L_PW); last_choice_save(L_LUT); }
            if (ev_fd >= 0) { close(ev_fd); ev_fd = -1; }
            for (i = 0; i < NLAYER; i++) {
                layers[i].q.close_requested = 0;
                layers[i].q.commit_requested = 0;
            }
            quit = 0; press_active = 0; bar_drag = 0; confirm_del = 0; confirm_preset_op = 0;
            dialog_on = 0; banner[0] = 0; ui_mode = UI_BROWSE; preset_view = 0;
            setpriority(PRIO_PROCESS, 0, 19);
            while (!interrupted && !wake_requested) {
                struct timeval stv = { 2, 0 };
                select(0, NULL, NULL, NULL, &stv);
            }
            if (interrupted) break;
            {
                long long wt0 = now_ms();
                FILE *cf, *rf;
                char cmd[32] = "menu", arg[256] = "";
                XEvent ev_drop;
                wake_requested = 0;
                unlink("/tmp/nxui-close");
                setpriority(PRIO_PROCESS, 0, 0);
                if ((cf = fopen("/tmp/nxui.cmd", "r")) != NULL) {
                    char line[300];
                    if (fgets(line, sizeof line, cf)) sscanf(line, "%31s %255s", cmd, arg);
                    fclose(cf);
                    unlink("/tmp/nxui.cmd");
                }
                if (!strcmp(cmd, "quit")) { interrupted = 1; break; }
                for (i = 0; i < NLAYER; i++) {
                    struct stat lst;
                    if (layers[i].path && nx_stat(layers[i].path, &lst) == 0 &&
                        (lst.st_mtime != layer_mtime[i] || lst.st_size != layer_size[i])) {
                        char keep_k[96] = "";
                        int kn;
                        if (layers[i].sel >= 0 && layers[i].sel < layers[i].n)
                            snprintf(keep_k, sizeof keep_k, "%s", layers[i].rec[layers[i].sel].key);
                        kn = nx_load_recipes(layers[i].path, layers[i].rec, NXUI_MAX_RECIPES);
                        if (kn >= 0) {
                            int j;
                            layers[i].n = kn;
                            layers[i].sel = 0;
                            for (j = 0; j < kn; j++)
                                if (keep_k[0] && !strcmp(layers[i].rec[j].key, keep_k)) {
                                    layers[i].sel = j;
                                    break;
                                }
                            layer_mtime[i] = lst.st_mtime;
                            layer_size[i] = lst.st_size;
                        }
                    }
                }
                load_lut_favs();
                refresh_active_lut();
                refresh_active_pw();
                presets_load();
                if (!strcmp(cmd, "menu")) {
                    preset_view = 0;
                    menu_history_n = 0;
                    load_menu(arg[0] ? arg : "gui_ini.NX500");
                } else if (!strcmp(cmd, "lut")) {
                    menu = 0;
                    set_layer(L_LUT);
                    resize_panel();
                } else if (!strcmp(cmd, "preset")) {
                    menu = 0;
                    set_preset_view();
                    resize_panel();
                } else {
                    menu = 0;
                    set_layer(L_PW);
                    resize_panel();
                }
                while (XPending(display)) XNextEvent(display, &ev_drop);
                if (live) {
                    ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
                    if (ev_fd >= 0) {
                        struct input_event iev;
                        while (read(ev_fd, &iev, sizeof iev) == (ssize_t)sizeof iev) {}
                    }
                }
                save_focus();
                XMapRaised(display, window);
                XSync(display, False);
                take_focus_or_defer();
                panel_unmapped = 0;
                dirty = 0;
                next_frame = now_ms() + frame_ms;
                draw();
                render_count++;
                XSync(display, False);
                if ((rf = fopen("/tmp/nxui.visible", "w")) != NULL) { fprintf(rf, "%ld\n", (long)getpid()); fclose(rf); }
                if ((rf = fopen("/tmp/nxui.ready", "w")) != NULL) { fprintf(rf, "%ld\n", (long)getpid()); fclose(rf); }
                fprintf(stderr, "WAKE mode=%s wake_ms=%lld\n", cmd, now_ms() - wt0);
                setpriority(PRIO_PROCESS, 0, 19);
                continue;
            }
        }
        poll_deferred_focus();
        if (queue.close_requested && lut_unsettled()) layers[L_LUT].q.due = 0;
        dispatch_pending();
        if (live && !menu && !preset_view && !lut_mode && !child && !queue.close_requested && render_count >= 1) {
            static int enum_probed;
            if (!enum_probed) {
                enum_probed = 1;
                start_child(6, -1, "st cap capdtm getusr 20");
            }
        }
        if (tick >= next_frame && !quit) {
            if (dirty) {
                long long draw_started = now_ms(), elapsed;
                dirty = 0;
                draw();
                render_count++;
                painted = 1;
                if (render_count == 1) {
                    const char *launch = getenv("NXUI_LAUNCH_UPTIME");
                    long long launch_ms = launch ? (long long)(atof(launch) * 1000) : process_started;
                    FILE *rf;
                    XSync(display, False);
                    if ((rf = fopen("/tmp/nxui.visible", "w")) != NULL) {
                        fprintf(rf, "%ld\n", (long)getpid());
                        fclose(rf);
                    }
                    if ((rf = fopen("/tmp/nxui.ready", "w")) != NULL) {
                        fprintf(rf, "%ld\n", (long)getpid());
                        fclose(rf);
                    }
                    fprintf(stderr, "FIRST_FRAME process_ms=%lld launch_ms=%lld\n",
                            now_ms() - process_started, now_ms() - launch_ms);
                    if (setpriority(PRIO_PROCESS, 0, 19) != 0)
                        fprintf(stderr, "setpriority(19) failed errno=%d\n", errno);
                }
                elapsed = now_ms() - draw_started;
                draw_total_ms += elapsed;
                draw_calls++;
                if (elapsed > max_draw_ms) max_draw_ms = elapsed;
            } else if (refresh && render_count) {
                XSetClipMask(display, xlib.surf->gc, None);
                nk_xsurf_blit(window, xlib.surf, (unsigned)width, (unsigned)height);
                XFlush(display);
                blits++;
            }
            if (events || painted || refresh) next_frame = now_ms() + frame_ms;
        }
        if (shot && render_count) { snapshot(shot); break; }
        tick = now_ms();
        pending = XPending(display);
        if (child) delay = 18;
        if (focus_pending && delay > 15) delay = 15;
        if (services_visible() && service_due - tick < delay) delay = service_due - tick;
        for (int L = 0; L < NLAYER; L++) {
            struct nx_queue *q = &layers[L].q;
            if (!child && q->desired >= 0 && (q->desired != q->applied || q->commit_requested)) {
                long long target = q->due;
                if (L == L_LUT && !q->close_requested && lut_cooldown_until > target) target = lut_cooldown_until;
                if (target - tick < delay) delay = target - tick;
            }
        }
        if (lifetime > 0 && !queue.close_requested && started + lifetime - tick < delay)
            delay = started + lifetime - tick;
        if ((dirty || pending) && next_frame - tick < delay) delay = next_frame - tick;
        if (live && ev_fd < 0 && !child && delay > 250) delay = 250;
        if (live && delay > 400) delay = 400;
        if (press_active) {
            long long left = press_at + 550 - now_ms();
            if (left < delay) delay = left < 0 ? 0 : left;
        }
        if (confirm_del) {
            long long left = confirm_del_at + 3000 - now_ms();
            if (left < delay) delay = left < 0 ? 0 : left;
        }
        if (confirm_preset_op) {
            long long left = confirm_preset_at + 3000 - now_ms();
            if (left < delay) delay = left < 0 ? 0 : left;
        }
        if (banner[0]) {
            long long left = banner_until - now_ms();
            if (left < delay) delay = left < 0 ? 0 : left;
        }
        if (delay < 0) delay = 0;
        FD_ZERO(&fds);
        if (!pending) FD_SET(ConnectionNumber(display), &fds);
        if (child_fd >= 0 && !pipe_eof) FD_SET(child_fd, &fds);
        wait.tv_sec = (long)(delay / 1000);
        wait.tv_usec = (long)(delay % 1000) * 1000;
        select((child_fd > ConnectionNumber(display) ? child_fd : ConnectionNumber(display)) + 1,
               &fds, NULL, NULL, &wait);
        wakeups++;
    }
    if (!shot) { last_choice_save(L_PW); last_choice_save(L_LUT); }
    fprintf(stderr, "EXIT renders=%d elapsed_ms=%lld wakeups=%d blits=%d max_draw_ms=%lld draw_avg_ms=%.2f draw_n=%d\n",
            render_count, now_ms() - started, wakeups, blits, max_draw_ms,
            draw_calls ? (double)draw_total_ms / draw_calls : 0.0, draw_calls);
    restore_focus();
    nk_xlib_shutdown();
    nk_xfont_del(display, font);
    unlink("/tmp/nxui.visible");
    if (daemon_mode) unlink("/tmp/nxui.daemon.pid");
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    close(lockfd);
    return 0;
}
