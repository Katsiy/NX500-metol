#ifndef NXUI_INTERNAL_H
#define NXUI_INTERNAL_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_STANDARD_IO
#define NK_INCLUDE_STANDARD_VARARGS
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#ifdef NXUI_NK_IMPLEMENT
#define NK_IMPLEMENTATION
#endif
#include "vendor/nuklear.h"

#define NK_XLIB_USE_XFT
#ifdef NXUI_NK_IMPLEMENT
#define NK_XLIB_IMPLEMENTATION
#endif
#include "vendor/nuklear_xlib.h"

#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "nxui_model.h"
#include "nxui_services.h"

/* 菜单网格：3 列 × 4 行 = 12 项/页 */
#define MENU_COLS 3
#define MENU_ROWS 4
#define MENU_PAGE (MENU_COLS * MENU_ROWS)

#define L_LUT 0
#define L_PW  1
#define NLAYER 2

#define UI_BROWSE 0
#define UI_EDIT   1
#define UI_MIX    2

#define MENU_HISTORY_MAX 16
#define NXUI_MAX_PRESETS 8
#define KEYMAP_MAX 40

enum {
    ACT_NONE = 0,
    ACT_PREV,
    ACT_NEXT,
    ACT_OK,
    ACT_CLOSE,
    ACT_EDIT,
    ACT_MIX,
    ACT_DEL,
    ACT_MOVE_L,
    ACT_MOVE_R,
    ACT_INC,
    ACT_DEC,
    ACT_LEFT,
    ACT_RIGHT,
    ACT_SWITCH,
    ACT_UP,
    ACT_DOWN
};

struct nx_layer {
    struct nx_recipe rec[NXUI_MAX_RECIPES];
    int n, sel;
    const char *path, *eng;
    struct nx_queue q;
};

struct nx_preset {
    char name[64];
    char lut_key[64];
    int  lut_strength;
    char pw_key[64];
    int  lut_is_blend;
    char lut_b_key[64];
    int  lut_ratio;
};

/* Core UI / window / layer state (defined in nxui.c) */
extern struct nx_item items[NXUI_MAX_ITEMS];
extern const char *root;
extern int item_count, menu, page, menu_cursor, live, dirty, quit;
extern int native_theme;
extern struct nx_layer layers[NLAYER];
extern struct nx_layer *cur;
extern const char *lut_path_std, *lut_path_vlog;
extern int lut_scope;
extern char scope_key[2][96];
extern char return_menu[NXUI_PATH];
extern int close_after_child;
extern int ui_mode;
extern int confirm_del;
extern long long confirm_del_at;
extern int mix_a, mix_b, mix_ra, mix_rb, mix_focus;
extern char mix_key_a[96], mix_key_b[96];
extern int press_active, press_x, press_y;
extern long long press_at;
extern const char *state_dir;
extern const char *inputlog_path;
extern FILE *inputlog;
extern int busy_kind;
extern pid_t child;
extern struct nx_services services;
extern char status[384];
extern const char *engine_argv[9];
extern char banner[256];
extern char dialog[1024];
extern int dialog_on;
extern struct nk_rect dialog_close;
extern char menu_path[NXUI_PATH];
extern char parent_menu[NXUI_PATH];
extern int menu_history_n;
extern int lut_strength;
extern int lut_running_strength;
extern char exec_arg1[96], exec_arg2[96], exec_arg3[96], exec_arg4[16];
extern Display *display;
extern Window window;
extern int screen, width, height;
extern struct nk_context *ctx;

/* Focus state (defined in nxui_focus.c) */
extern Window prev_focus, camera_focus;
extern int prev_revert;
extern int focus_saved, focus_restored, panel_unmapped;
extern int focus_pending;
extern long long focus_pending_at;
extern KeyCode ev_keycode;
extern int ev_pressed_here;

/* Favorites state (defined in nxui_favorites.c) */
extern const char *lut_order_path;
extern int lut_fav_only;
extern int lut_fav_idx[NXUI_MAX_RECIPES], lut_fav_count;

/* Active LUT / PW & Presets state (defined in nxui_presets.c) */
extern const char *lut_current_path;
extern const char *pw_current_path;
extern char active_lut_raw[160], active_lut_disp[160], active_lut_key[64];
extern int active_lut_pct, active_lut_is_blend;
extern char active_blend_b[64];
extern int active_blend_r, active_blend_s;
extern int lut_current_seen;
extern char lut_applied_key[64], lut_applied_b_key[64];
extern int lut_applied_is_blend, lut_applied_r, lut_applied_pct;
extern char active_pw_key[64];
extern int compare_active, compare_strength, compare_is_blend, compare_r, compare_s;
extern char compare_key[64], compare_b_key[64];
extern struct nx_preset presets[NXUI_MAX_PRESETS];
extern int preset_view, preset_sel;
extern int confirm_preset_op;
extern long long confirm_preset_at;
extern const char *presets_path;
extern int preset_apply_stage, preset_apply_slot;

/* Render state (defined in nxui_render.c) */
extern int bar_drag;

/* Input state (defined in nxui_input.c) */
extern int keymap_n;

/* Layer shorthand macros */
#define recipes             (cur->rec)
#define count               (cur->n)
#define selected            (cur->sel)
#define engine              (cur->eng)
#define queue               (cur->q)
#define lut_mode            (cur == &layers[L_LUT])
#define recipes_path_global (cur->path)

/* Core functions (nxui.c) */
long long now_ms(void);
void message(const char *s);
const char *base_name(const char *p);
int checked(const char *name);
int menu_rows(void);
int menu_pages(void);
void resize_panel(void);
void preview_status(void);
void set_layer(int want);
void set_preset_view(void);
void toggle_lut_scope(void);
int load_menu(const char *source);
int enter_menu(const char *source);
void back_menu(void);
void choose(int index);
void choose_step(int delta);
int start_child(int kind, int index, const char *command);
int run_engine(const char *verb, const char *a1, const char *a2, const char *a3, int refresh);
int run_engine4(const char *verb, const char *a1, const char *a2, const char *a3, const char *a4, int refresh);
int busy_guard(void);
void lib_delete(int idx);
void lib_move(int idx, int delta);
void mix_ratio(int *r, int *s);
void mix_apply(void);
void toggle_mix(void);
void activate_item(int index);

/* Focus functions (nxui_focus.c) */
int ignore_xerror(Display *dpy, XErrorEvent *ev);
int ev_key_is_down(void);
void forward_ev_release(void);
void save_focus(void);
void take_focus_or_defer(void);
void poll_deferred_focus(void);
void restore_focus(void);

/* Favorites functions (nxui_favorites.c) */
void sync_lut_favs(void);
void load_lut_favs(void);
int lut_vis_pos(int real_idx);
void lib_fav(int idx);
void toggle_fav_filter(void);

/* Presets & active-state functions (nxui_presets.c) */
void refresh_active_lut(void);
void refresh_active_pw(void);
void note_lut_applied_single(const char *key, int pct);
void note_lut_applied_blend(const char *a_key, int r, const char *b_key, int s);
void note_lut_cleared(void);
void note_pw_applied(const char *key);
void note_pw_cleared(void);
void toggle_compare(void);
int preset_filled(int i);
void presets_init_empty(void);
void presets_load(void);
int presets_save(void);
void preset_save_current(int slot);
void preset_clear_slot(int slot);
void preset_apply(int slot);

/* Input functions (nxui_input.c) */
KeySym parse_keysym(const char *s);
void keymap_add(const char *name, int act);
void keymap_defaults(void);
void keymap_load(void);
int keymap_action(KeySym k, unsigned code);
int dial_dir_for_key(KeySym k, unsigned code);
int dial_accept(int dir, Time ev_time, Bool send_event);
void logline(const char *s);
void bump_strength(int delta);
void bump_lut_strength(int delta);
void do_action(int act);

/* Render functions (nxui_render.c) */
void nxui_apply_theme(void);
int scrollbar_row(struct nk_context *c, int sel, int n, int m1, int m2);
void draw(void);
void snapshot(const char *path);

#endif
