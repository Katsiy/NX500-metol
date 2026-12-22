/* Visual theme, camera-native UI hierarchy, custom scrollbar, and rendering. */
#include "nxui_internal.h"

int bar_drag;

/* ── 视觉层级色彩体系（克制的专业相机原生菜单质感）────────────────────
 * 原则：深灰黑底贴合取景画面；取消大面积实心青块，用细边 + 底部/左侧
 * 强调条标示焦点；明确区分主操作（青色）、普通操作（深灰）、警示/重置
 * （暗红）、临时状态（暖琥珀），杜绝强光单手误触。 */
#define C_BG            nk_rgb(17, 20, 23)
#define C_BG_NATIVE     nk_rgb(15, 16, 18)
#define C_SURFACE       nk_rgb(26, 31, 36)
#define C_SURFACE_DIM   nk_rgb(21, 25, 29)
#define C_SURFACE_HOVER nk_rgb(35, 42, 49)
#define C_SURFACE_SEL   nk_rgb(28, 43, 50)
#define C_BORDER_SUBTLE nk_rgb(40, 47, 54)
#define C_BORDER_CARD   nk_rgb(36, 42, 48)
#define C_DIVIDER       nk_rgb(36, 42, 48)

#define C_TEXT_BRIGHT   nk_rgb(242, 246, 249)
#define C_TEXT_PRIMARY  nk_rgb(214, 222, 228)
#define C_TEXT_MUTED    nk_rgb(138, 151, 162)
#define C_TEXT_DIM      nk_rgb(96, 108, 118)

#define C_ACCENT        nk_rgb(76, 194, 212)
#define C_ACCENT_SOFT   nk_rgb(45, 96, 108)
#define C_ACCENT_BG     nk_rgb(26, 62, 71)
#define C_ACCENT_BG_ACT nk_rgb(34, 82, 94)

#define C_AMBER         nk_rgb(228, 174, 92)
#define C_AMBER_BG      nk_rgb(48, 37, 21)
#define C_AMBER_BORDER  nk_rgb(148, 110, 52)

#define C_DANGER        nk_rgb(232, 134, 134)
#define C_DANGER_BG     nk_rgb(43, 24, 26)
#define C_DANGER_BORDER nk_rgb(132, 62, 66)
#define C_DANGER_HOT_BG nk_rgb(86, 32, 36)
#define C_DANGER_HOT_BD nk_rgb(214, 98, 102)

void nxui_apply_theme(void) {
    struct nk_color bg = native_theme ? C_BG_NATIVE : C_BG;
    ctx->style.window.padding = nk_vec2(12, 8);
    ctx->style.window.spacing = nk_vec2(8, 5);
    ctx->style.window.background = bg;
    ctx->style.window.fixed_background = nk_style_item_color(bg);

    ctx->style.text.color = C_TEXT_PRIMARY;

    ctx->style.button.normal = nk_style_item_color(C_SURFACE);
    ctx->style.button.hover = nk_style_item_color(C_SURFACE_HOVER);
    ctx->style.button.active = nk_style_item_color(C_ACCENT_BG);
    ctx->style.button.border_color = C_BORDER_SUBTLE;
    ctx->style.button.border = 1.0f;
    ctx->style.button.text_normal = C_TEXT_PRIMARY;
    ctx->style.button.text_hover = C_TEXT_BRIGHT;
    ctx->style.button.text_active = C_TEXT_BRIGHT;
    ctx->style.button.rounding = native_theme ? 2.0f : 3.0f;

    ctx->style.selectable.normal = nk_style_item_color(C_SURFACE_DIM);
    ctx->style.selectable.hover = nk_style_item_color(C_SURFACE);
    ctx->style.selectable.pressed = nk_style_item_color(C_SURFACE_SEL);
    ctx->style.selectable.normal_active = nk_style_item_color(C_SURFACE_SEL);
    ctx->style.selectable.hover_active = nk_style_item_color(C_SURFACE_SEL);
    ctx->style.selectable.pressed_active = nk_style_item_color(C_ACCENT_BG);
    ctx->style.selectable.text_normal = C_TEXT_MUTED;
    ctx->style.selectable.text_hover = C_TEXT_PRIMARY;
    ctx->style.selectable.text_pressed = C_TEXT_BRIGHT;
    ctx->style.selectable.text_normal_active = C_TEXT_BRIGHT;
    ctx->style.selectable.text_hover_active = C_TEXT_BRIGHT;
    ctx->style.selectable.text_pressed_active = C_TEXT_BRIGHT;
    ctx->style.selectable.rounding = native_theme ? 2.0f : 3.0f;
}

static void style_tab(struct nk_style_button *s, int active) {
    if (active) {
        s->normal = nk_style_item_color(nk_rgb(26, 36, 42));
        s->hover = nk_style_item_color(nk_rgb(31, 44, 51));
        s->active = nk_style_item_color(C_ACCENT_BG);
        s->text_normal = C_TEXT_BRIGHT;
        s->text_hover = C_TEXT_BRIGHT;
        s->text_active = C_TEXT_BRIGHT;
        s->border = 0.0f;
    } else {
        s->normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
        s->hover = nk_style_item_color(nk_rgba(255, 255, 255, 14));
        s->active = nk_style_item_color(nk_rgba(255, 255, 255, 26));
        s->text_normal = C_TEXT_MUTED;
        s->text_hover = C_TEXT_PRIMARY;
        s->text_active = C_TEXT_BRIGHT;
        s->border = 0.0f;
    }
    s->rounding = 2.0f;
}

static void style_ghost(struct nk_style_button *s, int dim) {
    s->normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    s->hover = nk_style_item_color(nk_rgba(255, 255, 255, 14));
    s->active = nk_style_item_color(nk_rgba(255, 255, 255, 28));
    s->text_normal = dim ? C_TEXT_MUTED : C_TEXT_PRIMARY;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
    s->border = 0.0f;
    s->rounding = 2.0f;
}

static void style_nav(struct nk_style_button *s) {
    s->normal = nk_style_item_color(C_SURFACE_DIM);
    s->hover = nk_style_item_color(C_SURFACE);
    s->active = nk_style_item_color(C_SURFACE_HOVER);
    s->border_color = C_BORDER_CARD;
    s->border = 1.0f;
    s->text_normal = C_TEXT_MUTED;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
}

static void style_primary(struct nk_style_button *s) {
    s->normal = nk_style_item_color(C_ACCENT_BG);
    s->hover = nk_style_item_color(C_ACCENT_BG_ACT);
    s->active = nk_style_item_color(C_ACCENT_SOFT);
    s->border_color = C_ACCENT;
    s->border = 1.25f;
    s->text_normal = C_TEXT_BRIGHT;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
}

static void style_amber(struct nk_style_button *s) {
    s->normal = nk_style_item_color(C_AMBER_BG);
    s->hover = nk_style_item_color(nk_rgb(62, 47, 26));
    s->active = nk_style_item_color(nk_rgb(76, 56, 30));
    s->border_color = C_AMBER_BORDER;
    s->border = 1.25f;
    s->text_normal = C_AMBER;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
}

static void style_danger(struct nk_style_button *s, int hot) {
    s->normal = nk_style_item_color(hot ? C_DANGER_HOT_BG : C_DANGER_BG);
    s->hover = nk_style_item_color(hot ? nk_rgb(104, 38, 42) : nk_rgb(56, 30, 32));
    s->active = nk_style_item_color(nk_rgb(112, 40, 44));
    s->border_color = hot ? C_DANGER_HOT_BD : C_DANGER_BORDER;
    s->border = hot ? 1.5f : 1.0f;
    s->text_normal = hot ? C_TEXT_BRIGHT : C_DANGER;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
}

static void style_menu_focus(struct nk_style_button *s) {
    s->normal = nk_style_item_color(C_SURFACE_SEL);
    s->hover = nk_style_item_color(C_SURFACE_SEL);
    s->active = nk_style_item_color(C_ACCENT_BG);
    s->border_color = C_ACCENT;
    s->border = 1.5f;
    s->text_normal = C_TEXT_BRIGHT;
    s->text_hover = C_TEXT_BRIGHT;
    s->text_active = C_TEXT_BRIGHT;
}

static void draw_tab_underline(struct nk_rect r, struct nk_color col) {
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    nk_fill_rect(cv, nk_rect(r.x + 10.0f, r.y + r.h - 2.5f, r.w - 20.0f, 2.5f), 1.0f, col);
}

static void draw_card_frame(struct nk_rect r, int selected_card, int dim_card) {
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    if (selected_card) {
        nk_stroke_rect(cv, r, 3.0f, 1.5f, C_ACCENT);
        nk_fill_rect(cv, nk_rect(r.x + 1.0f, r.y + r.h - 3.5f, r.w - 2.0f, 3.0f), 1.0f, C_ACCENT);
    } else {
        nk_stroke_rect(cv, r, 3.0f, 1.0f, dim_card ? nk_rgb(28, 33, 38) : C_BORDER_CARD);
    }
}

/* 横向滚动条：按下即跳到该比例（tap-to-jump），按住移动每帧按绝对位置重算。 */
int scrollbar_row(struct nk_context *c, int sel, int n, int m1, int m2) {
    struct nk_rect b, track, fill, knob;
    struct nk_command_buffer *cv;
    float ratio, span;
    const float kw = 30.0f;
    int want, down, was;
    enum nk_widget_layout_states st = nk_widget(&b, c);
    {
        static int dumped;
        if (!dumped) {
            dumped = 1;
            fprintf(stderr, "BAR rect=%.0f,%.0f %.0fx%.0f st=%d\n", b.x, b.y, b.w, b.h, (int)st);
        }
    }
    if (st == NK_WIDGET_INVALID || n <= 0) return -1;
    cv = nk_window_get_canvas(c);
    track = nk_rect(b.x, b.y + (b.h - 6.0f) * 0.5f, b.w, 6.0f);
    ratio = (n > 1) ? (float)sel / (float)(n - 1) : 0.0f;
    down = nk_input_is_mouse_down(&c->input, NK_BUTTON_LEFT);
    was = bar_drag;
    if (nk_input_is_mouse_pressed(&c->input, NK_BUTTON_LEFT) &&
        nk_input_is_mouse_hovering_rect(&c->input, b))
        bar_drag = 1;
    want = -1;
    if (bar_drag || (was && !down)) {
        span = track.w - kw;
        if (span < 1.0f) span = 1.0f;
        ratio = (c->input.mouse.pos.x - track.x - kw * 0.5f) / span;
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;
        if (n > 1) want = (int)(ratio * (float)(n - 1) + 0.5f);
    }
    if (!down) bar_drag = 0;

    /* 统一青灰配色：与主题彻底一致，去掉突兀浅绿 */
    nk_fill_rect(cv, track, 3.0f, nk_rgb(29, 35, 40));
    fill = nk_rect(track.x, track.y, ratio * track.w, track.h);
    if (fill.w > 0.0f) nk_fill_rect(cv, fill, 3.0f, C_ACCENT_SOFT);

    if (n > 1) {
        struct nk_color mark[2];
        int mm[2], k;
        mark[0] = C_ACCENT;
        mark[1] = C_AMBER;
        mm[0] = m1;
        mm[1] = m2;
        for (k = 0; k < 2; k++) {
            float mx;
            if (mm[k] < 0 || mm[k] >= n) continue;
            mx = track.x + (track.w - 3.0f) * ((float)mm[k] / (float)(n - 1));
            nk_fill_rect(cv, nk_rect(mx, track.y - 3.0f, 3.0f, track.h + 6.0f), 1.0f, mark[k]);
        }
    }
    knob.w = kw;
    knob.h = 10.0f;
    knob.x = track.x + ratio * (track.w - kw);
    knob.y = b.y + (b.h - knob.h) * 0.5f;
    nk_fill_rect(cv, knob, 4.0f, C_ACCENT);
    if (want >= 0 && want != sel) {
        fprintf(stderr, "BAR sel=%d want=%d x=%.0f\n", sel, want, c->input.mouse.pos.x);
        return want;
    }
    return -1;
}

static void draw_header_divider(void) {
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    nk_fill_rect(cv, nk_rect(12.0f, 34.0f, (float)width - 24.0f, 1.0f), 0.0f, C_DIVIDER);
}

void draw(void) {
    char line[320], right_info[160];
    int i, start;
    struct nk_color bg = native_theme ? C_BG_NATIVE : C_BG;
    if (nk_begin(ctx, "NXWA", nk_rect(0, 0, (float)width, (float)height), NK_WINDOW_NO_SCROLLBAR)) {
        if (menu) {
            struct nk_style_button saved = ctx->style.button;
            nk_layout_row_begin(ctx, NK_STATIC, 24, 4);
            nk_layout_row_push(ctx, 300);
            nk_label_colored(ctx, "Metol  /  菜单", NK_TEXT_LEFT, C_TEXT_PRIMARY);
            nk_layout_row_push(ctx, 96);
            style_ghost(&ctx->style.button, 0);
            if (menu_history_n || parent_menu[0]) {
                if (nk_button_label(ctx, "返回")) back_menu();
            } else {
                nk_label(ctx, "", NK_TEXT_LEFT);
            }
            nk_layout_row_push(ctx, 96);
            if (nk_button_label(ctx, "滤镜")) {
                snprintf(return_menu, sizeof return_menu, "%s", menu_path);
                menu = 0;
                resize_panel();
            }
            nk_layout_row_push(ctx, 96);
            style_ghost(&ctx->style.button, 1);
            if (nk_button_label(ctx, "关闭")) queue.close_requested = 1;
            nk_layout_row_end(ctx);
            ctx->style.button = saved;
            draw_header_divider();
        } else {
            /* 滤镜页顶栏：左三格为主页签（透明文字+底边高亮），右三格为轻量化工具入口。
             * 保留 128+114+100+106+104+104 坐标对齐，零布局跳动。 */
            nk_bool on_lut = (!preset_view && cur == &layers[L_LUT]);
            nk_bool on_pw  = (!preset_view && cur == &layers[L_PW]);
            nk_bool on_pre = preset_view ? nk_true : nk_false;
            struct nk_style_button saved = ctx->style.button;

            nk_layout_row_begin(ctx, NK_STATIC, 24, 6);
            nk_layout_row_push(ctx, 128);
            {
                const char *tab = on_lut && lut_scope ? "LUT·VLOG" : "LUT";
                struct nk_rect r = nk_widget_bounds(ctx);
                style_tab(&ctx->style.button, on_lut);
                if (nk_button_label(ctx, tab)) {
                    if (on_lut) toggle_lut_scope();
                    else set_layer(L_LUT);
                }
                if (on_lut) draw_tab_underline(r, lut_scope ? C_AMBER : C_ACCENT);
            }
            nk_layout_row_push(ctx, 114);
            {
                struct nk_rect r = nk_widget_bounds(ctx);
                style_tab(&ctx->style.button, on_pw);
                if (nk_button_label(ctx, "FILMLAB")) set_layer(L_PW);
                if (on_pw) draw_tab_underline(r, C_ACCENT);
            }
            nk_layout_row_push(ctx, 100);
            {
                struct nk_rect r = nk_widget_bounds(ctx);
                style_tab(&ctx->style.button, on_pre);
                if (nk_button_label(ctx, "预设")) set_preset_view();
                if (on_pre) draw_tab_underline(r, C_ACCENT);
            }
            nk_layout_row_push(ctx, 106);
            if (on_lut) {
                if (ui_mode == UI_MIX) style_amber(&ctx->style.button);
                else style_ghost(&ctx->style.button, 1);
                if (nk_button_label(ctx, ui_mode == UI_MIX ? "退出混合" : "混合")) toggle_mix();
            } else {
                nk_label(ctx, "", NK_TEXT_LEFT);
            }
            nk_layout_row_push(ctx, 104);
            style_ghost(&ctx->style.button, 1);
            if (nk_button_label(ctx, "菜单")) {
                load_menu(return_menu[0] ? return_menu : "gui_ini.NX500");
            }
            nk_layout_row_push(ctx, 104);
            style_ghost(&ctx->style.button, 1);
            if (nk_button_label(ctx, "关闭")) queue.close_requested = 1;
            nk_layout_row_end(ctx);
            ctx->style.button = saved;
            draw_header_divider();
        }

        if (menu) {
            int last;
            float row_h = (menu_rows() <= 2 && menu_pages() == 1)
                          ? 52.0f : (native_theme ? 44.0f : 40.0f);
            start = page * MENU_PAGE;
            last = item_count < start + MENU_PAGE ? item_count : start + MENU_PAGE;
            nk_layout_row_dynamic(ctx, row_h, MENU_COLS);
            for (i = start; i < last; i++) {
                if (!strcmp(base_name(items[i].command), "telnet_toggle.sh"))
                    nx_services_label(&services, line, sizeof line);
                else
                    snprintf(line, sizeof line, "%s%s",
                             items[i].checkbox ? (checked(items[i].command) ? "[开] " : "[关] ") : "",
                             items[i].label);
                {
                    struct nk_style_button saved_button = ctx->style.button;
                    struct nk_rect r = nk_widget_bounds(ctx);
                    if (i == menu_cursor) style_menu_focus(&ctx->style.button);
                    if (nk_button_label(ctx, line)) {
                        ctx->style.button = saved_button;
                        menu_cursor = i;
                        activate_item(i);
                        break;
                    }
                    if (i == menu_cursor) {
                        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
                        nk_fill_rect(cv, nk_rect(r.x + 1.0f, r.y + 6.0f, 3.0f, r.h - 12.0f),
                                     1.0f, C_ACCENT);
                    }
                    ctx->style.button = saved_button;
                }
            }
            for (; (i - start) % MENU_COLS; i++) nk_label(ctx, "", NK_TEXT_LEFT);
            if (menu_pages() > 1) {
                struct nk_style_button saved = ctx->style.button;
                style_ghost(&ctx->style.button, 0);
                nk_layout_row_dynamic(ctx, native_theme ? 28 : 32, MENU_COLS);
                if (nk_button_label(ctx, "上一页")) {
                    page = page > 0 ? page - 1 : (item_count - 1) / MENU_PAGE;
                    menu_cursor = page * MENU_PAGE;
                    dirty = 1;
                }
                snprintf(line, sizeof line, "%d / %d", page + 1, (item_count + MENU_PAGE - 1) / MENU_PAGE);
                nk_label_colored(ctx, line, NK_TEXT_CENTERED, C_TEXT_MUTED);
                if (nk_button_label(ctx, "下一页")) {
                    page = (page + 1) % ((item_count + MENU_PAGE - 1) / MENU_PAGE);
                    menu_cursor = page * MENU_PAGE;
                    dirty = 1;
                }
                ctx->style.button = saved;
            }
        } else if (preset_view) {
            int gi, win = 5, first, idx;
            struct nk_style_button saved_btn = ctx->style.button;
            nk_layout_row_dynamic(ctx, 60, win);
            first = preset_sel - win / 2;
            if (first < 0) first = 0;
            if (first > NXUI_MAX_PRESETS - win) first = NXUI_MAX_PRESETS - win;
            if (first < 0) first = 0;
            for (gi = 0; gi < win; gi++) {
                idx = first + gi;
                if (idx >= NXUI_MAX_PRESETS) { nk_label(ctx, "", NK_TEXT_LEFT); continue; }
                {
                    nk_bool picked = (idx == preset_sel);
                    int filled = preset_filled(idx);
                    struct nk_style_selectable saved = ctx->style.selectable;
                    struct nk_rect r = nk_widget_bounds(ctx);
                    if (filled)
                        snprintf(line, sizeof line, "%d. %s",
                                 idx + 1, presets[idx].name[0] ? presets[idx].name : presets[idx].lut_key);
                    else
                        snprintf(line, sizeof line, "%d. [空槽]", idx + 1);
                    if (!filled) {
                        ctx->style.selectable.text_normal = C_TEXT_DIM;
                        ctx->style.selectable.text_normal_active = C_TEXT_MUTED;
                        ctx->style.selectable.text_hover_active = C_TEXT_MUTED;
                    }
                    if (nk_selectable_label(ctx, line, NK_TEXT_CENTERED, &picked)) {
                        preset_sel = idx;
                        confirm_preset_op = 0;
                        dirty = 1;
                    }
                    draw_card_frame(r, idx == preset_sel, !filled);
                    ctx->style.selectable = saved;
                }
            }

            /* 16px 信息行：主信息左对齐，次要搭配右对齐退后显示 */
            nk_layout_row_begin(ctx, NK_STATIC, 16, 2);
            if (!preset_filled(preset_sel)) {
                nk_layout_row_push(ctx, 480);
                nk_label_colored(ctx, "空槽 · 点「存为当前」保存当前生效色彩", NK_TEXT_LEFT, C_TEXT_MUTED);
                nk_layout_row_push(ctx, 208);
                snprintf(right_info, sizeof right_info, "%d/%d", preset_sel + 1, NXUI_MAX_PRESETS);
                nk_label_colored(ctx, right_info, NK_TEXT_RIGHT, C_TEXT_DIM);
            } else {
                const char *lk = presets[preset_sel].lut_key;
                const char *pk = presets[preset_sel].pw_key;
                int has_l = lk[0] && strcmp(lk, "-") != 0;
                const char *pdisp = (pk[0] && strcmp(pk, "-") != 0) ? pk : "不变";
                nk_layout_row_push(ctx, 430);
                if (has_l && presets[preset_sel].lut_is_blend) {
                    snprintf(line, sizeof line, "%d/%d · 混合: %s+%s (%d%%)",
                             preset_sel + 1, NXUI_MAX_PRESETS,
                             lk, presets[preset_sel].lut_b_key, presets[preset_sel].lut_strength);
                } else if (has_l) {
                    snprintf(line, sizeof line, "%d/%d · LUT: %s (%d%%)",
                             preset_sel + 1, NXUI_MAX_PRESETS, lk, presets[preset_sel].lut_strength);
                } else {
                    snprintf(line, sizeof line, "%d/%d · LUT: 不变",
                             preset_sel + 1, NXUI_MAX_PRESETS);
                }
                nk_label_colored(ctx, line, NK_TEXT_LEFT, C_ACCENT);
                nk_layout_row_push(ctx, 258);
                snprintf(right_info, sizeof right_info, "FilmLab: %s", pdisp);
                nk_label_colored(ctx, right_info, NK_TEXT_RIGHT, C_TEXT_MUTED);
            }
            nk_layout_row_end(ctx);

            nk_layout_row_dynamic(ctx, 16, 1);
            {
                int want = scrollbar_row(ctx, preset_sel, NXUI_MAX_PRESETS, -1, -1);
                if (want >= 0 && want != preset_sel) {
                    preset_sel = want;
                    confirm_preset_op = 0;
                    dirty = 1;
                }
            }

            nk_layout_row_dynamic(ctx, 26, 4);
            style_primary(&ctx->style.button);
            if (nk_button_label(ctx, "应用预设")) preset_apply(preset_sel);
            ctx->style.button = saved_btn;
            if (confirm_preset_op == 1) style_amber(&ctx->style.button);
            if (nk_button_label(ctx, confirm_preset_op == 1 ? "确认覆盖" : "存为当前"))
                preset_save_current(preset_sel);
            ctx->style.button = saved_btn;
            style_danger(&ctx->style.button, confirm_preset_op == 2);
            if (nk_button_label(ctx, confirm_preset_op == 2 ? "确认清空" : "清空槽位"))
                preset_clear_slot(preset_sel);
            ctx->style.button = saved_btn;
            style_nav(&ctx->style.button);
            if (nk_button_label(ctx, "应用退出") && !queue.close_requested)
                queue.close_requested = 1;
            ctx->style.button = saved_btn;
        } else if (count > 0) {
            int gi, win = 5, first, idx;
            int fav_mode = (lut_mode && lut_fav_only && !lut_scope && lut_fav_count > 0);
            int vis_n = fav_mode ? lut_fav_count : count;
            int vis_sel = fav_mode ? lut_vis_pos(selected) : selected;
            struct nk_style_button saved_btn = ctx->style.button;

            nk_layout_row_dynamic(ctx, 60, win);
            first = vis_sel - win / 2;
            if (first < 0) first = 0;
            if (first > vis_n - win) first = vis_n - win;
            if (first < 0) first = 0;
            for (gi = 0; gi < win; gi++) {
                int vidx = first + gi;
                if (vidx >= vis_n) { nk_label(ctx, "", NK_TEXT_LEFT); continue; }
                idx = fav_mode ? lut_fav_idx[vidx] : vidx;
                {
                    nk_bool picked = (idx == selected);
                    struct nk_style_selectable saved = ctx->style.selectable;
                    struct nk_rect r = nk_widget_bounds(ctx);
                    snprintf(line, sizeof line, "%s%s%s",
                             (lut_mode && !lut_scope && recipes[idx].value[0]) ? "★ " : "",
                             (lut_mode && idx == mix_a) ? "[A] " :
                             (lut_mode && idx == mix_b) ? "[B] " : "",
                             recipes[idx].label);
                    if (nk_selectable_label(ctx, line, NK_TEXT_CENTERED, &picked)) choose(idx);
                    draw_card_frame(r, idx == selected, 0);
                    ctx->style.selectable = saved;
                }
            }

            /* 16px 信息行：主次分层（左亮右淡），降低拍摄时扫视阅读成本 */
            nk_layout_row_begin(ctx, NK_STATIC, 16, 2);
            if (!lut_mode) {
                nk_layout_row_push(ctx, 310);
                snprintf(line, sizeof line, "%d/%d · %s",
                         selected + 1, count, recipes[selected].label);
                nk_label_colored(ctx, line, NK_TEXT_LEFT, C_TEXT_PRIMARY);
                nk_layout_row_push(ctx, 378);
                snprintf(right_info, sizeof right_info, "RGB %d/%d/%d · H%d S%d · 锐%d 对%d",
                         recipes[selected].value[0], recipes[selected].value[1], recipes[selected].value[2],
                         recipes[selected].value[3], recipes[selected].value[4],
                         recipes[selected].value[5], recipes[selected].value[6]);
                nk_label_colored(ctx, right_info, NK_TEXT_RIGHT, C_TEXT_DIM);
            } else if (compare_active) {
                nk_layout_row_push(ctx, 500);
                snprintf(line, sizeof line, "%d/%d · 临时对比中（点「返回效果」恢复 %s %d%%）",
                         vis_sel + 1, vis_n, compare_key, compare_strength);
                nk_label_colored(ctx, line, NK_TEXT_LEFT, C_AMBER);
                nk_layout_row_push(ctx, 188);
                nk_label_colored(ctx, fav_mode ? "★ 仅收藏" : "原厂预览", NK_TEXT_RIGHT, C_AMBER);
            } else if (active_lut_raw[0]) {
                nk_layout_row_push(ctx, 470);
                snprintf(line, sizeof line, "%d/%d · 生效: %s",
                         vis_sel + 1, vis_n, active_lut_disp);
                nk_label_colored(ctx, line, NK_TEXT_LEFT, C_ACCENT);
                nk_layout_row_push(ctx, 218);
                if (fav_mode)
                    snprintf(right_info, sizeof right_info, "★ 仅收藏 · 强度 %d%%", lut_strength);
                else
                    snprintf(right_info, sizeof right_info, "拨盘强度 %d%%", lut_strength);
                nk_label_colored(ctx, right_info, NK_TEXT_RIGHT, C_TEXT_DIM);
            } else {
                nk_layout_row_push(ctx, 470);
                snprintf(line, sizeof line, "%d/%d · 机身生效: 原厂（未挂载）",
                         vis_sel + 1, vis_n);
                nk_label_colored(ctx, line, NK_TEXT_LEFT, C_TEXT_MUTED);
                nk_layout_row_push(ctx, 218);
                snprintf(right_info, sizeof right_info, "%s",
                         fav_mode ? "★ 仅收藏" : "拨盘可调强度");
                nk_label_colored(ctx, right_info, NK_TEXT_RIGHT, C_TEXT_DIM);
            }
            nk_layout_row_end(ctx);

            nk_layout_row_dynamic(ctx, 16, 1);
            if (ui_mode == UI_MIX) {
                int cur_v = mix_focus ? mix_rb : mix_ra;
                int want = scrollbar_row(ctx, cur_v, 101, -1, -1);
                if (want >= 0 && want != cur_v) {
                    if (mix_focus) mix_rb = want; else mix_ra = want;
                    dirty = 1;
                }
            } else {
                int want = scrollbar_row(ctx, vis_sel, vis_n,
                                         (lut_mode && !fav_mode) ? mix_a : -1,
                                         (lut_mode && !fav_mode) ? mix_b : -1);
                if (want >= 0 && want != vis_sel) choose(fav_mode ? lut_fav_idx[want] : want);
            }

            if (ui_mode == UI_EDIT) {
                int b_del, b_fav = 0, b_ml, b_mr, b_done;
                if (lut_mode && !lut_scope) {
                    nk_layout_row_dynamic(ctx, 26, 5);
                    style_danger(&ctx->style.button, confirm_del);
                    b_del  = nk_button_label(ctx, confirm_del ? "确认删除" : "删除");
                    ctx->style.button = saved_btn;
                    if (recipes[selected].value[0]) style_amber(&ctx->style.button);
                    b_fav  = nk_button_label(ctx, recipes[selected].value[0] ? "取消收藏" : "★ 收藏");
                    ctx->style.button = saved_btn;
                    style_nav(&ctx->style.button);
                    b_ml   = nk_button_label(ctx, "‹ 左移");
                    b_mr   = nk_button_label(ctx, "右移 ›");
                    ctx->style.button = saved_btn;
                    style_primary(&ctx->style.button);
                    b_done = nk_button_label(ctx, "完成");
                    ctx->style.button = saved_btn;
                } else {
                    nk_layout_row_dynamic(ctx, 26, 4);
                    style_danger(&ctx->style.button, confirm_del);
                    b_del  = nk_button_label(ctx, confirm_del ? "确认删除" : "删除");
                    ctx->style.button = saved_btn;
                    style_nav(&ctx->style.button);
                    b_ml   = nk_button_label(ctx, "‹ 左移");
                    b_mr   = nk_button_label(ctx, "右移 ›");
                    ctx->style.button = saved_btn;
                    style_primary(&ctx->style.button);
                    b_done = nk_button_label(ctx, "完成");
                    ctx->style.button = saved_btn;
                }
                if (b_fav)  lib_fav(selected);
                if (b_ml)   { confirm_del = 0; lib_move(selected, -1); }
                if (b_mr)   { confirm_del = 0; lib_move(selected, +1); }
                if (b_done) { confirm_del = 0; ui_mode = UI_BROWSE; message("已退出编辑"); }
                if (b_del)  lib_delete(selected);
            } else if (ui_mode == UI_MIX) {
                nk_layout_row_dynamic(ctx, 26, 4);
                if (mix_focus == 0) style_primary(&ctx->style.button);
                if (nk_button_label(ctx, "设为A") && count > 0) {
                    mix_a = selected; mix_focus = 0;
                    snprintf(mix_key_a, sizeof mix_key_a, "%s", recipes[selected].key);
                    snprintf(status, sizeof status, "A = %s", recipes[selected].label);
                    dirty = 1;
                }
                ctx->style.button = saved_btn;
                if (mix_focus == 1) style_amber(&ctx->style.button);
                if (nk_button_label(ctx, "设为B") && count > 0) {
                    mix_b = selected; mix_focus = 1;
                    snprintf(mix_key_b, sizeof mix_key_b, "%s", recipes[selected].key);
                    snprintf(status, sizeof status, "B = %s", recipes[selected].label);
                    dirty = 1;
                }
                ctx->style.button = saved_btn;
                style_primary(&ctx->style.button);
                if (nk_button_label(ctx, "应用混合")) mix_apply();
                ctx->style.button = saved_btn;
                style_nav(&ctx->style.button);
                if (nk_button_label(ctx, "退出")) {
                    ui_mode = UI_BROWSE; mix_focus = 0; message("已退出混合");
                }
                ctx->style.button = saved_btn;
            } else if (lut_mode) {
                /* LUT 浏览态 6 格底栏：46+124+134+152+154+46 + 5×8 = 696 px
                 * 文案与视觉严格分层：
                 *   临时对比/返回效果（普通/暖琥珀） ≠ 重置滤镜（暗红警示）
                 *   应用退出（青色主操作）居中偏右方便拇指确认 */
                nk_layout_row_begin(ctx, NK_STATIC, 26, 6);
                nk_layout_row_push(ctx, 46);
                style_nav(&ctx->style.button);
                if (nk_button_label(ctx, "‹")) choose_step(-1);
                nk_layout_row_push(ctx, 124);
                ctx->style.button = saved_btn;
                if (fav_mode) style_amber(&ctx->style.button);
                if (nk_button_label(ctx, fav_mode ? "★ 仅收藏" : "仅收藏")) toggle_fav_filter();
                nk_layout_row_push(ctx, 134);
                ctx->style.button = saved_btn;
                if (compare_active) style_amber(&ctx->style.button);
                if (nk_button_label(ctx, compare_active ? "返回效果" : "临时对比")) toggle_compare();
                nk_layout_row_push(ctx, 152);
                ctx->style.button = saved_btn;
                style_primary(&ctx->style.button);
                if (nk_button_label(ctx, "应用退出") && !queue.close_requested) {
                    queue.close_requested = 1;
                }
                nk_layout_row_push(ctx, 154);
                ctx->style.button = saved_btn;
                style_danger(&ctx->style.button, 0);
                if (nk_button_label(ctx, "重置滤镜") && !queue.close_requested) {
                    if (child) message("正在执行 · 请稍候");
                    else {
                        char restore_cmd[1024];
                        snprintf(restore_cmd, sizeof restore_cmd, "%s off", engine);
                        if (start_child(8, -1, restore_cmd)) {
                            compare_active = 0;
                            queue.applied = -1;
                            queue.desired = -1;
                            message("正在重置滤镜…");
                        } else message("还原启动失败");
                    }
                }
                nk_layout_row_push(ctx, 46);
                ctx->style.button = saved_btn;
                style_nav(&ctx->style.button);
                if (nk_button_label(ctx, "›")) choose_step(+1);
                nk_layout_row_end(ctx);
                ctx->style.button = saved_btn;
            } else {
                /* FilmLab 浏览态 4 列底栏：上一项 / 保存并关闭（主操作） / 重置中性（警示） / 下一项 */
                nk_layout_row_dynamic(ctx, 26, 4);
                style_nav(&ctx->style.button);
                if (nk_button_label(ctx, "‹ 上一个")) choose(selected - 1);
                ctx->style.button = saved_btn;
                style_primary(&ctx->style.button);
                if (nk_button_label(ctx, "保存并关闭") && !queue.close_requested) {
                    if (!child && selected == queue.applied) {
                        close_after_child = 1;
                        if (!start_child(2, -1, "prefman save 0")) {
                            close_after_child = 0;
                            message("保存启动失败");
                        }
                    } else {
                        nx_queue_select_now(&queue, selected, now_ms());
                        queue.commit_requested = 1;
                        queue.close_requested = 1;
                    }
                }
                ctx->style.button = saved_btn;
                style_danger(&ctx->style.button, 0);
                if (nk_button_label(ctx, "重置中性") && !queue.close_requested) {
                    if (child) message("正在执行 · 请稍候");
                    else {
                        char reset_cmd[1024];
                        snprintf(reset_cmd, sizeof reset_cmd, "%s neutral", engine);
                        if (start_child(7, -1, reset_cmd)) {
                            queue.applied = -1;
                            queue.desired = -1;
                            message("正在还原中性…");
                        } else message("还原启动失败");
                    }
                }
                ctx->style.button = saved_btn;
                style_nav(&ctx->style.button);
                if (nk_button_label(ctx, "下一个 ›")) choose(selected + 1);
                ctx->style.button = saved_btn;
            }
        } else {
            nk_layout_row_dynamic(ctx, 60, 1);
            nk_label_colored(ctx,
                             lut_mode ? "滤镜库为空 · 见 /tmp/nxui.log 与 /mnt/mmc/looks"
                                      : "配方表不可用 · 见 /tmp/nxui.log",
                             NK_TEXT_LEFT, C_TEXT_MUTED);
        }

        nk_layout_row_dynamic(ctx, 23, 1);
        if (ui_mode == UI_MIX && count > 0) {
            int rr, ss;
            mix_ratio(&rr, &ss);
            snprintf(line, sizeof line, "A %d%%   B %d%%   -> 比例 %d%% / 强度 %d%%",
                     mix_ra, mix_rb, rr, ss);
            nk_label_colored(ctx, line, NK_TEXT_LEFT, C_ACCENT);
        } else {
            nk_label_colored(ctx, live ? status : "演示模式 · 未连接相机",
                             NK_TEXT_LEFT, C_TEXT_MUTED);
        }

        if (banner[0]) {
            const struct nk_user_font *f = ctx->style.font;
            struct nk_command_buffer *cb = nk_window_get_canvas(ctx);
            float tw = f->width(f->userdata, f->height, banner, (int)strlen(banner));
            float bw = tw + 48, bh = 46;
            struct nk_rect r;
            if (bw > width - 40) bw = width - 40;
            r = nk_rect((width - bw) / 2, height / 2 - bh / 2, bw, bh);
            nk_fill_rect(cb, r, 6, nk_rgba(16, 20, 24, 244));
            nk_stroke_rect(cb, r, 6, 1.5f, C_ACCENT);
            nk_draw_text(cb, nk_rect(r.x + 24, r.y + (bh - f->height) / 2 + 2, tw, f->height),
                         banner, (int)strlen(banner), f, nk_rgba(0, 0, 0, 0), C_TEXT_BRIGHT);
        }
        if (dialog_on) {
            const struct nk_user_font *f = ctx->style.font;
            struct nk_command_buffer *cb = nk_window_get_canvas(ctx);
            const char *lines[8];
            int nlines = 0, k = 0;
            const char *p2 = dialog;
            float maxw = 0;
            while (*p2 && nlines < 8) {
                const char *nl = strchr(p2, '\n');
                size_t len = nl ? (size_t)(nl - p2) : strlen(p2);
                float w = f->width(f->userdata, f->height, p2, (int)len);
                if (w > maxw) maxw = w;
                lines[nlines++] = p2;
                if (!nl) break;
                p2 = nl + 1;
            }
            {
                float bw = maxw + 56, bh = (float)nlines * 24 + 74;
                struct nk_rect r, btn;
                if (bw > width - 32) bw = width - 32;
                if (bh > height - 16) bh = height - 16;
                r = nk_rect((width - bw) / 2, (height - bh) / 2, bw, bh);
                nk_fill_rect(cb, r, 6, nk_rgba(14, 18, 22, 246));
                nk_stroke_rect(cb, r, 6, 1.5f, C_ACCENT);
                for (k = 0; k < nlines; k++) {
                    const char *nl = strchr(lines[k], '\n');
                    int len = nl ? (int)(nl - lines[k]) : (int)strlen(lines[k]);
                    float w = f->width(f->userdata, f->height, lines[k], len);
                    float x = r.x + (bw - w) / 2;
                    float y = r.y + 18 + k * 24;
                    if (x < r.x + 12) x = r.x + 12;
                    if (w > bw - 24) len = (int)((bw - 24) / (f->height * 0.62f));
                    nk_draw_text(cb, nk_rect(x, y, w, f->height), lines[k], len, f,
                                 nk_rgba(0, 0, 0, 0), C_TEXT_PRIMARY);
                }
                btn = nk_rect(r.x + bw - 108, r.y + bh - 44, 92, 30);
                nk_fill_rect(cb, btn, 4, C_ACCENT_BG);
                nk_stroke_rect(cb, btn, 4, 1.0f, C_ACCENT);
                {
                    static const char lbl[] = "关闭";
                    float lw = f->width(f->userdata, f->height, lbl, (int)strlen(lbl));
                    nk_draw_text(cb, nk_rect(btn.x + (btn.w - lw) / 2,
                                             btn.y + (btn.h - f->height) / 2 + 2,
                                             lw, f->height),
                                 lbl, (int)strlen(lbl), f, nk_rgba(0, 0, 0, 0), C_TEXT_BRIGHT);
                }
                dialog_close = btn;
            }
        }
    }
    nk_end(ctx);
    nk_xlib_render(window, bg);
    XFlush(display);
}

void snapshot(const char *path) {
    XImage *img;
    FILE *f;
    int x, y;
    XSync(display, False);
    img = XGetImage(display, window, 0, 0, (unsigned)width, (unsigned)height, AllPlanes, ZPixmap);
    if (!img || !(f = fopen(path, "wb"))) {
        if (img) XDestroyImage(img);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", width, height);
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            unsigned long p = XGetPixel(img, x, y);
            unsigned long masks[3] = {img->red_mask, img->green_mask, img->blue_mask};
            int c;
            for (c = 0; c < 3; c++) {
                unsigned long m = masks[c], v = p & m;
                if (!m) { fputc(0, f); continue; }
                while (!(m & 1)) { m >>= 1; v >>= 1; }
                fputc((int)(v * 255 / m), f);
            }
        }
    }
    fclose(f);
    XDestroyImage(img);
}
