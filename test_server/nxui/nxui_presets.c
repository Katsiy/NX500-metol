/* Active LUT/FilmLab state tracking, temporary factory compare, and combo presets. */
#include "nxui_internal.h"
#include <sys/stat.h>

/* ── 机身真实生效 LUT / FilmLab + 一键临时对比 ─────────────────────── */
const char *lut_current_path = "/tmp/nx/lut/current";
const char *pw_current_path = "/tmp/nx/filmlab/current";
char active_lut_raw[160], active_lut_disp[160], active_lut_key[64];
int active_lut_pct, active_lut_is_blend;
char active_blend_b[64];
int active_blend_r, active_blend_s;
int lut_current_seen;
char lut_applied_key[64], lut_applied_b_key[64];
int lut_applied_is_blend, lut_applied_r, lut_applied_pct = 100;
char active_pw_key[64];

int compare_active, compare_strength = 100, compare_is_blend, compare_r, compare_s;
char compare_key[64], compare_b_key[64];

/* ── 我的预设（LUT + FilmLab 组合槽）──────────────────────────────── */
struct nx_preset presets[NXUI_MAX_PRESETS];
int preset_view, preset_sel;
int confirm_preset_op;              /* 0=无 1=确认覆盖 2=确认清空 */
long long confirm_preset_at;
const char *presets_path = "/mnt/mmc/nxui/presets.txt";
int preset_apply_stage, preset_apply_slot;

static const char *label_for_key(int layer_id, const char *key) {
    int i;
    if (!key || !*key || !strcmp(key, "-")) return NULL;
    for (i = 0; i < layers[layer_id].n; i++) {
        if (!strcmp(layers[layer_id].rec[i].key, key))
            return layers[layer_id].rec[i].label;
    }
    return key;
}

void note_lut_applied_single(const char *key, int pct) {
    if (!key || !*key || !nx_key_valid(key)) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(lut_applied_key, sizeof lut_applied_key, "%s", key);
    lut_applied_b_key[0] = 0;
    lut_applied_is_blend = 0;
    lut_applied_r = 0;
    lut_applied_pct = pct;
}

void note_lut_applied_blend(const char *a_key, int r, const char *b_key, int s) {
    if (!a_key || !b_key || !nx_key_valid(a_key) || !nx_key_valid(b_key)) return;
    if (r < 0) r = 0;
    if (r > 100) r = 100;
    if (s < 0) s = 0;
    if (s > 100) s = 100;
    snprintf(lut_applied_key, sizeof lut_applied_key, "%s", a_key);
    snprintf(lut_applied_b_key, sizeof lut_applied_b_key, "%s", b_key);
    lut_applied_is_blend = 1;
    lut_applied_r = r;
    lut_applied_pct = s;
}

void note_lut_cleared(void) {
    lut_applied_key[0] = 0;
    lut_applied_b_key[0] = 0;
    lut_applied_is_blend = 0;
    lut_applied_r = 0;
    lut_applied_pct = 100;
}

void note_pw_applied(const char *key) {
    if (!key || !*key || !nx_key_valid(key)) return;
    snprintf(active_pw_key, sizeof active_pw_key, "%s", key);
}

void note_pw_cleared(void) {
    active_pw_key[0] = 0;
}

void refresh_active_pw(void) {
    FILE *f;
    char line[96];
    if (!pw_current_path || !*pw_current_path) return;
    if (!(f = fopen(pw_current_path, "r"))) return;
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && nx_key_valid(line))
            snprintf(active_pw_key, sizeof active_pw_key, "%s", line);
        else
            active_pw_key[0] = 0;
    } else {
        active_pw_key[0] = 0;
    }
    fclose(f);
}

void refresh_active_lut(void) {
    FILE *f;
    char line[160];
    active_lut_raw[0] = 0;
    active_lut_disp[0] = 0;
    active_lut_key[0] = 0;
    active_lut_pct = 0;
    active_lut_is_blend = 0;
    active_blend_b[0] = 0;
    active_blend_r = 0;
    active_blend_s = 0;
    if (!lut_current_path || !*lut_current_path) return;
    if (!(f = fopen(lut_current_path, "r"))) return;
    lut_current_seen = 1;
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) {
            snprintf(active_lut_raw, sizeof active_lut_raw, "%s", line);
            if (!strncmp(line, "strength:", 9)) {
                const char *at = strchr(line + 9, '@');
                if (at && at > line + 9) {
                    size_t kl = (size_t)(at - (line + 9));
                    if (kl >= sizeof active_lut_key) kl = sizeof active_lut_key - 1;
                    memcpy(active_lut_key, line + 9, kl);
                    active_lut_key[kl] = 0;
                    active_lut_pct = atoi(at + 1);
                    if (active_lut_pct < 0) active_lut_pct = 0;
                    if (active_lut_pct > 100) active_lut_pct = 100;
                    snprintf(active_lut_disp, sizeof active_lut_disp, "%s (%d%%)",
                             active_lut_key, active_lut_pct);
                } else {
                    snprintf(active_lut_disp, sizeof active_lut_disp, "%s", line + 9);
                }
            } else if (!strncmp(line, "blend:", 6)) {
                const char *plus = strchr(line + 6, '+');
                const char *sp = plus ? strchr(plus + 1, ' ') : NULL;
                const char *rp = sp ? strstr(sp, "r=") : NULL;
                const char *sp2 = sp ? strstr(sp, "s=") : NULL;
                if (plus && sp && rp && sp2) {
                    size_t al = (size_t)(plus - (line + 6));
                    size_t bl = (size_t)(sp - (plus + 1));
                    if (al >= sizeof active_lut_key) al = sizeof active_lut_key - 1;
                    if (bl >= sizeof active_blend_b) bl = sizeof active_blend_b - 1;
                    memcpy(active_lut_key, line + 6, al);
                    active_lut_key[al] = 0;
                    memcpy(active_blend_b, plus + 1, bl);
                    active_blend_b[bl] = 0;
                    active_blend_r = atoi(rp + 2);
                    active_blend_s = atoi(sp2 + 2);
                    if (active_blend_r < 0) active_blend_r = 0;
                    if (active_blend_r > 100) active_blend_r = 100;
                    if (active_blend_s < 0) active_blend_s = 0;
                    if (active_blend_s > 100) active_blend_s = 100;
                    active_lut_is_blend = 1;
                    active_lut_pct = active_blend_s;
                    snprintf(active_lut_disp, sizeof active_lut_disp, "混合 %s+%s (%d%%)",
                             active_lut_key, active_blend_b, active_blend_s);
                } else {
                    snprintf(active_lut_disp, sizeof active_lut_disp, "%s", line + 6);
                }
            } else if (!strncmp(line, "mix:", 4)) {
                const char *plus = strchr(line + 4, '+');
                const char *at = plus ? strchr(plus + 1, '@') : NULL;
                if (plus && at && plus > line + 4 && at > plus + 1) {
                    size_t al = (size_t)(plus - (line + 4));
                    size_t bl = (size_t)(at - (plus + 1));
                    if (al >= sizeof active_lut_key) al = sizeof active_lut_key - 1;
                    if (bl >= sizeof active_blend_b) bl = sizeof active_blend_b - 1;
                    memcpy(active_lut_key, line + 4, al);
                    active_lut_key[al] = 0;
                    memcpy(active_blend_b, plus + 1, bl);
                    active_blend_b[bl] = 0;
                    active_blend_r = atoi(at + 1);
                    if (active_blend_r < 0) active_blend_r = 0;
                    if (active_blend_r > 100) active_blend_r = 100;
                    active_blend_s = 100;
                    active_lut_is_blend = 1;
                    active_lut_pct = 100;
                    snprintf(active_lut_disp, sizeof active_lut_disp, "混合 %s+%s (100%%)",
                             active_lut_key, active_blend_b);
                } else {
                    snprintf(active_lut_disp, sizeof active_lut_disp, "混合 %s", line + 4);
                    active_lut_pct = 100;
                }
            } else {
                snprintf(active_lut_key, sizeof active_lut_key, "%s", line);
                active_lut_pct = 100;
                snprintf(active_lut_disp, sizeof active_lut_disp, "%s (100%%)", active_lut_key);
            }
        }
    }
    fclose(f);
}

void toggle_compare(void) {
    if (!lut_mode || queue.close_requested || busy_guard()) return;
    if (!compare_active) {
        refresh_active_lut();
        if (active_lut_is_blend && active_lut_key[0] && active_blend_b[0]) {
            compare_is_blend = 1;
            snprintf(compare_key, sizeof compare_key, "%s", active_lut_key);
            snprintf(compare_b_key, sizeof compare_b_key, "%s", active_blend_b);
            compare_r = active_blend_r;
            compare_s = active_blend_s;
            compare_strength = active_blend_s;
        } else if (active_lut_key[0]) {
            compare_is_blend = 0;
            snprintf(compare_key, sizeof compare_key, "%s", active_lut_key);
            compare_strength = active_lut_pct;
        } else if (!lut_current_seen && lut_applied_is_blend && lut_applied_key[0] && lut_applied_b_key[0]) {
            compare_is_blend = 1;
            snprintf(compare_key, sizeof compare_key, "%s", lut_applied_key);
            snprintf(compare_b_key, sizeof compare_b_key, "%s", lut_applied_b_key);
            compare_r = lut_applied_r;
            compare_s = lut_applied_pct;
            compare_strength = lut_applied_pct;
        } else if (!lut_current_seen && lut_applied_key[0]) {
            compare_is_blend = 0;
            snprintf(compare_key, sizeof compare_key, "%s", lut_applied_key);
            compare_strength = lut_applied_pct;
        } else {
            message("当前已是原厂 · 先选一张 LUT 再对比");
            return;
        }
        layers[L_LUT].q.desired = -1;
        if (start_child(13, -1, NULL)) message("正在切临时对比…");
        else message("原厂对比启动失败");
    } else {
        int n = 0;
        engine_argv[n++] = "sh";
        engine_argv[n++] = layers[L_LUT].eng;
        if (compare_is_blend) {
            snprintf(exec_arg1, sizeof exec_arg1, "%s", compare_key);
            snprintf(exec_arg2, sizeof exec_arg2, "%d", compare_r);
            snprintf(exec_arg3, sizeof exec_arg3, "%s", compare_b_key);
            snprintf(exec_arg4, sizeof exec_arg4, "%d", compare_s);
            engine_argv[n++] = "blend";
            engine_argv[n++] = exec_arg1;
            engine_argv[n++] = exec_arg2;
            engine_argv[n++] = exec_arg3;
            engine_argv[n++] = exec_arg4;
        } else if (compare_strength < 100) {
            snprintf(exec_arg1, sizeof exec_arg1, "%s", compare_key);
            snprintf(exec_arg2, sizeof exec_arg2, "%d", compare_strength);
            engine_argv[n++] = "strength";
            engine_argv[n++] = exec_arg1;
            engine_argv[n++] = exec_arg2;
        } else {
            snprintf(exec_arg1, sizeof exec_arg1, "%s", compare_key);
            engine_argv[n++] = "apply";
            engine_argv[n++] = exec_arg1;
        }
        engine_argv[n] = NULL;
        if (start_child(14, -1, NULL)) message("正在返回 LUT 效果…");
        else message("恢复 LUT 启动失败");
    }
}

static void preset_zero_slot(struct nx_preset *p) {
    p->name[0] = 0;
    strcpy(p->lut_key, "-");
    p->lut_strength = 100;
    strcpy(p->pw_key, "-");
    p->lut_is_blend = 0;
    strcpy(p->lut_b_key, "-");
    p->lut_ratio = 0;
}

int preset_filled(int i) {
    if (i < 0 || i >= NXUI_MAX_PRESETS) return 0;
    return (presets[i].lut_key[0] && strcmp(presets[i].lut_key, "-") != 0) ||
           (presets[i].pw_key[0] && strcmp(presets[i].pw_key, "-") != 0);
}

void presets_init_empty(void) {
    int i;
    for (i = 0; i < NXUI_MAX_PRESETS; i++) preset_zero_slot(&presets[i]);
}

void presets_load(void) {
    FILE *f;
    char line[320];
    int idx = 0;
    presets_init_empty();
    if (!presets_path || !*presets_path) return;
    if (!(f = fopen(presets_path, "r"))) return;
    while (idx < NXUI_MAX_PRESETS && fgets(line, sizeof line, f)) {
        char *p1, *p2, *p3, *p4, *p5;
        int st;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        p1 = strchr(line, '|'); if (!p1) { idx++; continue; }
        *p1++ = 0;
        p2 = strchr(p1, '|');   if (!p2) { idx++; continue; }
        *p2++ = 0;
        p3 = strchr(p2, '|');   if (!p3) { idx++; continue; }
        *p3++ = 0;
        p4 = strchr(p3, '|');
        p5 = NULL;
        if (p4) {
            *p4++ = 0;
            p5 = strchr(p4, '|');
            if (p5) *p5++ = 0;
        }
        st = atoi(p2);
        if (st < 0) st = 0;
        if (st > 100) st = 100;
        if (!strcmp(line, "-")) presets[idx].name[0] = 0;
        else snprintf(presets[idx].name, sizeof presets[idx].name, "%s", line);
        if (!strcmp(p1, "-") || nx_key_valid(p1))
            snprintf(presets[idx].lut_key, sizeof presets[idx].lut_key, "%s", p1);
        presets[idx].lut_strength = st;
        if (!strcmp(p3, "-") || nx_key_valid(p3))
            snprintf(presets[idx].pw_key, sizeof presets[idx].pw_key, "%s", p3);
        if (p4 && p5 && strcmp(p4, "-") != 0 && nx_key_valid(p4) &&
            strcmp(presets[idx].lut_key, "-") != 0) {
            int r = atoi(p5);
            if (r < 0) r = 0;
            if (r > 100) r = 100;
            presets[idx].lut_is_blend = 1;
            snprintf(presets[idx].lut_b_key, sizeof presets[idx].lut_b_key, "%s", p4);
            presets[idx].lut_ratio = r;
        }
        idx++;
    }
    fclose(f);
}

static int presets_write_file(const struct nx_preset *arr) {
    char tmp[320], dir[300];
    const char *slash;
    FILE *f;
    int i;
    if (!presets_path || !*presets_path) return 0;
    slash = strrchr(presets_path, '/');
    if (slash && (size_t)(slash - presets_path) < sizeof dir) {
        size_t dl = (size_t)(slash - presets_path);
        if (dl > 0) {
            memcpy(dir, presets_path, dl);
            dir[dl] = 0;
            mkdir(dir, 0755);
        }
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", presets_path);
    if (!(f = fopen(tmp, "w"))) return 0;
    for (i = 0; i < NXUI_MAX_PRESETS; i++) {
        const struct nx_preset *p = &arr[i];
        if (p->lut_is_blend && p->lut_b_key[0] && strcmp(p->lut_b_key, "-") != 0 &&
            p->lut_key[0] && strcmp(p->lut_key, "-") != 0) {
            fprintf(f, "%s|%s|%d|%s|%s|%d\n",
                    p->name[0] ? p->name : "-",
                    p->lut_key,
                    p->lut_strength,
                    p->pw_key[0] ? p->pw_key : "-",
                    p->lut_b_key,
                    p->lut_ratio);
        } else {
            fprintf(f, "%s|%s|%d|%s\n",
                    p->name[0] ? p->name : "-",
                    p->lut_key[0] ? p->lut_key : "-",
                    p->lut_strength,
                    p->pw_key[0] ? p->pw_key : "-");
        }
    }
    if (fclose(f) != 0) { unlink(tmp); return 0; }
    /* exFAT 安全替换：先删目标再 rename，避免覆盖式 rename 遗留悬空目录项 */
    unlink(presets_path);
    if (rename(tmp, presets_path) != 0) { unlink(tmp); return 0; }
    return 1;
}

int presets_save(void) {
    return presets_write_file(presets);
}

static int presets_commit_slot(int slot, const struct nx_preset *cand) {
    struct nx_preset next[NXUI_MAX_PRESETS];
    if (slot < 0 || slot >= NXUI_MAX_PRESETS) return 0;
    memcpy(next, presets, sizeof next);
    next[slot] = *cand;
    if (!presets_write_file(next)) return 0;
    presets[slot] = *cand;
    return 1;
}

void preset_save_current(int slot) {
    struct nx_preset cand;
    int has_lut = 0, has_pw = 0;
    if (slot < 0 || slot >= NXUI_MAX_PRESETS) return;
    if (compare_active) {
        message("临时对比中 · 请先点「返回效果」再保存");
        return;
    }
    if (preset_filled(slot) && confirm_preset_op != 1) {
        confirm_preset_op = 1;
        confirm_preset_at = now_ms();
        snprintf(status, sizeof status, "覆盖预设槽 %d？再点一次确认", slot + 1);
        dirty = 1;
        return;
    }
    confirm_preset_op = 0;

    /* 以机身实际生效状态为唯一真值，绝不拿列表中仅高亮但未应用的项充数。 */
    refresh_active_lut();
    refresh_active_pw();
    preset_zero_slot(&cand);

    if (active_lut_raw[0]) {
        if (active_lut_is_blend && nx_key_valid(active_lut_key) && nx_key_valid(active_blend_b)) {
            snprintf(cand.lut_key, sizeof cand.lut_key, "%s", active_lut_key);
            snprintf(cand.lut_b_key, sizeof cand.lut_b_key, "%s", active_blend_b);
            cand.lut_is_blend = 1;
            cand.lut_ratio = active_blend_r;
            cand.lut_strength = active_blend_s;
            has_lut = 1;
        } else if (active_lut_key[0] && nx_key_valid(active_lut_key)) {
            snprintf(cand.lut_key, sizeof cand.lut_key, "%s", active_lut_key);
            cand.lut_strength = active_lut_pct;
            has_lut = 1;
        }
    } else if (!lut_current_seen && lut_applied_key[0]) {
        /* 仅在无 /tmp/nx/lut/current 桩文件（如主机轻量测试）且本会话确实应用过 LUT 时回退。 */
        if (lut_applied_is_blend && nx_key_valid(lut_applied_key) && nx_key_valid(lut_applied_b_key)) {
            snprintf(cand.lut_key, sizeof cand.lut_key, "%s", lut_applied_key);
            snprintf(cand.lut_b_key, sizeof cand.lut_b_key, "%s", lut_applied_b_key);
            cand.lut_is_blend = 1;
            cand.lut_ratio = lut_applied_r;
            cand.lut_strength = lut_applied_pct;
            has_lut = 1;
        } else if (nx_key_valid(lut_applied_key)) {
            snprintf(cand.lut_key, sizeof cand.lut_key, "%s", lut_applied_key);
            cand.lut_strength = lut_applied_pct;
            has_lut = 1;
        }
    }

    if (active_pw_key[0] && nx_key_valid(active_pw_key)) {
        snprintf(cand.pw_key, sizeof cand.pw_key, "%s", active_pw_key);
        has_pw = 1;
    }

    if (!has_lut && !has_pw) {
        message("机身暂无生效滤镜 · 请先应用 LUT 或 FilmLab 再保存");
        return;
    }

    if (has_lut && cand.lut_is_blend) {
        snprintf(cand.name, sizeof cand.name, "%s+%s", cand.lut_key, cand.lut_b_key);
    } else if (has_lut) {
        const char *lbl = label_for_key(L_LUT, cand.lut_key);
        snprintf(cand.name, sizeof cand.name, "%s", lbl ? lbl : cand.lut_key);
    } else {
        const char *lbl = label_for_key(L_PW, cand.pw_key);
        snprintf(cand.name, sizeof cand.name, "%s", lbl ? lbl : cand.pw_key);
    }

    if (presets_commit_slot(slot, &cand)) {
        if (cand.lut_is_blend) {
            fprintf(stderr, "PRESET_SAVE slot=%d lut=blend:%s+%s@r%d/s%d pw=%s\n",
                    slot + 1, cand.lut_key, cand.lut_b_key, cand.lut_ratio,
                    cand.lut_strength, cand.pw_key);
        } else {
            fprintf(stderr, "PRESET_SAVE slot=%d lut=%s@%d pw=%s\n",
                    slot + 1, cand.lut_key, cand.lut_strength, cand.pw_key);
        }
        snprintf(status, sizeof status, "已保存到预设槽 %d", slot + 1);
    } else {
        message("预设保存失败 · 请检查存储卡");
    }
    dirty = 1;
}

void preset_clear_slot(int slot) {
    struct nx_preset empty;
    if (slot < 0 || slot >= NXUI_MAX_PRESETS) return;
    if (!preset_filled(slot)) {
        snprintf(status, sizeof status, "预设槽 %d 已是空的", slot + 1);
        dirty = 1;
        return;
    }
    if (confirm_preset_op != 2) {
        confirm_preset_op = 2;
        confirm_preset_at = now_ms();
        snprintf(status, sizeof status, "清空预设槽 %d？再点一次确认", slot + 1);
        dirty = 1;
        return;
    }
    confirm_preset_op = 0;
    preset_zero_slot(&empty);
    if (presets_commit_slot(slot, &empty)) {
        fprintf(stderr, "PRESET_CLEAR slot=%d\n", slot + 1);
        snprintf(status, sizeof status, "已清空预设槽 %d", slot + 1);
    } else {
        message("预设保存失败 · 请检查存储卡");
    }
    dirty = 1;
}

void preset_apply(int slot) {
    int has_lut, has_blend, has_pw, n = 0, j;
    if (slot < 0 || slot >= NXUI_MAX_PRESETS || busy_guard()) return;
    has_lut = presets[slot].lut_key[0] &&
              strcmp(presets[slot].lut_key, "-") != 0 &&
              nx_key_valid(presets[slot].lut_key);
    has_blend = has_lut && presets[slot].lut_is_blend &&
                presets[slot].lut_b_key[0] &&
                strcmp(presets[slot].lut_b_key, "-") != 0 &&
                nx_key_valid(presets[slot].lut_b_key);
    has_pw  = presets[slot].pw_key[0] &&
              strcmp(presets[slot].pw_key, "-") != 0 &&
              nx_key_valid(presets[slot].pw_key);
    if (!has_lut && !has_pw) {
        message("空槽无法应用 · 先点「存为当前」");
        return;
    }
    confirm_preset_op = 0;
    compare_active = 0;
    layers[L_LUT].q.desired = -1;
    layers[L_PW].q.desired = -1;
    preset_apply_slot = slot;
    if (has_lut) {
        if (!lut_scope) {
            for (j = 0; j < layers[L_LUT].n; j++)
                if (!strcmp(layers[L_LUT].rec[j].key, presets[slot].lut_key)) {
                    layers[L_LUT].sel = j;
                    break;
                }
        }
        lut_strength = presets[slot].lut_strength;
        engine_argv[n++] = "sh";
        engine_argv[n++] = layers[L_LUT].eng;
        if (has_blend) {
            snprintf(exec_arg1, sizeof exec_arg1, "%s", presets[slot].lut_key);
            snprintf(exec_arg2, sizeof exec_arg2, "%d", presets[slot].lut_ratio);
            snprintf(exec_arg3, sizeof exec_arg3, "%s", presets[slot].lut_b_key);
            snprintf(exec_arg4, sizeof exec_arg4, "%d", presets[slot].lut_strength);
            engine_argv[n++] = "blend";
            engine_argv[n++] = exec_arg1;
            engine_argv[n++] = exec_arg2;
            engine_argv[n++] = exec_arg3;
            engine_argv[n++] = exec_arg4;
        } else if (presets[slot].lut_strength < 100) {
            /* 0% 强度也走 strength <key> 0（热切原厂基线，不走重型 off 拆登记表）。 */
            int st = presets[slot].lut_strength < 0 ? 0 : presets[slot].lut_strength;
            snprintf(exec_arg1, sizeof exec_arg1, "%s", presets[slot].lut_key);
            snprintf(exec_arg2, sizeof exec_arg2, "%d", st);
            engine_argv[n++] = "strength";
            engine_argv[n++] = exec_arg1;
            engine_argv[n++] = exec_arg2;
        } else {
            snprintf(exec_arg1, sizeof exec_arg1, "%s", presets[slot].lut_key);
            engine_argv[n++] = "apply";
            engine_argv[n++] = exec_arg1;
        }
        engine_argv[n] = NULL;
        preset_apply_stage = 1;
        if (start_child(15, -1, NULL)) {
            const char *disp = has_blend ? presets[slot].name : presets[slot].lut_key;
            if (has_pw) snprintf(status, sizeof status, "1/2 应用 LUT：%s…", disp);
            else snprintf(status, sizeof status, "正在应用预设 LUT：%s…", disp);
            dirty = 1;
        } else {
            preset_apply_stage = 0;
            message("预设 LUT 启动失败");
        }
    } else {
        for (j = 0; j < layers[L_PW].n; j++)
            if (!strcmp(layers[L_PW].rec[j].key, presets[slot].pw_key)) {
                layers[L_PW].sel = j;
                break;
            }
        snprintf(exec_arg1, sizeof exec_arg1, "%s", presets[slot].pw_key);
        engine_argv[0] = "sh";
        engine_argv[1] = layers[L_PW].eng;
        engine_argv[2] = "commit";
        engine_argv[3] = exec_arg1;
        engine_argv[4] = NULL;
        preset_apply_stage = 2;
        if (start_child(16, -1, NULL)) {
            snprintf(status, sizeof status, "正在应用预设 FilmLab：%s…", presets[slot].pw_key);
            dirty = 1;
        } else {
            preset_apply_stage = 0;
            message("预设 FilmLab 启动失败");
        }
    }
}
