/* LUT favorites & only-favorites filter state. */
#include "nxui_internal.h"

const char *lut_order_path = "/mnt/mmc/lut/state/order";
int lut_fav_only;
int lut_fav_idx[NXUI_MAX_RECIPES], lut_fav_count;

void sync_lut_favs(void) {
    int i, n = layers[L_LUT].n;
    lut_fav_count = 0;
    if (!lut_scope) {
        for (i = 0; i < n && lut_fav_count < NXUI_MAX_RECIPES; i++)
            if (layers[L_LUT].rec[i].value[0]) lut_fav_idx[lut_fav_count++] = i;
    }
    if (lut_fav_only && (lut_scope || lut_fav_count <= 0)) lut_fav_only = 0;
    if (lut_fav_only && lut_fav_count > 0) {
        int s = layers[L_LUT].sel;
        if (s < 0 || s >= n || !layers[L_LUT].rec[s].value[0])
            layers[L_LUT].sel = lut_fav_idx[0];
    }
}

void load_lut_favs(void) {
    FILE *f;
    char line[160];
    int i, n = layers[L_LUT].n;
    if (!lut_scope && lut_order_path && *lut_order_path && (f = fopen(lut_order_path, "r")) != NULL) {
        for (i = 0; i < n; i++) layers[L_LUT].rec[i].value[0] = 0;
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] != '*' || !line[1]) continue;
            for (i = 0; i < n; i++) {
                if (!strcmp(layers[L_LUT].rec[i].key, line + 1)) {
                    layers[L_LUT].rec[i].value[0] = 1;
                    break;
                }
            }
        }
        fclose(f);
    }
    sync_lut_favs();
}

int lut_vis_pos(int real_idx) {
    int i;
    for (i = 0; i < lut_fav_count; i++)
        if (lut_fav_idx[i] == real_idx) return i;
    return 0;
}

void lib_fav(int idx) {
    if (!lut_mode || lut_scope || idx < 0 || idx >= count || busy_guard()) return;
    confirm_del = 0;
    if (run_engine("fav", recipes[idx].key, NULL, NULL, 1))
        message(recipes[idx].value[0] ? "正在取消收藏…" : "正在收藏…");
}

void toggle_fav_filter(void) {
    if (!lut_mode) return;
    if (lut_scope) { message("V-Log 模式不支持收藏筛选"); return; }
    if (!lut_fav_only) {
        if (lut_fav_count <= 0) { message("暂无收藏 · 按播放键进编辑标星"); return; }
        lut_fav_only = 1;
        if (selected < 0 || selected >= count || !recipes[selected].value[0])
            selected = lut_fav_idx[0];
        fprintf(stderr, "FAV_FILTER on count=%d\n", lut_fav_count);
        snprintf(status, sizeof status, "仅看收藏（共 %d 项）", lut_fav_count);
    } else {
        lut_fav_only = 0;
        fprintf(stderr, "FAV_FILTER off count=%d\n", count);
        message("已显示全部 LUT");
    }
    dirty = 1;
}
