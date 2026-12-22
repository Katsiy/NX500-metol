/* Hardware keymap, mechanical dial debounce, and semantic action dispatch. */
#include "nxui_internal.h"

static const char *const act_names[] = {
    "none", "prev", "next", "ok", "close",
    "edit", "mix", "del", "movel", "mover",
    "inc", "dec", "left", "right",
    "switch", "up", "down"
};

/* code 非 0 表示按「X keycode」匹配，用来接那些没有 keysym 的键（NoSymbol）。 */
static struct { KeySym sym; unsigned code; int act; } keymap[KEYMAP_MAX];
int keymap_n;

static int action_from_name(const char *s) {
    int i;
    for (i = 1; i < (int)(sizeof act_names / sizeof *act_names); i++)
        if (!strcmp(s, act_names[i])) return i;
    return ACT_NONE;
}

KeySym parse_keysym(const char *s) {
    const char *p;
    unsigned long v = 0;
    if (!s || !*s) return NoSymbol;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for (p = s + 2; *p; p++) {
            int d;
            if (*p >= '0' && *p <= '9') d = *p - '0';
            else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
            else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
            else return NoSymbol;
            v = v * 16u + (unsigned long)d;
        }
        return (KeySym)v;
    }
    return XStringToKeysym(s);
}

void keymap_add(const char *name, int act) {
    KeySym k = NoSymbol;
    unsigned code = 0;
    int i;
    if (!name || !*name || keymap_n >= KEYMAP_MAX) return;
    if (name[0] == '#') {
        const char *p = name + 1;
        if (!*p) return;
        for (; *p; p++) {
            if (*p < '0' || *p > '9') { fprintf(stderr, "KEYMAP bad keycode %s\n", name); return; }
            code = code * 10u + (unsigned)(*p - '0');
        }
        if (!code) { fprintf(stderr, "KEYMAP bad keycode %s\n", name); return; }
    } else {
        k = parse_keysym(name);
        if (k == NoSymbol) { fprintf(stderr, "KEYMAP unknown keysym %s\n", name); return; }
    }
    for (i = 0; i < keymap_n; i++) {
        if (keymap[i].sym != k || keymap[i].code != code) continue;
        if (act == ACT_NONE) {
            memmove(&keymap[i], &keymap[i + 1],
                    (size_t)(keymap_n - i - 1) * sizeof keymap[0]);
            keymap_n--;
        } else keymap[i].act = act;
        return;
    }
    if (act == ACT_NONE) return;
    keymap[keymap_n].sym = k;
    keymap[keymap_n].code = code;
    keymap[keymap_n].act = act;
    keymap_n++;
}

void keymap_defaults(void) {
    /* 桌面 / Xvfb 的标准键 */
    keymap_add("Left", ACT_LEFT);   keymap_add("Up", ACT_UP);
    keymap_add("Right", ACT_RIGHT); keymap_add("Down", ACT_DOWN);
    keymap_add("Return", ACT_OK);  keymap_add("KP_Enter", ACT_OK);
    keymap_add("space", ACT_OK);
    keymap_add("Escape", ACT_CLOSE);
    keymap_add("F1", ACT_EDIT);
    keymap_add("F2", ACT_MIX);

    /* 机身键位实测（2026-11-02） */
    keymap_add("KP_Up", ACT_UP);      keymap_add("KP_Left", ACT_LEFT);
    keymap_add("KP_Down", ACT_DOWN);  keymap_add("KP_Right", ACT_RIGHT);
    keymap_add("XF86AudioPrev", ACT_PREV);   /* EV 拨盘 ← */
    keymap_add("XF86AudioNext", ACT_NEXT);   /* EV 拨盘 → */
    keymap_add("Menu", ACT_CLOSE);           /* MENU 键当退出 */
    keymap_add("KP_Delete", ACT_CLOSE);      /* BACK 键当退出 */
    keymap_add("XF86Tools", ACT_EDIT);       /* 播放键 = 进编辑态 */
    keymap_add("XF86HomePage", ACT_MIX);     /* Fn = 进混合态 */
    keymap_add("XF86ScrollDown", ACT_DEC);   /* 右上拨盘 ← */
    keymap_add("XF86ScrollUp", ACT_INC);     /* 右上拨盘 → */

    /* 单击 WiFi 或 AEL = 换层 */
    keymap_add("XF86Mail", ACT_SWITCH);
    keymap_add("#223", ACT_SWITCH);
    keymap_add("#222", ACT_SWITCH);
    keymap_add("#224", ACT_SWITCH);
}

void keymap_load(void) {
    char path[256], line[160], name[64], act[32];
    FILE *f;
    if (!state_dir || !*state_dir) return;
    snprintf(path, sizeof path, "%s/keys.conf", state_dir);
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        if (sscanf(line, "%63s %31s", name, act) != 2) continue;
        keymap_add(name, action_from_name(act));
    }
    fclose(f);
    fprintf(stderr, "KEYMAP conf=%s entries=%d\n", path, keymap_n);
}

int keymap_action(KeySym k, unsigned code) {
    int i;
    for (i = 0; i < keymap_n; i++)
        if (keymap[i].code && keymap[i].code == code) return keymap[i].act;
    for (i = 0; i < keymap_n; i++)
        if (!keymap[i].code && keymap[i].sym == k) return keymap[i].act;
    return ACT_NONE;
}

/* 滚轮/拨盘去抖与反向毛刺过滤 */
static int dial_last_dir;
static Time dial_last_time;
static int dial_has_last;

int dial_dir_for_key(KeySym k, unsigned code) {
    static int inited;
    static KeySym ks_prev, ks_next, ks_down, ks_up;
    if (code == 173 || code == 186) return -1;
    if (code == 171 || code == 185) return +1;
    if (!inited) {
        ks_prev = parse_keysym("XF86AudioPrev");
        ks_next = parse_keysym("XF86AudioNext");
        ks_down = parse_keysym("XF86ScrollDown");
        ks_up   = parse_keysym("XF86ScrollUp");
        inited = 1;
    }
    if (k != NoSymbol && (k == ks_prev || k == ks_down)) return -1;
    if (k != NoSymbol && (k == ks_next || k == ks_up)) return +1;
    return 0;
}

int dial_accept(int dir, Time ev_time, Bool send_event) {
    if (!dir) return 1;
    if (send_event || ev_time == 0) return 1;
    if (dial_has_last) {
        unsigned long dt = (unsigned long)(ev_time - dial_last_time);
        if (dir == dial_last_dir && dt < 25u) return 0;   /* 同向触点连抖 */
        if (dir != dial_last_dir && dt < 80u) return 0;   /* 反向相位毛刺 */
    }
    dial_last_dir = dir;
    dial_last_time = ev_time;
    dial_has_last = 1;
    return 1;
}

void logline(const char *s) {
    if (!inputlog) return;
    fprintf(inputlog, "%lld %s\n", now_ms(), s);
    fflush(inputlog);
}

void bump_strength(int delta) {
    int *v = mix_focus ? &mix_rb : &mix_ra;
    int nv = *v + delta;
    if (nv < 0) nv = 0;
    if (nv > 100) nv = 100;
    if (nv == *v) return;
    *v = nv;
    dirty = 1;
}

void bump_lut_strength(int delta) {
    int nv;
    long long now;
    if (!lut_mode || count <= 0 || queue.close_requested) return;
    nv = lut_strength + delta;
    if (nv < 0) nv = 0;
    if (nv > 100) nv = 100;
    if (nv == lut_strength) return;
    compare_active = 0;
    lut_strength = nv;
    queue.applied = -1;
    now = now_ms();
    nx_queue_select(&queue, selected, now);
    queue.due = now + NXUI_LUT_STRENGTH_DEBOUNCE_MS;
    preview_status();
}

void do_action(int act) {
    if (act == ACT_NONE) return;
    if (dialog_on) {
        if (act == ACT_OK || act == ACT_CLOSE) { dialog_on = 0; dirty = 1; }
        return;
    }
    if (act == ACT_CLOSE) {
        if (menu && (menu_history_n || parent_menu[0])) back_menu();
        else queue.close_requested = 1;
        return;
    }
    if (act == ACT_SWITCH) {
        if (menu) {
            snprintf(return_menu, sizeof return_menu, "%s", menu_path);
            menu = 0; set_layer(L_LUT); resize_panel();
        } else if (preset_view) {
            set_layer(L_LUT);
        } else if (lut_mode) {
            set_layer(L_PW);
        } else {
            set_preset_view();
        }
        dirty = 1;
        return;
    }
    if (menu) {
        int moved = 0;
        if (act == ACT_OK && item_count > 0) { activate_item(menu_cursor); return; }
        if (item_count > 0) {
            if (act == ACT_LEFT || act == ACT_PREV || act == ACT_DEC) {
                menu_cursor = (menu_cursor - 1 + item_count) % item_count;
                moved = 1;
            } else if (act == ACT_RIGHT || act == ACT_NEXT || act == ACT_INC) {
                menu_cursor = (menu_cursor + 1) % item_count;
                moved = 1;
            } else if (act == ACT_UP) {
                if (menu_cursor >= MENU_COLS) menu_cursor -= MENU_COLS;
                else {
                    int col = menu_cursor % MENU_COLS;
                    int target = ((item_count - 1) / MENU_COLS) * MENU_COLS + col;
                    if (target >= item_count) target -= MENU_COLS;
                    if (target >= 0) menu_cursor = target;
                }
                moved = 1;
            } else if (act == ACT_DOWN) {
                if (menu_cursor + MENU_COLS < item_count) menu_cursor += MENU_COLS;
                else {
                    int col = menu_cursor % MENU_COLS;
                    menu_cursor = col < item_count ? col : 0;
                }
                moved = 1;
            }
        }
        if (moved) {
            page = menu_cursor / MENU_PAGE;
            fprintf(stderr, "MENU_CURSOR index=%d page=%d\n", menu_cursor, page);
            dirty = 1;
        }
        return;
    }
    if (preset_view) {
        switch (act) {
        case ACT_UP:
        case ACT_PREV:
        case ACT_LEFT:
        case ACT_DEC: choose_step(-1); break;
        case ACT_DOWN:
        case ACT_NEXT:
        case ACT_RIGHT:
        case ACT_INC: choose_step(+1); break;
        case ACT_OK:  preset_apply(preset_sel); break;
        default: break;
        }
        dirty = 1;
        return;
    }
    switch (act) {
    case ACT_UP:
    case ACT_PREV: choose_step(-1); break;
    case ACT_DOWN:
    case ACT_NEXT: choose_step(+1); break;
    case ACT_LEFT:
        if (ui_mode == UI_MIX) { mix_focus = 0; message("正在调 A"); break; }
        choose_step(-1); break;
    case ACT_RIGHT:
        if (ui_mode == UI_MIX) { mix_focus = 1; message("正在调 B"); break; }
        choose_step(+1); break;
    case ACT_EDIT:
        if (lut_mode && lut_scope) { message("V-Log 表的增删排序用命令行 lut.sh"); break; }
        ui_mode = (ui_mode == UI_EDIT) ? UI_BROWSE : UI_EDIT;
        confirm_del = 0;
        message(ui_mode == UI_EDIT
                ? (lut_mode ? "编辑：删除 / ★ 收藏 / 左移 / 右移 / 完成" : "编辑：删除 / 左移 / 右移 / 完成")
                : "已退出编辑");
        break;
    case ACT_MIX: toggle_mix(); return;
    case ACT_DEL:    if (ui_mode == UI_EDIT) lib_delete(selected); break;
    case ACT_MOVE_L: if (ui_mode == UI_EDIT) lib_move(selected, -1); break;
    case ACT_MOVE_R: if (ui_mode == UI_EDIT) lib_move(selected, +1); break;
    case ACT_INC:
        if (ui_mode == UI_MIX) { bump_strength(+5); break; }
        if (lut_mode && ui_mode == UI_BROWSE) { bump_lut_strength(+10); break; }
        choose_step(+1); break;
    case ACT_DEC:
        if (ui_mode == UI_MIX) { bump_strength(-5); break; }
        if (lut_mode && ui_mode == UI_BROWSE) { bump_lut_strength(-10); break; }
        choose_step(-1); break;
    case ACT_OK:
        if (ui_mode == UI_MIX) { mix_apply(); break; }
        if (ui_mode == UI_EDIT) { ui_mode = UI_BROWSE; message("已退出编辑"); break; }
        if (!child && count > 0) {
            nx_queue_select_now(&queue, selected, now_ms());
            queue.commit_requested = 1;
            queue.close_requested = 1;
        }
        break;
    }
    dirty = 1;
}
