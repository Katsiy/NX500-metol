#!/bin/sh
#=====================================================================
# filmlab-apply.sh  —  FilmLab SD 卡配方引擎 v2（2026-10-10：全 7 维 id + apply --fast 提速）
# 2026-10-17: apply/preview/commit without a slot now follow the current PW
# field, including built-in fields. A2's forced CUSTOM1 selection is restored
# after each send; first-use parameter backups live in filmlab/slot-backups/.
#---------------------------------------------------------------------
# 设计前提（2026-10-04 实机定案）：
#   · 配方库在 SD 卡（/mnt/mmc/filmlab/recipes.json），数量不限
#   · prefman只有 4 个 CUSTOM 槽（CUSTOM_1/2/3/4 = slot 9/10/11/12）
#     → 槽位不是配方，而是"当前选中项"
#   · prefman set 不需 save 即实时生效（已实机验证）
#   · prefman load -a 0 会【覆盖】刚 set 的值，绝对不要用
#   · setusr 20 <enum> 切风格，零延迟
#
# 用法：
#   sh filmlab-apply.sh list                    列出 SD 卡全部配方
#   sh filmlab-apply.sh show   <recipe>         打印配方内容
#   sh filmlab-apply.sh apply  <recipe> [slot]  写槽 + 切风格（实时生效）
#   sh filmlab-apply.sh quick  <recipe>         只切风格（槽已预写时用，零写入）
#   sh filmlab-apply.sh dump   [slot]           读回槽位当前值
#   sh filmlab-apply.sh preset                 把 preset 段写进 3 个可见槽
#   sh filmlab-apply.sh slots                  列出槽位占用
#   sh filmlab-apply.sh mkgui                  ★ 从 SD 卡配方库生成 mod_gui 菜单页
#   sh filmlab-apply.sh neutral                面板「还原」：直推中性值（不写槽、不落盘）
#=====================================================================
# ★ mod_gui 集成（2026-10-04 定案）
#   mod_gui 菜单格式 = 纯文本 `button|标签|命令`，`@` 前缀开子菜单，
#   末两行固定「返回|@<上级>」和「取消|<gui_exit.sh>」，2 列网格上限约 24 个按钮。
#   ★★ 因此"配方数不限"必须靠动态生成菜单才成立 —— 手写菜单就是死的。
#   mkgui 读 SD 卡 recipes.json 的 label，按钮上限 22（给返回/取消留位）。
#   在 EV_EV.sh（mod_gui 入口）里先跑 mkgui 再起 mod_gui → 菜单与 SD 卡永远同步。
#=====================================================================

D=/opt/usr/nx-ks
DATA=${NXWA_DATA_ROOT:-/opt/usr/nxwa-data}
BB=$D/busybox
if [ -r "$D/storage-config.sh" ]; then
  . "$D/storage-config.sh" || exit 1
elif [ -e "$DATA/storage.conf" ] || [ -L "$DATA/storage.conf" ]; then
  echo 'REJECT: storage config reader missing' >&2; exit 1
fi
# ★ 2026-11-13 统一存储层：易失状态（cur.idx / page.idx / 配方表 / 日志）改走 tmpfs。
#   $LAB 仍然是 SD —— 但只剩 recipes.json 和 filmlab.conf 这两个真正要跨开机的东西。
# 注意：`. file` 读不到时 POSIX 非交互 shell 会直接退出，所以先判可读再 source
if [ -r /opt/usr/nx-ks/nxstore.sh ]; then . /opt/usr/nx-ks/nxstore.sh; fi
# 兜底：nxstore 没装上时退化成 /tmp，至少不写卡（宁可缓存失效，也不打坏 exFAT）
command -v nx_ram >/dev/null 2>&1 || nx_ram() { _d=/tmp/nx/${1:-state}; mkdir -p "$_d" 2>/dev/null; echo "$_d"; }
command -v nx_log >/dev/null 2>&1 || nx_log() { mkdir -p /tmp/nx/log 2>/dev/null; echo "$*" >> /tmp/nx/log/main.log 2>/dev/null; }
command -v nx_swap >/dev/null 2>&1 || nx_swap() {
    [ -f "$1" ] || return 1
    # exFAT 不覆盖式 rename：旧目录项会留在原地（2026-11-14 机上实测，每次 +1）
    rm -f "$2" 2>/dev/null
    mv -f "$1" "$2" 2>/dev/null
}
if [ -n "${FILMLAB_LAB:-}" ]; then
  LAB=$FILMLAB_LAB
elif [ "${FILMLAB_STORAGE:-}" = auto ]; then
  LAB=$(NXWA_FILMLAB_ROOT=/opt/usr/nx-ks sh /opt/usr/nx-ks/filmlab-select.sh) || exit 1
elif [ "${FILMLAB_STORAGE:-}" = internal ]; then
  NXWA_FILMLAB_ROOT="$D" sh "$D/filmlab-internal-init.sh" >/dev/null || exit 1
  LAB=$DATA/filmlab
elif [ -n "${FILMLAB_STORAGE:-}" ] && [ "$FILMLAB_STORAGE" != sd ]; then
  echo 'REJECT: invalid FILMLAB_STORAGE' >&2; exit 1
else
  LAB=/mnt/mmc/filmlab
fi
# Keep the UI and engine on the same explicitly selected library. Paths with
# whitespace are not supported by the existing recipe parser and launcher.
case "$LAB" in
  /*) case "$LAB" in *[!a-zA-Z0-9_./-]*) echo 'REJECT: invalid FILMLAB_LAB' >&2; exit 1 ;; esac ;;
  *) echo 'REJECT: FILMLAB_LAB must be absolute' >&2; exit 1 ;;
esac
RECIPE=$LAB/recipes.json
LOG=$LAB/last.log
if [ -f "$RECIPE.nx-prev" ] && command -v nx_recover >/dev/null 2>&1; then
  nx_recover "$RECIPE" || { echo "REJECT: cannot recover recipes.json"; exit 1; }
fi

# ---- 外置设置数据（filmlab.conf；2026-10-09）----
#   「校准结果 / 开关 / 通道参数」等【数据】放这里 ⇒ 改数据不改脚本。
#   管理工具（PC 侧）：python test_server/filmlab/flab.py conf --set K=V …  + deploy --conf
#   格式：KEY=VALUE 每行一条（纯键值解析，不作为 shell 脚本执行，防 SD 卡注入并兼容 CRLF）。
#   优先级：conf（持久配置）> 环境变量 > 脚本默认；下方 ${VAR:-默认} 不覆盖已设值。
#   ★ 逃生门：临时调试想用 env 覆盖时，前缀 FILMLAB_NO_CONF=1 跳过 conf。
if [ -z "${FILMLAB_NO_CONF:-}" ] && [ -f "$LAB/filmlab.conf" ] && [ ! -L "$LAB/filmlab.conf" ]; then
  _fl_cr=$(printf '\r')
  while IFS= read -r _fl_line || [ -n "$_fl_line" ]; do
    _fl_line=${_fl_line%"$_fl_cr"}
    case "$_fl_line" in
      ''|'#'*) continue ;;
      *=*)
        _fl_k=${_fl_line%%=*}
        _fl_v=${_fl_line#*=}
        case "$_fl_v" in \"*\") _fl_v=${_fl_v#\"}; _fl_v=${_fl_v%\"} ;; \'*\') _fl_v=${_fl_v#\'}; _fl_v=${_fl_v%\'} ;; esac
        case "$_fl_v" in *[!a-zA-Z0-9_./:-]*) continue ;; esac
        case "$_fl_k" in
          FILMLAB_MODE) FILMLAB_MODE=$_fl_v ;;
          FILMLAB_SAVE) FILMLAB_SAVE=$_fl_v ;;
          FILMLAB_MID) FILMLAB_MID=$_fl_v ;;
          FILMLAB_PW) FILMLAB_PW=$_fl_v ;;
          FILMLAB_PWSLEEP) FILMLAB_PWSLEEP=$_fl_v ;;
          FILMLAB_WB_APP) FILMLAB_WB_APP=$_fl_v ;;
          FILMLAB_ENC_RGB) FILMLAB_ENC_RGB=$_fl_v ;;
          PWSEND) PWSEND=$_fl_v ;;
          PWFAST) PWFAST=$_fl_v ;;
          PWID_R) PWID_R=$_fl_v ;;
          PWID_G) PWID_G=$_fl_v ;;
          PWID_B) PWID_B=$_fl_v ;;
          PWID_H) PWID_H=$_fl_v ;;
          PWID_S) PWID_S=$_fl_v ;;
          PWID_P) PWID_P=$_fl_v ;;
          PWID_C) PWID_C=$_fl_v ;;
        esac
        ;;
    esac
  done < "$LAB/filmlab.conf"
  unset _fl_line _fl_k _fl_v _fl_cr
fi

# ---- prefman 布局（★ 来自 prefman info 0 的官方命名表，4/4 对齐已验证）----
PW_BASE=41964          # 0xa3ec = APPPREF_EFFECT_STANDARD_R_COLOR
PSTEP=52               # 参数步进（R=0 G=1 B=2 HUE=3 SAT=4 SHARP=5 CON=6）
SSTEP=4                # 风格步进

# ---- WB (★全部来自 prefman info 0 官方命名表，勿凭记忆写) ----
WB_TYPE=41872         # 0x0a390  APPPREF_WB_TYPE
WB_K=41876            # 0x0a394  APPPREF_WB_K_VALUE (Kelvin)
WB_CUSTOM_BA=41916    # 0x0a3bc  APPPREF_WB_CUSTOM_DETAIL_BA_XY (tint 打包)
WB_MANUAL_BA=41920    # 0x0a3c0  APPPREF_WB_K_DETAIL_BA_XY  (K 模式的 tint)
CWB_R=41924           # 0x0a3c4  APPPREF_CWB_RED
CWB_G=41928           # 0x0a3c8  APPPREF_CWB_GREEN
CWB_B=41932           # 0x0a3cc  APPPREF_CWB_BLUE

# ---- WB_TYPE 枚举（setusr 6 实机扫出的真值表，14:58 定案）----
#  0=WB_AUTO          1=WB_AUTO_TUNGSTEN  2=WB_DAYLIGHT  3=WB_CLOUDY
#  4=WB_FLUORESCENTW  8=WB_FLASH          9=WB_CUSTOM
# 10=WB_MANUAL   ← ★ K 值只在这个模式下生效
# 11+ 被拒 (not set -1)
WB_MANUAL=10
TINT_NEUTRAL_A=7
TINT_NEUTRAL_B=7

# ---- slot <-> enum 映射（★ 实机特征色验证 + 命名表双重确认）----
# UI 显示:setusr enum : prefman slot : DATA ID
#   自定义1     9        9        0x140009
#   自定义2     10       10       0x14000a
#   自定义3     12       11       0x14000c   ← enum 与 slot 错位 1！
#   (隐藏)      —        12       —          ← CUSTOM_4 在 prefman 里存在但 UI 不显示
#   enum 11 (0x14000b) 被拒 "not set -1"，是空洞

set_r() { prefman set 0 "$(printf 0x%05x $((PW_BASE + $1 * PSTEP + $2 * SSTEP)))" l "$3" >/dev/null 2>&1; }
get_r() { prefman get 0 "$(printf 0x%05x $((PW_BASE + $1 * PSTEP + $2 * SSTEP)))" l 2>/dev/null \
          | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p'; }
# ★ 原子写入白平衡：TYPE + K + tint 三项一起，中间不留半成品状态
# 用法: set_wb <K> <tint_a> <tint_b> [manual|auto|keep]
#   manual(默认) → 切WB_MANUAL，K 生效
#   auto         → 切 WB_AUTO，K 被忽略（相机自动）
#   keep         → 不动 WB_TYPE，只写 K 与 tint
# ★ 顺序关键：先切模式（决定 K 是否被采用），再写 K，最后写 tint。
#   顺序反了会出现"模式已是manual 但 K 还是旧值"的窗口。
# ---- ★ [同构 批次2] WB 模式写入：双路可切换（默认原路；FILMLAB_WB_APP=1 走 App 命令）----
#   依据 docs/current/SHELL_TO_APP_ISOMORPHISM_2026-10-12.md §4 批次 2
#   App 侧: `st app nx capture wb <name>` → cmd_set_white_balance → cmd_set_menu_option(0xd3, enum)
#     App 名 → enum: (无参)=0  auto-tungsten=1  tungsten=2  day=3  cloud=4
#                    fluorescent-w=5  fluorescent-n=6  fluorescent-d=7  flash=8  custom=9
#   ★ 与本地 WB_TYPE 真值表（0/1/2/3/4/8/9/10）存在 ±1 错位疑点
#     ⇒ 默认【仍走原路】，上机跑 test_server/dicam/wb_compare.sh 对照读回值后再决定是否切默认。
wb_set_mode() {     # $1 = manual | auto
    if [ "${FILMLAB_WB_APP:-0}" = "1" ]; then
        case "$1" in
            manual) st app nx capture wb custom >/dev/null 2>&1 && return 0 ;;
            auto)   st app nx capture wb        >/dev/null 2>&1 && return 0 ;;
        esac
    fi
    case "$1" in
        manual) st cap capdtm setusr 6 0x06000a >/dev/null 2>&1 ;;
        auto)   st cap capdtm setusr 6 0x060000 >/dev/null 2>&1 ;;
    esac
}

set_wb() {
  K=$1; A=$2; B=$3; MODE=${4:-manual}
  case $MODE in
    manual) prefman set 0 "$(printf 0x%05x $WB_TYPE)" l "$WB_MANUAL" >/dev/null 2>&1
            wb_set_mode manual ;;
    auto)   wb_set_mode auto ;;
    keep)   ;;
  esac
  [ -n "$K" ] && [ "$K" != "0" ] && prefman set 0 "$(printf 0x%05x $WB_K)" l "$K" >/dev/null 2>&1
  BA=$(( (A << 16) | B ))
  prefman set 0 "$(printf 0x%05x $WB_MANUAL_BA)" l "$BA" >/dev/null 2>&1
  prefman set 0 "$(printf 0x%05x $WB_CUSTOM_BA)" l "$BA" >/dev/null 2>&1
}
get_wb()      { prefman get 0 "$(printf 0x%05x $WB_K)" l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p'; }
get_wb_type() { prefman get 0 "$(printf 0x%05x $WB_TYPE)" l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p'; }
get_tint_at() { V=$(prefman get 0 "$(printf 0x%05x "$1")" l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p');
                echo "A=$(( (V >> 16) & 0xffff )) B=$(( V & 0xffff ))"; }
get_tint()    { get_tint_at "$WB_MANUAL_BA"; }

# =====================================================================
# ★★★ PW「画面生效」—— 上机实测定论（2026-10-08 夜，NX500 v1.12）
# ---------------------------------------------------------------------
# 三条独立通道，缺第 ③ 条画面就不会变；而 ③ **`st` 命令面够不到**：
#
#   ① 存储  prefman set 0 0xa3ec…        ⇒ 只改 Linux 侧偏好存储（槽位 RAM 副本）
#   ② 选择  setusr 20 0x14000N          ⇒ 只改 eIQ_ID_EFFECT_MODE（"选哪个风格"）
#   ③ 参数  PW 引擎手里的 7 维副本        ⇒ ★ 只有它能改变画面
#                                        只有 di-camera-app 的"画面向导确认"会推它
#
# ★ 实测证据（2026-10-08，客观判据 = `st cap capdtm varlist` 的 PW 变量）：
#   apply trix400 后：prefman slot9 = 100/100/100 10/0/13/12（读回确认已写）
#                     但 ISP 的 VARIABLE_PWCOLOR_R/G/B 与 PWSATURATION **纹丝不动**
#                     （仍是上一套 88/112/125 / SAT偏移5）
#   加 prefman save 0 + sync 后：仍不动。
#   ⇒ 结论：① ② save 全都不搬参数；③ 只能由 app 的 PW 菜单确认触发。
#   ⇒ setvar 这条路也不通：varlist 显示下标 ≠ setvar/getvar 的 id（id 运行时注册），
#     而历史记录里"盲扫 id"直接写死过 p7 capture 服务 ⇒ 【本项目禁止再试】。
#
# ★ 与 3D LUT 同源：app 推参数走的是【属性总线】
#     CAttributeHandler::setPWColor/Saturation/Sharpness/Contrast
#       → set_attribute(0x10e/0x110/0x111/0x112, &v, 4)
#   该总线不在 `st cap` 里（capdtm 只有 setusr/getusr/setvar/getvar/usrlist/varlist 六个子命令）。
#
# ⇒ 本引擎的立场（诚实版，2026-10-09 更新）：
#   · ① 写槽 + prefman save（持久化；★ 不 save 则重启回退，实测过）
#   · ② 借道切到目标槽（保证"选择"真的发生，虽然它不搬参数）
#   · ③ **已打通（10-10 全 7 维 id 已解）**：属性总线传输层全解
#        （docs/current/ATTR_BUS_MCB_2026-10-09.md + PW_ID_MAP_FULL_2026-10-10.md；
#         A2 通道见 docs/current/A2_PATCH_DESIGN_2026-10-14.md + A2_READBACK_VERDICT_2026-10-15.md）：
#        set_var(id) == SetVariableDataMCB(id,&v,4) → MCB → p7 → ISP。
#        工具 `pwsend.arm`（白名单 [0x100,0x13e]）。
#        ★ 10-15 A2 通道（档位池直写，功能验证 PASS）：全 7 维一键 = seq 0x134..0x13A（原始值）
#          + 0x13B 触发 → p7 写槽 0xdc..0xe2 → 全 8 项下发 ISP。**当前全维通路**。
#        ★ 旧记录（A1/三维时代，保留备查）：可外部直推 = SAT/SHARP/CON（0x110-0x112 经归一化）；
#          R/G/B/HUE（0x130-0x133）曾无外部通路（归一化器域界）——A2 前需改 p7 或走画面向导。
#        ⇒ 置 FILMLAB_PW=1 即得【全 7 维一键】：点配方 → 七维直进 ISP → 画面立即变。
#        ★ 官方画面向导仍是保底链路（重选一遍即恢复）。
#   · check 判据（只读）永远保留：ISP 手上的 7 维 vs prefman 槽位，一眼看出进没进。
# =====================================================================

FILMLAB_MODE=${FILMLAB_MODE:-0}     # 1 = 保留旧的「切模式」触发（默认关）
FILMLAB_SAVE=${FILMLAB_SAVE:-1}     # 1 = apply 后 prefman save（默认开；否则重启回退）
FILMLAB_MID=${FILMLAB_MID:-custom}  # custom(默认)=借道另一个自定义槽 | standard=旧行为

# ---- ③ PW 直推（2026-10-09 新增；校准前默认关）----
PWSEND=${PWSEND:-/opt/usr/nx-ks/pwsend.arm}
# ★ 2026-11-22 新增：同一件事的快速实现（4KB -nostdlib，8 条无间隔，实测 68ms）。
#   pwsend 一次 seq 实测 400ms，其中 242ms 是纯等待（7×20ms 条间 + 100ms 收尾），
#   另有 ~60ms 是 820KB(-O0) 二进制的加载。pwfast 缺失时 pw_direct 自动回退 pwsend。
PWFAST=${PWFAST:-/opt/usr/nx-ks/pwfast.arm}
FILMLAB_PW=${FILMLAB_PW:-0}         # 1 = apply 后自动直推（★ 10-15 A2 通道后无需 pwcalib 校准）
# ★ 10-15 A2 通道（当前生效路径）：pw_direct 固定发 0x134..0x13B（原始值 + 触发），
#   不再使用下方 PWID_*/编码（保留兼容：旧 conf 里的 PWID_* 将被忽略）。
# ★ 旧 id 表（10-10 上机定案，保留备查，PW_ID_MAP_FULL_2026-10-10.md §6）：
#   S/P/C 三维 = 外部 id 0x110/0x111/0x112（经 p7 归一化 → 内部 SAT/SHARP/CON）【已实测】。
#   R/G/B/HUE = 内部 id 0x130-0x133 曾无外部 MCB 通路（A2 前；归一化器域界）。
PWID_R=${PWID_R:-}        # 旧路遗留（A2 后不参与）
PWID_G=${PWID_G:-}        # 旧路遗留
PWID_B=${PWID_B:-}        # 旧路遗留
PWID_H=${PWID_H:-}        # 旧路遗留
PWID_S=${PWID_S:-0x110}   # 旧路遗留（PWSATURATION）
PWID_P=${PWID_P:-0x111}   # 旧路遗留（PWSHARPNESS）
PWID_C=${PWID_C:-0x112}   # 旧路遗留（PWCONTRAST）
# 旧编码开关（A1 时代；A2 后不参与发送）
FILMLAB_ENC_RGB=${FILMLAB_ENC_RGB:-color}

# ---- userdata(20) 读写（★ getusr/setusr 只认【十进制索引或名字】）----
getusr20() {
  PW_READOUT=$(st cap capdtm getusr 20 2>/dev/null) || return 1
  case "$PW_READOUT" in
    *"UserData is "*"(0x"*")"*)
      PW_READOUT=${PW_READOUT#*UserData is }
      PW_READOUT=${PW_READOUT#*(}
      printf '%s\n' "${PW_READOUT%%)*}"
      ;;
    *) return 1 ;;
  esac
}
setusr20() { st cap capdtm setusr 20 "$1" >/dev/null 2>&1; }

# ---- ② 选择通道：确保 PW 真的切到目标槽（同值 = 空操作 ⇒ 要借道）----
#★ 为什么需要这个函数（★ 一个真实的逻辑 bug）
#   旧 apply 的收尾动作是 `setusr 20 $NEED`「写完再切一次，让 ISP 重读」。
#   但 FilmLab 固定写 slot 9 → enum 恒为 9 → 连按两次同一个 enum。
#   ★ 第二次 setusr 写入的是【与当前完全相同的值】= 空操作 ⇒ 什么都不会发生。
#   修法：制造一次【真实变化】（借道一个不同的值再切回来）。
# ★ 2026-10-08 调整借道值优先级：先另一个【自定义槽】，再 STANDARD。
#   理由：厂商 9 风格的曲线硬编码在 ISP 常量里，切到厂商风格可能走与自定义槽
#   不同的分支；自定义槽之间切换必然走「读槽位数据」的分支。
#   FILMLAB_MID=standard 可退回旧行为（借道 STANDARD=0x140000）。
_NEED_PW=0
# "本次会话已确认运行时档位在 CUSTOM1"的标记（见 pw_preenter_custom1 注释）。
# 定义必须放在 pw_force_reload 之前 —— 那里要在切档后作废它。
PREENTER_STAMP=${NX_RAM:-/tmp/nx}/filmlab/preentered
# pw_force_reload <目标 enum> [已知当前 enum]
#   第 2 参可省一次 getusr（1.3s）：A2 提交位发送成功后，运行时档位必然是
#   field 10 ⇒ 调用方已知当前值，不必再读一遍。读回自证仍然保留。
pw_force_reload() {
  TGT=$1
  if [ -n "${2:-}" ]; then CUR="$2"; else CUR=$(getusr20); fi
  if [ "$CUR" = "$TGT" ]; then
    # ★ 快路径（2026-10-10）：目标已达成 —— 不借道、不 sleep。
    #   依据：① "切换触发 p7 重读槽"已证伪（切换从不搬参数）；② 直推模式下画面靠
    #   直推即时可见；③ 当前档=9（自定义1）是 apply 的常态 ⇒ apply 常路径 0 次切换。
    #   "借道"只是旧假设的心理安慰，删除无损（重启恢复看的是"当前档=slot"这一事实）。
    RELOAD="already"
    return 0
  fi
  setusr20 "$TGT"
  # 档位已经变了：之前"确认在 CUSTOM1"的标记作废，下次预览必须重新确认
  rm -f "$PREENTER_STAMP" 2>/dev/null
  if [ "${UI_REQUEST:-0}" = 1 ]; then
    # setusr 通常同步完成，立即回读；只有回读仍是旧值才等。
    # ★ 2026-11-22 修正：上限原为 20 次，但每次循环含一次 getusr20（实测 340~430ms），
    #   最坏 26s —— 远超面板 12s/30s 超时，会被 SIGKILL 掉，脚本连日志都来不及打。
    #   3 次 ≈ 4s，足够覆盖切换延迟；真失败就该尽快报出来而不是拖到被杀。
    PW_RETRIES=0
    while :; do
      NOW=$(getusr20)
      [ "$NOW" = "$TGT" ] && { RELOAD="direct"; return 0; }
      [ "$PW_RETRIES" -lt 3 ] || break
      $BB sleep 0.05
      PW_RETRIES=$((PW_RETRIES + 1))
    done
  else
    $BB sleep 1
    NOW=$(getusr20)
  fi
  # ★ 自证：切完回读，确认真的落在目标上（不信 setusr 的退出码）
  [ "$NOW" = "$TGT" ] && RELOAD="direct" || RELOAD="direct-VERIFY-FAIL(now=$NOW want=$TGT)"
}

# ★★ 2026-11-14 新增：直推前把运行时档位落到 CUSTOM1。
#   为什么必须"先切后推"：
#     A2 提交位（0x13B）把 7 维写进「自定义1」位置且顺手把档位切到 CUSTOM1，
#     但**在发送那一刻**，相机仍把改动归属到用户当时选中的那一档。用户停在
#     自定义2 时浏览/提交配方 ⇒ 自定义2 的槽被配方值吃掉；而脚本从头到尾
#     只 set 过 slot 9，backup 也只有 slot 9 ⇒ 那一档不可恢复。
#     （GitHub Discussion 2026-11-12，ssam87 报告："custom 1 and 2 were both affected"）
#   放在直推之前做而不是之后：切档本身不会搬参数（已证伪），早切不影响画面，
#   只是把"归属窗口"关进 CUSTOM1 —— 那里本来就是配方要写的地方。
#   每次直推前确认实际档位。面板打开时的档位只用于恢复。
#
#   ★ 2026-11-22 实测：一次 preview 790ms，其中 preenter 段 380ms 全是一次
#   getusr20。面板是触摸 UI —— 用户在看面板时不可能同时转物理拨盘，所以
#   "同一会话内档位不变"成立。用 90s TTL 的标记跳过重复确认；任何一次
#   档位切换（pw_force_reload）立即作废该标记。
#   残留风险：外部脚本在这 90s 内改了档位 —— 面板操作本身独占，接受。
_preenter_mark() {
  _d=${PREENTER_STAMP%/*}
  [ -d "$_d" ] || $BB mkdir -p "$_d" 2>/dev/null
  read -r _u _ < /proc/uptime 2>/dev/null || _u=0
  printf '%s\n' "${_u%%.*}" > "$PREENTER_STAMP" 2>/dev/null
  return 0
}

# ★★ 2026-11-22 P1 回归修复：缓存跳过已被撤回。
#   原实现按 90s TTL 跳过档位确认，但标记只是全局时间戳，**没有绑定"当前档位字段"**：
#     用户 preview（已在 CUSTOM1）→ 切到自定义2 → 90s 内再 preview
#     ⇒ _preenter_cached 命中，跳过 setusr20 CUSTOM1
#     ⇒ A2 提交位(0x13B) 把 7 维写进**当时的档位**（自定义2）
#     ⇒ 污染自定义2；而脚本只备份过 slot 9，那一档不可恢复。
#   上方注释里写的"任何一次档位切换（pw_force_reload）立即作废该标记"**只覆盖脚本内部切档**：
#   全文件唯一的作废点在 `setusr20 "$TGT"` 之后（rm -f "$PREENTER_STAMP"），
#   而**物理拨盘切档不经过 filmlab**，标记照旧存活 ⇒ 90s 污染窗口原样存在。
#   在能可靠读到当前档位、并把标记与之绑定的方案出现前，这里退回"每次都确认"。
#   代价：每次 preview 多一次 getusr20（实测 340~430ms）；正确性优先。
_preenter_cached() {
  return 1
}

_preenter_cached_legacy() {
  [ -f "$PREENTER_STAMP" ] || return 1
  read -r _t < "$PREENTER_STAMP" 2>/dev/null || return 1
  read -r _u _ < /proc/uptime 2>/dev/null || return 1
  case "$_t" in ''|*[!0-9]*) return 1 ;; esac
  _u=${_u%%.*}
  [ $((_u - _t)) -le 90 ] 2>/dev/null || return 1
  return 0
}

pw_preenter_custom1() {
  if _preenter_cached; then
    PREKNOWN=0x140009
    PREENTER="cached"
    return 0
  fi
  PREKNOWN=$(getusr20) || { echo "REJECT: cannot read current PW field"; return 1; }
  case "$PREKNOWN" in
    0x14000[0123456789ac]) ;;
    *) echo "REJECT: unsupported current PW field ($PREKNOWN)"; return 1 ;;
  esac
  if [ "$PREKNOWN" = "0x140009" ]; then
    PREENTER="already"
    _preenter_mark
    return 0
  fi
  rm -f "$PW_CACHE" || return 1
  setusr20 0x140009 || { echo "REJECT: cannot select CUSTOM1"; return 1; }
  PRE_TRIES=0
  while :; do
    PRENOW=$(getusr20)
    [ "$PRENOW" = "0x140009" ] && { PREENTER="ok(was=$PREKNOWN)"; _preenter_mark; return 0; }
    # ★ 2026-11-22：上限原为 20 次，每次循环含一次 getusr20（实测 340~430ms）⇒ 最坏约 8.6s。
    #   加上前面的读档位与 setusr，整条预览路径会超过面板超时被杀。
    #   3 次 ≈ 4s 已覆盖切换延迟。
    [ "$PRE_TRIES" -lt 3 ] || break
    $BB sleep 0.05
    PRE_TRIES=$((PRE_TRIES + 1))
  done
  PREENTER="FAIL(now=$PRENOW was=$PREKNOWN)"
  echo "REJECT: CUSTOM1 not confirmed ($PREENTER)"
  return 1
}

# ---- ③ PW 直推（2026-10-15 起 = A2 档位池直写通道；下方旧编码器为 A1/历史参考）----
# ★★ A2 通道（功能验证 PASS，varlist 逐值命中）：
#    seq 0x134 R 0x135 G 0x136 B 0x137 HUE 0x138 SAT 0x139 SHARP 0x13A CON 0x13B 1
#    全 7 维【原始值】直发（无编码）；值语义：R/G/B 0-200、其余 0-20；0x13B=1 提交触发。
#    （实测对照：发 106 → 内部 0x0870；发 11 → 0x001F；发 8 → 0xFFEF。）
# ★ 旧编码器（A1 时代 0x130-0x133 / 三维路，保留备查）：
#   SCALAR（H/S/S/C）: (raw16 << 16) | 0xD80A    raw16 = 16×值 - 145（补码 16 位）
#   COLOR （R/G/B）  : (gain16 << 16) | 0x00FF   gain16 = ceil(值×2032/100)
pw_raw_code()  { U=$(( ($1 * 16 - 145) & 0xFFFF )); printf "0x%04x%04x" "$U" 0xD80A; }
pw_gain_code() { G=$(( ($1 * 2032 + 99) / 100 ));   printf "0x%04x%04x" "$G" 0x00FF; }

PW_CACHE=${NX_RAM:-/tmp/nx}/filmlab/last-push

pw_lock() {
  [ -d "${PW_CACHE%/*}" ] || $BB mkdir -p "${PW_CACHE%/*}" || return 1
  exec 8>"${PW_CACHE%/*}/pw.lock" || return 1
  $BB flock -n 8 || { echo "REJECT: another FilmLab command is active"; return 1; }
}

# pw_direct <R> <G> <B> <HUE> <SAT> <SHARP> <CON> [--yes]
#   默认 dry-run（只打印）；--yes 才真发。七维任一为空 ⇒ 拒绝（防静默坏值）。
pw_direct() {
  YES="${8:-}"
  if [ "$YES" = "--yes" ]; then
    [ -x "$PWFAST" ] || [ -x "$PWSEND" ] || { echo "  ③ PW直推: 缺 $PWFAST 与 $PWSEND（先部署）——跳过"; return 1; }
  else
    [ -x "$PWSEND" ] || { echo "  ③ PW直推: 缺 $PWSEND（先部署）——跳过"; return 1; }
  fi
  case "" in
    $1|$2|$3|$4|$5|$6|$7)
      echo "  ③ PW直推: 七维有空值 —— 拒绝发送（防静默坏值）"
      return 1 ;;
  esac
  # ★ 2026-11-14 P2：只推变化的维。浏览时相邻配方常常只差 1~3 维，而全量推
  #   7 对要付 7 次 svdm（实测 ~16ms/次）+ 7 次条间 sleep。
  #   缓存放 tmpfs：重启即清；超过 90 秒没用过就作废 —— 相机别处改过 PW 时
  #   靠这个兜底，宁可多推一次也不要按旧值算差异。
  #   非 UI（CLI / neutral）永远全量推：诊断路径不要聪明。
  PICK=
  FULL=1
  if [ "$YES" = "--yes" ] && [ "${UI_REQUEST:-0}" = 1 ] && [ -f "$PW_CACHE" ]; then
    read -r CT C1 C2 C3 C4 C5 C6 C7 < "$PW_CACHE" 2>/dev/null || :
    read -r UP < /proc/uptime 2>/dev/null || UP=0
    UP=${UP%%.*}
    if [ -n "${CT:-}" ] && [ "${UP:-0}" -ge "$CT" ] 2>/dev/null && [ $((UP - CT)) -le 90 ]; then
      FULL=0
      _pw_i=1
      for _pw_v in "$1" "$2" "$3" "$4" "$5" "$6" "$7"; do
        case $_pw_i in
          1) _pw_o=$C1 ;; 2) _pw_o=$C2 ;; 3) _pw_o=$C3 ;; 4) _pw_o=$C4 ;;
          5) _pw_o=$C5 ;; 6) _pw_o=$C6 ;; 7) _pw_o=$C7 ;;
        esac
        [ "$_pw_o" = "$_pw_v" ] || PICK="$PICK${PICK:+ }0x$(printf '%X' $((0x133 + _pw_i))) $_pw_v"
        _pw_i=$((_pw_i + 1))
      done
    fi
  fi
  if [ "$FULL" = 1 ]; then
    # A2：固定 id + 原始值 + 提交位（0x13B=1）
    PICK="0x134 $1 0x135 $2 0x136 $3 0x137 $4 0x138 $5 0x139 $6 0x13A $7"
  elif [ -z "$PICK" ]; then
    # 七维一个都没变：连进程都不用起（省掉 pwsend 的 ~250ms）
    echo "  ③ PW直推: 七维与上次相同 —— 不发送"
    return 0
  fi
  ARGS="$PICK 0x13B 1"
  # ★ 10-17：条间 150ms 是 A1 时代的保守值，svdm 是同步返回（rc=0 即已入 MCB）。
  #   浏览预览用 FILMLAB_PWSLEEP=20（2026-11-14 由 40 收到 20），批量写槽仍用 150。
  if [ "$YES" = "--yes" ]; then
    # A failed sequence may have partially updated the ISP.
    rm -f "$PW_CACHE" || return 1
  fi
  # ★★ 2026-11-22 提速：优先走 pwfast。
  #   实测依据（分项，见 docs/current/OPERABILITY_GPU_REVIEW_2026-11-22.md）：
  #     · 8 次 SetVariableDataMCB 合计 0.4ms（不是 16ms/次）—— 条间 sleep 纯浪费；
  #     · sleep=0 发七维全改（112/111/108 12/8/9/10），varlist 读回
  #       R/G/B=111/111/107 HUE=12 SAT=8 SHARP=9 CON=10，七维全落地、末条提交位生效、
  #       prefman slot9 全程未被写；恢复原值后逐维复现基线；
  #     · 收尾 100ms 是为"读回"留的，preview 发完即退出，读回由 check 单独做。
  #   pwfast 一次 68ms vs pwsend 400ms。pwsend 保留为回退（文件不在就走老路）。
  if [ "$YES" = "--yes" ] && [ -x "$PWFAST" ]; then
    echo "  ③ PW直推（pwfast，A2 七维 + 提交位）:"
    "$PWFAST" "$1" "$2" "$3" "$4" "$5" "$6" "$7" || return 1
  else
    if [ "$YES" = "--yes" ]; then
      ARGS="$ARGS --sleep ${FILMLAB_PWSLEEP:-150}"
    fi
    echo "  ③ PW直推（A2 档位池直写；$([ "$YES" = "--yes" ] && echo 真发 || echo dry-run)）:"
    echo "     $PWSEND seq $ARGS $YES"
    # shellcheck disable=SC2086
    "$PWSEND" seq $ARGS $YES || return 1
  fi
  if [ "$YES" = "--yes" ]; then _pw_cache_put "$1 $2 $3 $4 $5 $6 $7"; fi
  return 0
}

# 记录"上一次真发成功"的 7 维（tmpfs）。时间戳用 /proc/uptime 取整秒 ——
# 比 date 少一次 fork，也不受 RTC 跳变影响。
_pw_cache_put() {
  [ -d "${PW_CACHE%/*}" ] || $BB mkdir -p "${PW_CACHE%/*}" 2>/dev/null
  read -r UP < /proc/uptime 2>/dev/null || UP=0
  if printf '%s %s\n' "${UP%%.*}" "$1" > "$PW_CACHE.$$.tmp"; then
    mv -f "$PW_CACHE.$$.tmp" "$PW_CACHE" || rm -f "$PW_CACHE.$$.tmp"
  fi
  return 0
}

# ---- 旧触发：切一次拍摄模式（默认关闭，见上面的纠错）----
trigger_reload() {
  M=$(st cap capdtm getusr DIALMODE 2>/dev/null | tr -d '\r' \
      | sed -n 's/.*UserData is DIALMODE_\([A-Z_]*\).*/\1/p')
  case "$M" in
    SMARTAUTO)    M2=auto ;;
    APERTURE)     M2=a ;;
    SHUTTERSPEED) M2=s ;;
    MANUAL)       M2=m ;;
    SMARTPRO)     M2=smart-pro ;;
    *)            M2=p ;;
  esac
  # 借道：先切到一个【不同】的模式，再切回原模式
  case "$M2" in
    p) TMP=a ;;
    *) TMP=p ;;
  esac
  st app mode $TMP >/dev/null 2>&1
  $BB sleep 1
  st app mode $M2  >/dev/null 2>&1
  $BB sleep 1
  RELOAD2="mode-switch($TMP->$M2)"
}

# ---- ③ 参数通道：状态判据（读 ISP 的 PW 运行时变量）---------------------
# ★★ 2026-10-08 上机实测（决定性，见 docs/current/PW_PARAM_CHANNEL_2026-10-08.md）：
#   · ① prefman set 后，ISP 的 PW 变量**纹丝不动** —— 存储层与运行时是两份数据
#   · ② setusr 20 只改 eIQ_ID_EFFECT_MODE（风格名），**不搬那 7 维参数**
#   · prefman save 0 + sync 也**不搬**
#   · setvar 写不进去：varlist 显示下标 ≠ setvar/getvar 的 id（id 是运行时注册的，
#     且历史上盲扫 id 写死过 p7 capture 服务 ⇒ 【禁止盲试】）
#   ⇒ 所以本引擎**不做参数推送**（做不到），改为提供**客观判据**：
#     直接读 ISP 手上那 7 维的值，和 prefman 里该槽的值比 —— 一眼看出"参数进没进 ISP"。
#
# ISP 变量编码（实测解出）：
#   VARIABLE_PWCOLOR_R/G/B  = (gain20 << 16) | 0x00FF   ⇒ gain ≈ (v>>16)/20.32
#   VARIABLE_PW{HUE,SATURATION,SHARPNESS,CONTRAST} = (b<<16) | 0xD80A
#                            ⇒ 值 = 10 + (b>>4)（低 nibble 恒 0xF，是标记位）
#   [14] VARIABLE_PWCOLOR 恒为 "----------"（聚合项，未定义）
# 用法: st cap capdtm varlist  → 抓 PW 行（只读，零风险）
isp_pw_snapshot() {
  # ★ 用 -F'|' 取第 4 列（varlist 列序: [idx]| NAME | len | ID(Hex) | ID(Dec)|）
  #   别用 gsub(/.*\|/)——贪婪匹配会吃到最后一列的数字，把 hex 读成十进制值。
  st cap capdtm varlist 2>/dev/null | tr -d '\r' | sed 's/\[[0-9;]*m//g' | /opt/usr/nx-ks/busybox awk -F'|' '
    /VARIABLE_PWCOLOR_[RGB]|VARIABLE_PWHUE|VARIABLE_PWSATURATION|VARIABLE_PWSHARPNESS|VARIABLE_PWCONTRAST/ {
      n = $2; gsub(/VARIABLE_/, "", n); gsub(/ /, "", n)
      h = $4; gsub(/ /, "", h)
      if (n != "" && h != "") print n" "h
    }'
}
# 从快照取某变量的 hex（不含 0x 前缀；取不到返回空）
snap_hex() {
  echo "$SNAP" | while read -r n h; do
    [ "$n" = "$1" ] || continue
    echo "${h#0x}"
  done
}
# 标量变量解码：raw16(有符号) = 16*(值-10)+15 ⇒ 值 = 10 + (raw16-15)/16
sgn_scalar() {
  H=$(( 0x$1 >> 16 ))
  [ "$H" -ge 32768 ] && H=$(( H - 65536 ))
  echo $(( 10 + (H - 15) / 16 ))
}
# 把 ISP 的 7 维解出来并打印 + 与 prefman 槽位比对
# 返回 ISP_SYNC=yes|no|unknown
check_isp_pw() {
  SLOT=${2:-9}
  SNAP=$(isp_pw_snapshot)
  if [ -z "$SNAP" ]; then
    echo "  ★ 读不到 ISP PW 变量（varlist 无输出）⇒ 判据不可用"; ISP_SYNC=unknown; return 0
  fi
  VR=$(snap_hex PWCOLOR_R); VG=$(snap_hex PWCOLOR_G); VB=$(snap_hex PWCOLOR_B)
  [ -z "$VR" ] && { echo "  ★ 快照里没有 PWCOLOR_R ⇒ 判据不可用"; ISP_SYNC=unknown; return 0; }
  # 高 16 位 / 20.32 ≈ 增益（÷20.32 用整数近似：×100/2032）
  IR=$(( (0x$VR >> 16) * 100 / 2032 ))
  IG=$(( (0x$VG >> 16) * 100 / 2032 ))
  IB=$(( (0x$VB >> 16) * 100 / 2032 ))
  NH=$(snap_hex PWHUE); NSS=$(snap_hex PWSATURATION)
  NSH=$(snap_hex PWSHARPNESS); NC=$(snap_hex PWCONTRAST)
  # ★ 高 16 位是【有符号】的 16*(值-10)+15 —— 必须按补码还原，否则负偏移会被
  #   当成 0xFF=255 解出 25（2026-10-08 实测踩过：SAT=9 的原始值就是 0xFFFF）。
  IH=$(sgn_scalar "$NH"); IS=$(sgn_scalar "$NSS")
  IP=$(sgn_scalar "$NSH"); IC=$(sgn_scalar "$NC")
  echo "  ISP 现用参数:  R/G/B=$IR/$IG/$IB  HUE=$IH SAT=$IS SHARP=$IP CON=$IC"
  # 槽位值
  P0=$(get_r 0 $SLOT); P1=$(get_r 1 $SLOT); P2=$(get_r 2 $SLOT)
  P3=$(get_r 3 $SLOT); P4=$(get_r 4 $SLOT); P5=$(get_r 5 $SLOT); P6=$(get_r 6 $SLOT)
  echo "  prefman slot$SLOT: R/G/B=$P0/$P1/$P2  HUE=$P3 SAT=$P4 SHARP=$P5 CON=$P6"
  ISP_SYNC=no
  # 颜色只比【比例】（绝对值有量化差）：以 G 为 1
  if [ -n "$IG" ] && [ "$IG" != 0 ] && [ -n "$P1" ] && [ "$P1" != 0 ]; then
    a=$(( IR * 1000 / IG )); b=$(( P0 * 1000 / P1 ))
    d=$(( a - b )); [ $d -lt 0 ] && d=$(( -d ))
    a=$(( IB * 1000 / IG )); b=$(( P2 * 1000 / P1 ))
    e=$(( a - b )); [ $e -lt 0 ] && e=$(( -e ))
    if [ $d -le $(( b / 20 )) ] && [ $e -le $(( b / 20 )) ]; then
      # 比例对上了：再看 4 个标量（必须逐个相等）
      if [ "$IH" = "$P3" ] && [ "$IS" = "$P4" ] && [ "$IP" = "$P5" ] && [ "$IC" = "$P6" ]; then
        ISP_SYNC=yes
      fi
    fi
  fi
  if [ "$ISP_SYNC" = yes ]; then
    echo "  ✓ 判据：ISP 手上的 7 维 = slot$SLOT（参数已进 ISP）"
  else
    echo "  ✗ 判据：ISP 手上的 7 维 ≠ slot$SLOT ⇒ **参数没进 ISP**（画面不会按配方变）"
    echo "     已知可用链路：打开「画面向导」→ 选中「自定义1」→ 再跑 filmlab.sh check 复验"
  fi
}
# slot -> enum（切风格用）
enum_of_slot() {
  case $1 in
    9)  echo 9;;
    10) echo 10;;
    11) echo 12;;   # ★ slot 11 对应 enum 12
    *)  echo $1;;   # 0-8 原生槽，enum = slot
  esac
}
# External PW enum 11 is a hole; CUSTOM3 is enum 12 / prefman slot 11.
slot_of_enum() {
  case "$1" in
    0x140000) echo 0 ;; 0x140001) echo 1 ;; 0x140002) echo 2 ;;
    0x140003) echo 3 ;; 0x140004) echo 4 ;; 0x140005) echo 5 ;;
    0x140006) echo 6 ;; 0x140007) echo 7 ;; 0x140008) echo 8 ;;
    0x140009) echo 9 ;; 0x14000a) echo 10 ;; 0x14000c) echo 11 ;;
    *) return 1 ;;
  esac
}
apply_slot_valid() {
  case "$1" in 0|1|2|3|4|5|6|7|8|9|10|11) return 0 ;; *) return 1 ;; esac
}
# Backup before editing any current field, including a factory preset. Do not
# source backup files as shell code. Their format is slot|R|G|B|H|S|P|C.
# ★ 2026-11-14：参数化（原来只能备份 $SLOT）。用户打开面板时所在的那一档也
#   要备份 —— A2 直推会把改动归属到"当时仍在用的那一档"，而不只是 slot 9。
backup_slot() {
  BK_SLOT=${1:-$SLOT}
  BACKDIR=$LAB/slot-backups
  BACKFILE=$BACKDIR/slot-$BK_SLOT.txt
  [ -s "$BACKFILE" ] && return 0
  mkdir -p "$BACKDIR" || return 1
  BACKVALUES=$BK_SLOT
  for BACKPARAM in 0 1 2 3 4 5 6; do
    BACKVALUE=$(get_r "$BACKPARAM" "$BK_SLOT")
    case "$BACKVALUE" in ''|*[!0-9]*) return 1 ;; esac
    BACKMAX=20; [ "$BACKPARAM" -lt 3 ] && BACKMAX=200
    [ "$BACKVALUE" -le "$BACKMAX" ] || return 1
    BACKVALUES="$BACKVALUES|$BACKVALUE"
  done
  printf '%s\n' "$BACKVALUES" > "$BACKFILE.tmp" || return 1
  nx_swap "$BACKFILE.tmp" "$BACKFILE"
}
backup_apply_slot() { backup_slot "$SLOT"; }
# ★ 合法写入校验（2026-10-04 新增）
#  UI 可见的只有 slot 9/10/11（自定义1/2/3）。slot 12=CUSTOM_4 在 prefman 里
#  存在但 UI 不显示 → 写进去就是"看不见的脏数据"，会污染整机状态
#  （实测：slot 12 残留 240/240/40 时，相机拍完照片后台卡、照片删不掉）。
ok_slot() {
  case $1 in
    9|10|11) return 0;;    # 允许
    *) return 1;;          # 其余一律拒绝
  esac
}
# 自动挑一个可用槽（3 个可见槽轮转）
auto_slot() {
  C=$1
  [ $C -ge 3 ] && C=0
  echo $((9 + C))
}

# ---- JSON 极简解析（只取 recipes 段下的 key 和数值，够用即可）----
# 用法: jval <recipe_name> <field>   例: jval portra400 R_COLOR
jval() {
  # ★ 2026-10-25 加固：key 匹配不再要求冒号后跟空格（json.dump 写的是 `"k": {`，
  #   但也可能被压成 `"k":{`）；配方结束判定改为缩进无关的 `^[ \t]*}`，
  #   否则 indent=4 时找不到本级闭括号 ⇒ 继续吃掉下一个配方的字段（静默串味）。
  /opt/usr/nx-ks/busybox awk -v r="\"$1\":" -v f="\"$2\":" '
    function strip(s) { sub(/\r$/, "", s); return s }
    { $0 = strip($0) }
    index($0, r) { inr=1; next }
    inr && index($0, f) {
      s = substr($0, index($0, f) + length(f))
      gsub(/[^0-9-]/, "", s)
      if (s != "") { print s; exit }
    }
    inr && /^[ \t]*\}/ { exit }
  ' "$RECIPE" 2>/dev/null
}
# ★ jtable —— 一次性导出全部配方表（单 awk 进程）
#   供 export/mkgui 使用：35 配方从"280 次 awk 进程风暴（~90s）"降到 <1s（2026-10-09 优化）
#   输出：key|label|R|G|B|HUE|SAT|SHARP|CON（每行一个配方；与 recipes.txt 同格式）
jtable() {
  # ★ 2026-10-25 加固：原版硬编码 4/8 空格缩进（`/^    "/`、`/^        "label":/`）。
  #   一旦 recipes.json 被外部工具按 json.dump(indent=2) 重排成 2/6 空格（或用
  #   Windows 文本模式写出 CRLF），key 仍能抓到、label 与 7 维全部抓空 ⇒ 生成
  #   `key||||||||` ⇒ nxui 报 "empty label" 且 all-or-nothing ⇒ 配方面板空（实测故障）。
  #   现在改为「缩进宽度无关 + 剥 CR」，任何合法 JSON 排版都能解析。
  /opt/usr/nx-ks/busybox awk '
    function strip(s) { sub(/\r$/, "", s); return s }
    BEGIN { inr=0; key=""; label="" }
    { $0 = strip($0) }
    /"recipes"[ \t]*:/ { inr=1; next }
    /"presets"[ \t]*:/ { inr=0; next }
    !inr { next }
    /^[ \t]*"[^"]*"[ \t]*:[ \t]*\{[ \t]*$/ {
      k=$0; sub(/^[ \t]*"/,"",k); sub(/".*$/,"",k)
      key=k; label=""; delete F; next
    }
    key != "" && /^[ \t]*"label"[ \t]*:/ {
      s=$0; sub(/^[ \t]*"label"[ \t]*:[ \t]*"/,"",s); sub(/".*$/,"",s); label=s; next
    }
    key != "" && /^[ \t]*"[^"]*"[ \t]*:/ {
      name=$0; sub(/^[ \t]*"/,"",name); sub(/".*$/,"",name)
      val=$0; sub(/^[^:]*:/,"",val); gsub(/[^0-9-]/,"",val)
      F[name]=val; next
    }
    key != "" && /^[ \t]*\}[ \t]*,?[ \t]*$/ {
      printf "%s|%s|%s|%s|%s|%s|%s|%s|%s\n", key,label,F["R_COLOR"],F["G_COLOR"],F["B_COLOR"],F["HUE"],F["SATURATION"],F["SHARPNESS"],F["CONTRAST"]
      key=""; next
    }
  ' $RECIPE 2>/dev/null
}
# ★ jline —— 单配方一次提取（单 awk 进程，2026-10-10 apply 提速）
#   输出: R|G|B|HUE|SAT|SHARP|CON（7 值一行）；替代 7 次 jval（7 进程 → 1 进程）
jline() {
  # ★ 缩进宽度无关（同 jtable，2026-10-25 加固）
  /opt/usr/nx-ks/busybox awk -v want="$1" '
    function strip(s) { sub(/\r$/, "", s); return s }
    BEGIN { inr=0; key="" }
    { $0 = strip($0) }
    /"recipes"[ \t]*:/ { inr=1; next }
    /"presets"[ \t]*:/ { inr=0; next }
    !inr { next }
    /^[ \t]*"[^"]*"[ \t]*:[ \t]*\{[ \t]*$/ {
      k=$0; sub(/^[ \t]*"/,"",k); sub(/".*$/,"",k)
      key=k; delete F; next
    }
    /^[ \t]*"[^"]*"[ \t]*:/ && key == want {
      name=$0; sub(/^[ \t]*"/,"",name); sub(/".*$/,"",name)
      val=$0; sub(/^[^:]*:/,"",val); gsub(/[^0-9-]/,"",val)
      F[name]=val; next
    }
    /^[ \t]*\}[ \t]*,?[ \t]*$/ {
      if (key == want) {
        printf "%s|%s|%s|%s|%s|%s|%s\n", F["R_COLOR"],F["G_COLOR"],F["B_COLOR"],F["HUE"],F["SATURATION"],F["SHARPNESS"],F["CONTRAST"]
        exit
      }
      key=""; next
    }
  ' $RECIPE 2>/dev/null
}
# 列出所有配方名
jlist() {
  # ★ 缩进宽度无关（2026-10-25 加固）
  /opt/usr/nx-ks/busybox awk '
    function strip(s) { sub(/\r$/, "", s); return s }
    /"recipes"[ \t]*:/ { inr=1; next }
    /"presets"[ \t]*:/ { inr=0; next }
    !inr { next }
    { $0 = strip($0) }
    /^[ \t]*"[^"]*"[ \t]*:[ \t]*\{[ \t]*$/ {
      k = $0
      sub(/^[ \t]*"/, "", k); sub(/".*$/, "", k)
      if (k != "" && substr(k,1,1) != "_") print k
    }
  ' $RECIPE 2>/dev/null
}
# 取字符串值（用于 wb_mode 这类枚举字段）
jstr() {
  /opt/usr/nx-ks/busybox awk -v r="\"$1\": " -v f="\"$2\":" '
    index($0, r) { inr=1; next }
    inr && index($0, f) {
      s = substr($0, index($0, f) + length(f))
      gsub(/^[ \t]*"/, "", s)
      gsub(/".*$/, "", s)
      gsub(/[ \t]*$/, "", s)
      gsub(/,.*$/, "", s)
      if (s != "") { print s; exit }
    }
    inr && $0 ~ /^    \}/ { exit }
  ' $RECIPE 2>/dev/null
}
# 取 label
jlabel() {
  /opt/usr/nx-ks/busybox awk -v r="\"$1\":" '
    $0 ~ r { inr=1; next }
    inr && /"label":/ { gsub(/.*"label": *"/,""); gsub(/".*/,""); print; exit }
  ' $RECIPE 2>/dev/null
}

log() { nx_log filmlab "$*"; }

# ---------- 分段计时（NX_TIMING=1 才输出；默认零开销） ----------
# 预览/提交的端到端耗时能从 nxui 日志的 elapsed_ms 看到，但「读档位 / 切档 /
# 备份 / 写槽 / 直推 / 恢复档位」各占多少没有数据 —— 而这几段里 getusr20 是
# 350ms 级、pwfast 一次 68ms / pwsend 一次 400ms，不做分段就只能瞎猜。
# read 是 busybox 内建（不 fork），只有算术。
_tm_ms() {
    read -r _tm_up _ < /proc/uptime 2>/dev/null || { TM_NOW=0; return 1; }
    _tm_i=${_tm_up%.*}; _tm_raw=${_tm_up#*.}
    [ "$_tm_raw" = "$_tm_up" ] && _tm_raw=0
    [ -n "$_tm_i" ] || _tm_i=0
    # ★ 先记位数再去前导零：.05 的 n=2，去零后只剩 "5"。
    # ★ 去零是必须的：$((09)) 在 POSIX sh 里是八进制字面量，会报
    #   "Illegal number" 并让脚本退出 —— uptime 里 .05/.08 很常见。
    _tm_n=${#_tm_raw}
    _tm_f=$_tm_raw
    while :; do
        _tm_t=${_tm_f#0}
        [ "$_tm_t" = "$_tm_f" ] && break
        _tm_f=$_tm_t
    done
    [ -n "$_tm_f" ] || _tm_f=0
    case "$_tm_n" in
        1) _tm_f=$((_tm_f * 100)) ;;
        2) _tm_f=$((_tm_f * 10)) ;;
        3) ;;
        *) _tm_f=0 ;;
    esac
    TM_NOW=$((_tm_i * 1000 + _tm_f))
    return 0
}
tm() {
    [ "${NX_TIMING:-0}" = 1 ] || return 0
    _tm_ms || return 0
    [ -n "${TM_T0:-}" ] || TM_T0=$TM_NOW
    printf 'TIMING %-10s +%dms  total=%dms\n' \
        "$1" "$((TM_NOW - ${TM_LAST:-$TM_T0}))" "$((TM_NOW - TM_T0))" >&2
    TM_LAST=$TM_NOW
    return 0
}

#===============================================================
CMD=$1
REC=$2
SLOT=$3
FAST=0
UI_REQUEST=0
# ★ --fast（10-10 提速）：菜单路径专用 —— 跳过 ISP 判据读与逐项回读（省 ~14 个进程）；
#   详细判据仍可用 `filmlab.sh check`（只读）单独跑。
case "$SLOT" in --fast) FAST=1; SLOT="" ;; esac
[ -z "$CMD" ] && CMD=help
# Persistent UI: browsing must not save every intermediate selection to flash.
# Resolve these after filmlab.conf, so its FILMLAB_SAVE cannot override intent.
case "$CMD" in
  # ★ 2026-10-17 提速（实测 4.35s → 目标 ~1.0s）：预览/提交一律以 CUSTOM1（slot 9）
  #   为画布。理由见 apply 分支内 "UI 快路径" 注释。
  #   FILMLAB_PWSLEEP 控制 A2 条间间隔：浏览时不值得等 7×150ms。
  preview) CMD=apply; FILMLAB_SAVE=0; FAST=1; UI_REQUEST=1; FILMLAB_PWSLEEP=20 ;;
  commit)  CMD=apply; FILMLAB_SAVE=1; FAST=1; UI_REQUEST=1 ;;
esac
# 每次调用都要跑这三行 → 别用 mkdir 常开：目录本来就在，[ -d ] 是内建，不 fork。
[ -d "$LAB" ] || mkdir -p "$LAB" 2>/dev/null

case $CMD in

#---------------------------------------------------------------
list)
  echo "=== FilmLab SD 卡配方库 ==="
  echo "文件: $RECIPE"
  echo
  printf "%-14s %-22s %s\n" "KEY" "LABEL" "7 维 (R/G/B/HUE/SAT/SHARP/CON)"
  echo "------------------------------------------------------------------------"
  jtable | while IFS='|' read -r k label R G B H S P C; do
    case "$k" in ''|_*) continue ;; esac
    printf "%-14s %-22s %s/%s/%s %s/%s/%s/%s\n" "$k" "$label" \
      "$R" "$G" "$B" "$H" "$S" "$P" "$C"
  done
  echo
  echo "预设槽（UI 零延迟）:"
  grep -o '"slot1[01]": *"[a-z0-9_]*"' $RECIPE 2>/dev/null | sed 's/^/  /'
  ;;

#---------------------------------------------------------------
show)
  [ -z "$REC" ] && { echo "用法: show <recipe>"; exit 1; }
  echo "=== $REC ==="
  L=$(jlabel $REC);[ -n "$L" ] && echo "显示名: $L"
  echo "  R=$(jval $REC R_COLOR)  G=$(jval $REC G_COLOR)  B=$(jval $REC B_COLOR)"
  echo "  HUE=$(jval $REC HUE)  SAT=$(jval $REC SATURATION)  SHARP=$(jval $REC SHARPNESS)  CONTRAST=$(jval $REC CONTRAST)"
  echo "  K=$(jval $REC K)  tintA=$(jval $REC tint_a)  tintB=$(jval $REC tint_b)"
  ;;

#---------------------------------------------------------------
# 面板「还原」：中性值（R/G/B=100，HUE/SAT/SHARP/CON=10）直推给 ISP。
#
# ★★ 2026-10-19 修正（用户报「按还原变黑白」）：HUE/SAT/SHARP/CON 的中性值是 **10**，
#   不是 0。四维值域是 0-20、10 才是零点（`VARIABLE_PWHUE/SATURATION/SHARPNESS/CONTRAST`
#   = (raw16<<16)|0xD80A，raw16 = 16*(值-10)+15 ⇒ 值 10 ⇔ raw16=0x000F ⇔ 零偏移）。
#   原先发 0 = 负向拉满 10 档：SAT 归零 ⇒ 直接变黑白（这是用户看到的症状），
#   HUE/SHARP/CON 同时被压到底。R/G/B=100 的 1.0 增益没问题（100→2032），
#   出错的是后四维 —— 不要拿 set_r 的「100 中性」类推过来。
#
# 与 preview 同语义 —— 只改运行时，不写槽、不落盘。所以：
#   · 立刻生效，画面回中性；
#   · 相机切档或重启就回原厂/配方值，"还原"不是持久设置；
#   · 面板随后的"保存并关闭"仍会 apply 当前选中的配方（这是有意的：
#     还原是临时态，不是把配方改成中性）。
# 要做到"切档也保持中性"必须写用户正在用的档位槽，那会破坏真实风格，
# 与 apply 的 UI 快路径（固定 slot 9）同一个理由，所以不做。
# ★ 不叫 reset：`reset` 已是「14 个槽全部恢复出厂并逐槽核对」的重量级维护
#   命令（见下方 reset 分支），两者语义差得远，不能共用一个词。
neutral)
  if [ -f /usr/lib/libnx500_native_features.so ]; then
    [ -r "$D/reframe-color-check.sh" ] || { echo "REJECT: missing $D/reframe-color-check.sh"; exit 1; }
    sh "$D/reframe-color-check.sh" || exit 1
  fi
  if [ "$FILMLAB_PW" != 1 ] || { [ ! -x "$PWFAST" ] && [ ! -x "$PWSEND" ]; }; then
    echo "REJECT: neutral requires FILMLAB_PW=1, pwfast.arm/pwsend.arm and verified A2 firmware"
    exit 1
  fi
  # ★ 2026-11-14：直推前落到 CUSTOM1。与 apply 同理 —— 否则「还原」的中性值会被
  #   相机归属到用户当时那一档（自定义2/3），把该档的槽写成 100/100/100 10/10/10/10。
  #   "只改运行时"这个说法在 A2 直推面前不成立。
  pw_lock && pw_preenter_custom1 || exit 1
  if pw_direct 100 100 100 10 10 10 10 --yes; then
    rm -f "${PW_CACHE%/*}/current" 2>/dev/null
    log "neutral -> 100/100/100 10/10/10/10 pre=$PREENTER"
    echo "✓ neutral (100/100/100 10/10/10/10)"
    exit 0
  fi
  echo "REJECT: PW backend failed"
  exit 1
  ;;

#---------------------------------------------------------------
apply)
  if [ -f /usr/lib/libnx500_native_features.so ]; then
    [ -r "$D/reframe-color-check.sh" ] || { echo "REJECT: missing $D/reframe-color-check.sh"; exit 1; }
    sh "$D/reframe-color-check.sh" || exit 1
  fi
  [ -z "$REC" ] && { echo "用法: apply <recipe> [slot]"; exit 1; }
  tm "enter"
  if [ "$UI_REQUEST" = 1 ] && { [ "$FILMLAB_PW" != 1 ] || { [ ! -x "$PWFAST" ] && [ ! -x "$PWSEND" ]; }; }; then
    echo "REJECT: preview/commit requires FILMLAB_PW=1, pwfast.arm/pwsend.arm and verified A2 firmware"
    exit 1
  fi
  pw_lock || exit 1
  tm "lock"
  # UI sends against CUSTOM1 and uses the opening enum only for restore.
  if [ "$UI_REQUEST" = 1 ]; then
    # ★★ UI 快路径（2026-10-17 实测定根因）：预览/提交固定以 CUSTOM1（slot 9）为画布。
    #   原因一（性能）：A2 提交位 0x13B 本身就把运行时档位切到 field 10。若"跟随当前
    #     栏位"（STANDARD 等），收尾必须 getusr(1.3s)+setusr(1.2s)+getusr(1.3s) 把档位
    #     搬回去 —— 单次预览 4.35s 里 2.5~3.9s 全耗在这三次 st 调用（相机实测 1.3s/次）。
    #   原因二（正确性）：跟随当前栏位会把配方 7 维写进 slot 0（标准风格）且 preview
    #     不恢复，用户切回"标准"看到的是最后一次预览 —— 预览是临时态，不该污染真实风格。
    #   代价：预览期运行时档位停在 CUSTOM1（画面本来就是配方效果，语义自洽）；
    #     commit 才把档位还回打开面板时那一档（FILMLAB_ENUM_CACHE 由 nxui 传入）。
    SLOT=9
    case "${FILMLAB_ENUM_CACHE:-}" in
      0x14000[0123456789ac]) TARGET_PW="$FILMLAB_ENUM_CACHE" ;;
      *) TARGET_PW= ;;
    esac
    ENUM=9
  else
    if [ -z "$SLOT" ]; then
      CURRENT_PW="$(getusr20)"
      SLOT=$(slot_of_enum "$CURRENT_PW") || { echo "REJECT: cannot resolve current PW field ($CURRENT_PW)"; exit 1; }
    fi
    ENUM=$(enum_of_slot $SLOT)
    TARGET_PW=$(printf "0x%06x" $((0x140000 + ENUM)))
  fi
  apply_slot_valid "$SLOT" || { echo "REJECT: unsupported PW slot $SLOT"; exit 1; }
  echo ">>> 应用 '$REC' -> slot $SLOT (enum $ENUM)"
  # ★★★ 2026-10-08 加固：先取全部 7 维，★ 任一为空就【拒绝写入】。
  #   起因（U2 上机实测，用户报告）：/mnt/mmc/filmlab/recipes.json 缺失时 jval 返回空串，
  #   set_r 把槽位写成 0 ⇒ slot9（UI 自定义1）全 0 ⇒ 相机【整屏黑】，只能靠 reset 救回。
  #   ★ 读不到就该报错退出，绝不该写入坏值 —— 这是"静默失败导致破坏性写入"的典型。
  # ★ 10-10 提速：单次 awk（jline）提取全部 7 值 —— 替代 7×jval（7 进程 → 1 进程）
  LINE=$(jline "$REC")
  OIFS="$IFS"; IFS='|'
  # shellcheck disable=SC2086
  set -- $LINE
  IFS="$OIFS"
  V0=$1; V1=$2; V2=$3; V3=$4; V4=$5; V5=$6; V6=$7
  case "" in
    $V0|$V1|$V2|$V3|$V4|$V5|$V6)
      echo "★ 拒绝写入：配方 '$REC' 的字段读不到值。"
      echo "  原因通常是 /mnt/mmc/filmlab/recipes.json 缺失或格式不符（先用 filmlab.sh list 自查）。"
      echo "  ★ 强行写入会把槽位清成 0 ⇒ 画面全黑，故中止。"
      exit 1 ;;
  esac
  # The JSON and exported UI table may be edited independently. Validate the
  # actual values consumed by A2 before touching any slot (its scalar LUT is 0..20).
  VALUE_PARAM=0
  for VALUE in "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6"; do
    case "$VALUE" in ''|*[!0-9]*) echo "REJECT: nonnumeric recipe value"; exit 1 ;; esac
    VALUE_MAX=20; [ "$VALUE_PARAM" -lt 3 ] && VALUE_MAX=200
    [ "$VALUE" -le "$VALUE_MAX" ] || { echo "REJECT: recipe value out of range"; exit 1; }
    VALUE_PARAM=$((VALUE_PARAM + 1))
  done
  if [ "$UI_REQUEST" = 1 ]; then
    pw_preenter_custom1 || exit 1
    tm "preenter"
    TARGET_PW=${TARGET_PW:-$PREKNOWN}
    if [ "$TARGET_PW" != "0x140009" ]; then
      TSLOT=$(slot_of_enum "$TARGET_PW")
      backup_slot "$TSLOT" || echo "  ⚠ 备份 slot$TSLOT 失败"
    fi
  fi
  # ★ 10-17：预览不写槽、不备份 —— 画面完全由 A2 直推决定，槽只在 commit 落盘时写。
  #   省掉 7×prefman set + 7×prefman get（≈0.4s），浏览过程也不改 eMMC 侧数据。
  if [ "$UI_REQUEST" = 1 ] && [ "$FILMLAB_SAVE" != 1 ]; then
    :
  else
  backup_apply_slot || { echo "REJECT: cannot back up slot $SLOT"; exit 1; }
  # ★ 2026-11-14：两条分支合成一条。原来 CLI 那半边是七行裸 set_r，不接返回值
  #   ⇒ 写槽失败照样往下走：画面被直推改了、槽里却是旧值，SAVE=1 时还会把
  #   这份不一致 save 进 eMMC。UI 那半边一直是链式判失败的，CLI 漏了。
  set_r 0 $SLOT "$V0" && set_r 1 $SLOT "$V1" && set_r 2 $SLOT "$V2" &&
    set_r 3 $SLOT "$V3" && set_r 4 $SLOT "$V4" && set_r 5 $SLOT "$V5" &&
    set_r 6 $SLOT "$V6" || { echo "REJECT: slot write failed"; exit 1; }
  tm "wr_slot"
  fi
  # v2: 白平衡不由配方控制，相机保持自动 WB（见 recipes.json 的 _note）
  # ★ 落盘（2026-10-08 实测必需）：只 set 不 save ⇒ 相机重启后槽位回退到旧值。
  #   FILMLAB_SAVE=0 可关掉（跑批量试验时省 eMMC 写入）。
  if [ "$FILMLAB_SAVE" = "1" ] && [ "$UI_REQUEST" != 1 ]; then
    prefman save 0 >/dev/null 2>&1
    sync
    SAVED="saved"
  else
    SAVED="not-saved"
  fi
  # ③ PW 直推（2026-10-09 新链路；FILMLAB_PW=1 时启用——pwcalib.sh 校准后开）
  PWSTAT="off"
  if [ "$FILMLAB_PW" = "1" ]; then
    [ "$UI_REQUEST" != 1 ] || echo 'NXUI_STAGE send'
    if pw_direct "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6" --yes; then
      PWSTAT="direct"
    else
      PWSTAT="failed"
    fi
  fi
  tm "pw_direct"
  # A2 commit writes runtime field 10 (= CUSTOM1), regardless of the selected
  # field. Restore the intended enum *after* sending, including on send failure.
  # ★ 10-17 快路径：A2 提交位已经把运行时档位切到 CUSTOM1。
  #   preview（不落盘）的语义就是"停在 CUSTOM1 看效果" ⇒ 完全跳过档位通道（0 次 st，
  #   省 2.5~3.9s）。commit 才把档位还回打开面板时那一档（TARGET_PW，来自 nxui 缓存）；
  #   目标本来就是 CUSTOM1 时同样跳过。发送失败仍走原路径自证。
  if [ "$UI_REQUEST" = 1 ] && [ "$FILMLAB_SAVE" != 1 ]; then
    RELOAD="already"
  elif [ "$TARGET_PW" = "0x140009" ] && [ "$PWSTAT" = "direct" ]; then
    [ "$UI_REQUEST" != 1 ] || echo 'NXUI_STAGE restore'
    RELOAD="already"
  else
    [ "$UI_REQUEST" != 1 ] || echo 'NXUI_STAGE restore'
    [ "$TARGET_PW" = "0x140009" ] || rm -f "$PW_CACHE"
    # commit 的 A2 发送成功后运行时档位必为 CUSTOM1 ⇒ 传进去省一次 getusr
    if [ "$PWSTAT" = "direct" ]; then
      pw_force_reload "$TARGET_PW" "0x140009"
    else
      pw_force_reload "$TARGET_PW"
    fi
  fi
  tm "reload"
  if [ "$UI_REQUEST" = 1 ] && [ "$PWSTAT" = failed ]; then
    echo "REJECT: PW backend failed (target=$TARGET_PW reload=$RELOAD)"
    exit 1
  fi
  # 旧触发（切拍摄模式）—— 2026-10-08 证伪，默认关闭；FILMLAB_MODE=1 才跑
  RELOAD2="off"
  [ "$FILMLAB_MODE" = "1" ] && trigger_reload
  if [ "$UI_REQUEST" = 1 ]; then
    case "$RELOAD" in *VERIFY-FAIL*) echo "REJECT: VERIFY-FAIL"; exit 1 ;; esac
    if [ "$FILMLAB_SAVE" = 1 ]; then
      prefman save 0 >/dev/null 2>&1 || { echo "REJECT: save failed"; exit 1; }
      sync
      SAVED="saved"
    fi
  fi
  printf '%s\n' "$REC" > "${PW_CACHE%/*}/current" 2>/dev/null
  log "apply $REC -> slot$SLOT enum$ENUM reload=$RELOAD mode=$RELOAD2 pw=$PWSTAT pre=${PREENTER:-none} $SAVED"
  # ★ --fast 出口（10-10）：菜单路径 —— 只回一行结果，不做回读/判据（那 ~15 个进程省掉）
  if [ "$FAST" = "1" ]; then
    echo "✓ $REC -> slot$SLOT  (reload=$RELOAD pw=$PWSTAT $SAVED)"
    case "$RELOAD" in *VERIFY-FAIL*) echo "  ★★ ② 通道自证失败：enum 未落到目标槽";; esac
    exit 0
  fi
  echo "  已写入($SAVED):"
  echo "  R=$(get_r 0 $SLOT) G=$(get_r 1 $SLOT) B=$(get_r 2 $SLOT) HUE=$(get_r 3 $SLOT) SAT=$(get_r 4 $SLOT) SHARP=$(get_r 5 $SLOT) CON=$(get_r 6 $SLOT)"
  echo "  PW_TYPE  = $(st cap capdtm getusr 20 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  echo "  通道: ①存储=已写  ②选择=$RELOAD  模式触发=$RELOAD2"
  case "$RELOAD" in *VERIFY-FAIL*) echo "  ★★ 自证失败：切完回读不等于目标（② 通道没落到目标槽）";; esac
  # ★★ 客观判据：ISP 手上的 7 维到底是不是这个槽的值
  check_isp_pw "" $SLOT
  case "$ISP_SYNC" in
    yes) echo "  ★ ISP 已按本配方渲染 ⇒ 画面应当就是配方效果。" ;;
    no)
      echo "  ★★ 画面**不会**变（① ② 两条通道不搬参数）。"
      if [ "$FILMLAB_PW" != "1" ]; then
        echo "     ⇒ 两个选择："
        echo "       a) 人工（保底，已验证）：画面向导 → 选中「自定义1」（全 7 维）"
        echo "       b) 自动：置 FILMLAB_PW=1 ⇒ A2 全 7 维直推（0x134..0x13B 原始值）"
      else
        echo "     ⇒ ③ 直推已开（A2 全 7 维）但 ISP 未跟上："
        echo "        · 重跑一次 pwpush <recipe> --yes；或看 pwsend 输出 rc"
        echo "        · 或人工恢复：画面向导 → 选中「自定义1」"
      fi ;;
    *) echo "  ★ 判据不可用，无法自动确认。" ;;
  esac
  echo "  相机画面向导栏位: enum $ENUM / slot $SLOT"
  ;;

#---------------------------------------------------------------
quick)
  # 只切风格，零prefman 写入（槽已预写好时用）
  [ -z "$REC" ] && { echo "用法: quick <recipe>  （槽已在preset 里）"; exit 1; }
  P=$(/opt/usr/nx-ks/busybox awk -v r="\"$REC\":" '/"presets"/{p=1} p && $0 ~ r {print; exit}' $RECIPE 2>/dev/null)
  SLOT=$(echo "$P" | sed -n 's/.*"slot1\?\([0-9]\+\)".*/\1/p')
  [ -z "$SLOT" ] && SLOT=$(echo "$P" | sed -n 's/.*"slot\([0-9]\+\)".*/\1/p')
  if [ -z "$SLOT" ]; then echo "配方 '$REC' 不在 preset 段，请用 apply"; exit 1; fi
  ENUM=$(enum_of_slot $SLOT)
  pw_force_reload $(printf "0x%06x" $((0x140000 + ENUM)))
  echo "quick: $REC -> slot $SLOT enum $ENUM (reload=$RELOAD)  PW_TYPE=$(st cap capdtm getusr 20 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  ;;

#---------------------------------------------------------------

#---------------------------------------------------------------
dump)
  if [ -n "$SLOT" ]; then
    echo "slot $SLOT: R=$(get_r 0 $SLOT) G=$(get_r 1 $SLOT) B=$(get_r 2 $SLOT) HUE=$(get_r 3 $SLOT) SAT=$(get_r 4 $SLOT) SHARP=$(get_r 5 $SLOT) CON=$(get_r 6 $SLOT)"
  else
    for S in 0 1 2 3 4 5 6 7 8 9 10 11 12; do
      printf "slot %-3s R=%-5s G=%-5s B=%-5s HUE=%-4s SAT=%-4s SHARP=%-4s CON=%-4s\n" $S \
        "$(get_r 0 $S)" "$(get_r 1 $S)" "$(get_r 2 $S)" "$(get_r 3 $S)" \
        "$(get_r 4 $S)" "$(get_r 5 $S)" "$(get_r 6 $S)"
    done
  fi
  ;;

#---------------------------------------------------------------
#---------------------------------------------------------------
wb)
  # 单独设置白平衡（不动 PW）
  K=$2; A=$3; B=$4; MODE=${5:-manual}
  [ -z "$K" ] && { echo "用法: wb <K> <tint_a> <tint_b> [manual|auto|keep]"; exit 1; }
  [ -z "$A" ] && A=$TINT_NEUTRAL_A
  [ -z "$B" ] && B=$TINT_NEUTRAL_B
  set_wb "$K" "$A" "$B" "$MODE"
  echo "WB 已设置:"
  echo "  PW_TYPE  = $(st cap capdtm getusr 20 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  ;;

#---------------------------------------------------------------
wbdump)
  echo "=== WB 段完整状态 ==="
  printf "  %-34s %s\n" "WB_TYPE (0xa390)" "$(get_wb_type)"
  printf "  %-34s %s\n" "WB_K_VALUE (0xa394)" "$(get_wb)"
  printf "  %-34s %s\n" "WB_K_BA (0xa3c0)" "$(get_tint_at "$WB_MANUAL_BA")"
  printf "  %-34s %s\n" "WB_CUSTOM_BA (0xa3bc)" "$(get_tint_at "$WB_CUSTOM_BA")"
  printf "  %-34s %s\n" "CWB_RED (0xa3c4)" "$(prefman get 0 0x0a3c4 l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p')"
  printf "  %-34s %s\n" "CWB_GREEN (0xa3c8)" "$(prefman get 0 0x0a3c8 l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p')"
  printf "  %-34s %s\n" "CWB_BLUE (0xa3cc)" "$(prefman get 0 0x0a3cc l 2>/dev/null | tr -d '\r' | sed -n 's/.*value = \([-0-9]*\).*/\1/p')"
  printf "  %-34s %s\n" "setusr 6 (WB 模式)" "$(st cap capdtm getusr 6 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  ;;

#---------------------------------------------------------------
preset)
  # 把配方写进指定槽（默认 9），用于预置 3 个可见槽
  if [ -f /usr/lib/libnx500_native_features.so ]; then
    [ -r "$D/reframe-color-check.sh" ] || { echo "REJECT: missing $D/reframe-color-check.sh"; exit 1; }
    sh "$D/reframe-color-check.sh" || exit 1
  fi
  R=$2; T=$3
  [ -z "$R" ] && { echo "用法: preset <recipe> [slot]"; exit 1; }
  [ -z "$T" ] && T=9
  ok_slot "$T" || { echo "拒绝：slot $T 不是 UI 可见槽（只允许 9/10/11）。"; exit 1; }
  pw_lock || exit 1
  LINE=$(jline "$R")
  OIFS="$IFS"; IFS='|'
  # shellcheck disable=SC2086
  set -- $LINE
  IFS="$OIFS"
  V0=$1; V1=$2; V2=$3; V3=$4; V4=$5; V5=$6; V6=$7
  case "" in
    $V0|$V1|$V2|$V3|$V4|$V5|$V6) echo "REJECT: missing recipe values for '$R'"; exit 1 ;;
  esac
  VALUE_PARAM=0
  for VALUE in "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6"; do
    case "$VALUE" in ''|*[!0-9]*) echo "REJECT: nonnumeric recipe value"; exit 1 ;; esac
    VALUE_MAX=20; [ "$VALUE_PARAM" -lt 3 ] && VALUE_MAX=200
    [ "$VALUE" -le "$VALUE_MAX" ] || { echo "REJECT: recipe value out of range"; exit 1; }
    VALUE_PARAM=$((VALUE_PARAM + 1))
  done
  backup_slot "$T" || { echo "REJECT: cannot back up slot $T"; exit 1; }
  set_r 0 "$T" "$V0" && set_r 1 "$T" "$V1" && set_r 2 "$T" "$V2" &&
    set_r 3 "$T" "$V3" && set_r 4 "$T" "$V4" && set_r 5 "$T" "$V5" &&
    set_r 6 "$T" "$V6" || { echo "REJECT: slot write failed"; exit 1; }
  echo "预设 $R -> slot $T:
    R=$(get_r 0 $T) G=$(get_r 1 $T) B=$(get_r 2 $T) HUE=$(get_r 3 $T) SAT=$(get_r 4 $T) SHARP=$(get_r 5 $T) CON=$(get_r 6 $T)"
  echo "  提示：现在可在机身 UI 上选对应的『自定义』槽查看"
  ;;

#---------------------------------------------------------------
reset)
  # 把全部 14 个槽恢复出厂中性
  # ★★★ 必须包含 slot 12（CUSTOM_4）★★★
  #   2026-10-04：slot 12 残留 R=240 G=240 B=40（黄绿）导致相机"拍完照片后台卡、
  #   照片删不掉"，只有 reset 能救 —— 而当时的循环只到 11，漏了它。
  #   写 slot 12 很容易发生（preset <recipe> 12），UI 又看不见，查不出来。
  for s in 0 1 2 3 4 5 6 7 8 9 10 11 12; do
    set_r 0 $s 100; set_r 1 $s 100; set_r 2 $s 100
    set_r 3 $s 10;  set_r 4 $s 10;  set_r 5 $s 10;  set_r 6 $s 10
  done
  # ★ 先离开再回来，制造一次真实跳变。
  #   ★ 不能连续两次都写 0x140000 —— 第二次是同值空操作，借道也借不动。
  #   先切到 CUSTOM_1(0x140009)，再让 pw_force_reload 切回 STANDARD。
  st cap capdtm setusr 20 0x140009 >/dev/null 2>&1
  $BB sleep 1
  pw_force_reload 0x140000
  # 读回验证：任何一槽不中性就报出来（不要静默成功）
  BAD=0
  i=0
  while [ $i -le 6 ]; do
    s=0
    while [ $s -le 12 ]; do
      case $i in 0|1|2) OK=100;; *) OK=10;; esac
      V=$(get_r $i $s)
      case "$V" in
        $OK|"$OK (*)"|"") ;;
        *) echo "  ★ 未恢复 dim$i slot$s =$V (期望 $OK)"; BAD=$((BAD+1));;
      esac
      s=$((s+1))
    done
    i=$((i+1))
  done
  [ $BAD -eq 0 ] && echo "  ✓14 槽全部已核对为中性" || echo "  ★仍有 $BAD 处异常"
  echo "当前 PW_TYPE = $(st cap capdtm getusr 20 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  ;;

#---------------------------------------------------------------
# ★ gui / quit 已于 2026-10-05 移除（X11 全屏 720x480 在单核机上吃满 CPU，
#   点一下整机卡死；flab_ui.sh 已删除）。
#   交互入口只剩 mod_gui（菜单页由 mkgui 生成）+ 机身键 cycle。
#   配方选择一律走 mod_gui，不要试图恢复 X11 方案。
#  ;;

#---------------------------------------------------------------
cycle)
  # ★ 轮换到下一个配方（为机身按键设计，零界面、零 X11）
  # ★★ 与 apply 一样：永远写 slot 9（UI「自定义1」），位置恒定 → 真正的一键
  # 状态文件记录当前索引。★ 2026-11-13 起在 tmpfs。
  #   重启后归零是有意的：slot 9 的 PW 值会留着，但游标从头开始只是顺序错位，
  #   不会写错数据；而把它留在 SD 上，每次按 S1 都在重写同名小文件。
  if [ -f /usr/lib/libnx500_native_features.so ]; then
    [ -r "$D/reframe-color-check.sh" ] || { echo "REJECT: missing $D/reframe-color-check.sh"; exit 1; }
    sh "$D/reframe-color-check.sh" || exit 1
  fi
  pw_lock || exit 1
  ST=$(nx_ram filmlab)/cur.idx
  N=$(jlist | grep -c .)
  [ -z "$N" ] || [ "$N" -lt 1 ] && { echo "配方库为空"; exit 1; }
  CUR=0
  [ -f "$ST" ] && CUR=$(cat $ST 2>/dev/null)
  case "$CUR" in ""|*[!0-9]*) CUR=0 ;; esac
  NEXT=$(( (CUR + 1) % N ))
  # 取第 NEXT 个配方名
  KEY=$(jlist | sed -n "$((NEXT+1))p")
  [ -z "$KEY" ] && { echo "取配方名失败"; exit 1; }
  LINE=$(jline "$KEY")
  OIFS="$IFS"; IFS='|'
  # shellcheck disable=SC2086
  set -- $LINE
  IFS="$OIFS"
  V0=$1; V1=$2; V2=$3; V3=$4; V4=$5; V5=$6; V6=$7
  case "" in
    $V0|$V1|$V2|$V3|$V4|$V5|$V6) echo "REJECT: missing recipe values for '$KEY'"; exit 1 ;;
  esac
  VALUE_PARAM=0
  for VALUE in "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6"; do
    case "$VALUE" in ''|*[!0-9]*) echo "REJECT: nonnumeric recipe value"; exit 1 ;; esac
    VALUE_MAX=20; [ "$VALUE_PARAM" -lt 3 ] && VALUE_MAX=200
    [ "$VALUE" -le "$VALUE_MAX" ] || { echo "REJECT: recipe value out of range"; exit 1; }
    VALUE_PARAM=$((VALUE_PARAM + 1))
  done
  # 固定写 slot 9（UI 上的自定义1），保证"当前选中项"固定
  SLOT=9
  ENUM=$(enum_of_slot $SLOT)
  backup_slot "$SLOT" || { echo "REJECT: cannot back up slot $SLOT"; exit 1; }
  set_r 0 $SLOT "$V0" && set_r 1 $SLOT "$V1" && set_r 2 $SLOT "$V2" &&
    set_r 3 $SLOT "$V3" && set_r 4 $SLOT "$V4" && set_r 5 $SLOT "$V5" &&
    set_r 6 $SLOT "$V6" || { echo "REJECT: slot write failed"; exit 1; }
  if [ "$FILMLAB_PW" = "1" ]; then
    pw_preenter_custom1 && pw_direct "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6" --yes || true
  fi
  # ★ 同样必须强制重读：cycle 恒定写 slot 9，enum 永远是 9，
  #   旧代码的 setusr 20 <9> 在第二次按 S1 时是同值空操作 → 按了没反应。
  pw_force_reload $(printf "0x%06x" $((0x140000 + ENUM)))
  echo $NEXT > $ST
  NTH=$((NEXT+1))
  echo "[$NTH/$N] $(jlabel "$KEY")  (key=$KEY, reload=$RELOAD)"
  log "cycle -> [$NTH/$N] $KEY reload=$RELOAD"
  ;;

slots)
  echo "=== 槽位映射 ==="
  echo "slot 9 = 0x140009  UI 自定义1  可见  ← FilmLab 主用"
  echo "slot 10= 0x14000a  UI 自定义2  可见"
  echo "slot 11= 0x14000c  UI 自定义3  可见   ★ enum 与 slot 错位 1"
  echo "slot 12= —               隐藏  ★ CUSTOM_4 在 prefman 存在但 UI 不显示"
  echo "                          ★ 已禁止写入：脏数据会污染整机状态"
  echo "                          ★ 修复请跑 filmlab.sh reset（它会清到 slot 12）"
  echo
  echo "当前 PW_TYPE = $(st cap capdtm getusr 20 2>/dev/null | tr -d '\r' | sed -n 's/.*UserData is \(.*\)/\1/p')"
  ;;

#---------------------------------------------------------------
check)
  # ★★ 客观判据（只读）：ISP 手上那 7 维 vs prefman 槽位值
  #   这是"参数到底有没有进 ISP"的唯一可信判据（不是回读 prefman，也不是看 enum 回显）
  echo "=== FilmLab 参数通道判据 ==="
  check_isp_pw "" ${2:-9}
  ;;

#---------------------------------------------------------------
pwvar)
  # ⛔ 已作废：capdtm setvar 写 PW 运行时变量（varlist 下标 ≠ setvar id，且盲试会写死
  #    p7 capture 服务）。2026-10-08 上机实测证伪，2026-10-09 移除探测代码。
  echo "⛔ pwvar 已作废（setvar 通道实测不通，且盲试有写死 ISP 的风险）。"
  echo "   请改用: filmlab.sh check   —— 只读判据，直接告诉你参数有没有进 ISP。"
  ;;

#---------------------------------------------------------------
reload)
  # ★ 只重触发、不写配方：把「当前 slot$SLOT 的值」重新推一遍
  #   用途：配方的存储值没变，但画面没跟上时，不必再点一次配方（省一次 prefman 写）
  SLOT=9
  ENUM=$(enum_of_slot $SLOT)
  V0=$(get_r 0 $SLOT); V1=$(get_r 1 $SLOT); V2=$(get_r 2 $SLOT)
  V3=$(get_r 3 $SLOT); V4=$(get_r 4 $SLOT); V5=$(get_r 5 $SLOT); V6=$(get_r 6 $SLOT)
  case "" in
    $V0|$V1|$V2|$V3|$V4|$V5|$V6)
      echo "★ 拒绝：slot $SLOT 有字段读不到（PW 段可能被写坏）⇒ 先跑 filmlab.sh dump $SLOT 自查"
      exit 1 ;;
  esac
  pw_force_reload $(printf "0x%06x" $((0x140000 + ENUM)))
  RELOAD2="off"
  [ "$FILMLAB_MODE" = "1" ] && trigger_reload
  echo "reload: slot$SLOT = $V0/$V1/$V2/$V3/$V4/$V5/$V6"
  echo "  ② 选择=$RELOAD  模式触发=$RELOAD2"
  check_isp_pw "" $SLOT
  log "reload slot$SLOT reload=$RELOAD isp=$ISP_SYNC"
  ;;

#---------------------------------------------------------------
pwpush)
  if [ "$SLOT" = "--yes" ] && [ -f /usr/lib/libnx500_native_features.so ]; then
    [ -r "$D/reframe-color-check.sh" ] || { echo "REJECT: missing $D/reframe-color-check.sh"; exit 1; }
    sh "$D/reframe-color-check.sh" || exit 1
  fi
  # ★ ③ PW 直推（2026-10-09，ATTR_BUS_MCB 通道）：把配方的 7 维送进 ISP PW 引擎
  #   用法: pwpush <recipe> [--yes]      —— 默认 dry-run；--yes 真发
  #   前置: pwsend.arm 已部署；pwcalib.sh 校准完成后 PWID_* 为实测值
  #   ★ 这是「一键滤镜」的直推步骤本体；apply 在 FILMLAB_PW=1 时会自动调用它。
  [ -z "$REC" ] && { echo "用法: pwpush <recipe> [--yes]（默认 dry-run）"; exit 1; }
  V0=$(jval $REC R_COLOR);   V1=$(jval $REC G_COLOR);    V2=$(jval $REC B_COLOR)
  V3=$(jval $REC HUE);       V4=$(jval $REC SATURATION)
  V5=$(jval $REC SHARPNESS); V6=$(jval $REC CONTRAST)
  case "" in
    $V0|$V1|$V2|$V3|$V4|$V5|$V6)
      echo "★ 拒绝：配方 '$REC' 字段读不到（先 filmlab.sh list 自查）"; exit 1 ;;
  esac
  echo "pwpush '$REC' => R/G/B=$V0/$V1/$V2 HUE=$V3 SAT=$V4 SHARP=$V5 CON=$V6"
  if [ "$SLOT" = "--yes" ]; then
    pw_preenter_custom1 || exit 1
    pw_direct "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6" --yes || exit 1
  else
    echo "（dry-run；加 --yes 真发）"
    pw_direct "$V0" "$V1" "$V2" "$V3" "$V4" "$V5" "$V6"
  fi
  echo "  （校验请跑 filmlab.sh check）"
  ;;

#---------------------------------------------------------------
mkgui)
  # ★ 从 SD 卡配方库生成 mod_gui 菜单页（2026-10-10 提速版）
  #   提速三招（把 ~60 次 fork 压到 ~4 次 —— 这是"菜单弹出 2 秒多"的头号来源）：
  #     ① 干掉冗余的 jlist 预扫：TOTAL 直接用配方表行数，不再数两遍
  #     ② 按钮生成改【单个 awk】：原来每行 fork 3 次（echo|tr|sed）× 18 行 = 54 次
  #     ③ 菜单/配方表【带缓存】：源没变就直接退出（重复开菜单 / 翻页回看 ≈ 0 成本）
  #   分页版：每页 18 个 + 上/下页 + 返回/取消 = 22（mod_gui 上限）
  #   页状态 /mnt/mmc/filmlab/page.idx；翻页用 filmlab_page.sh
  OUT=/opt/usr/nx-ks/gui_filmlab1b.NX500
  PERPAGE=18                   # 每页配方数（同步：flab.py / filmlab_page.sh）
  NXRAM=$(nx_ram filmlab)
  ST=$NXRAM/cur.idx            # 当前配方索引（打 ★）—— tmpfs
  PG=$NXRAM/page.idx           # ★ 页状态（0 基）—— tmpfs
  TBL=$LAB/recipes.txt         # 扁平配方表：export / mkgui / recipelib 三方共享的契约文件，
                               #   ★ 必须留在 SD 同一路径，不能各自放 tmpfs
                               #   好在它只在 recipes.json 内容变了才重建（下面有 md5 判断）
  SIGF=$OUT.sig                # ★ 输入指纹（上次生成时的快照）—— ext4，不受影响
  TMD5F=$TBL.md5               # ★ 配方表指纹

  # ---- 输入指纹：用【内容哈希】，不用 mtime ----
  #   ★ 踩坑记录：初版用 `[ "$PG" -ot "$OUT" ]` 判缓存 —— 在机上时灵时不灵。
  #     真因：/opt/usr 是 ext4、SD 卡是 exFAT，两侧 mtime 粒度不同 ⇒ page.idx 与成品
  #     会判成"同秒"（-ot 为假）⇒ 每次都全量重建。内容哈希是确定的，与文件系统无关。
  RMD5=$($BB md5sum "$RECIPE" 2>/dev/null); RMD5=${RMD5%% *}
  CUR=0;  [ -f "$ST" ] && read -r CUR  < "$ST"  2>/dev/null
  PAGE=0; [ -f "$PG" ] && read -r PAGE < "$PG" 2>/dev/null
  case "$CUR"  in ""|*[!0-9]*) CUR=0  ;; esac
  case "$PAGE" in ""|*[!0-9]*) PAGE=0 ;; esac

  # ---- 配方表：RECIPE 内容变了才重建（原子替换，绝不留半成品）----
  TMD5=""
  [ -f "$TMD5F" ] && read -r TMD5 < "$TMD5F" 2>/dev/null
  if [ ! -s "$TBL" ] || [ "$RMD5" != "$TMD5" ]; then
    TABLE_TMP=$TBL.$$.tmp
    jtable > "$TABLE_TMP" 2>/dev/null
    if [ -s "$TABLE_TMP" ]; then
      nx_swap "$TABLE_TMP" "$TBL" || { rm -f "$TABLE_TMP"; exit 1; }
      if command -v nx_put_str >/dev/null 2>&1; then
        nx_put_str "$RMD5" "$TMD5F" || printf '%s\n' "$RMD5" > "$TMD5F"
      else
        printf '%s\n' "$RMD5" > "$TMD5F"
      fi
    else
      rm -f "$TABLE_TMP"
    fi
  fi
  [ -s "$TBL" ] || { echo "mkgui: 配方库为空（表为空），保持原菜单不动"; exit 1; }

  TOTAL=$($BB grep -c . "$TBL" 2>/dev/null)
  case "$TOTAL" in ""|*[!0-9]*) TOTAL=0 ;; esac
  [ "$TOTAL" -lt 1 ] && { echo "mkgui: 配方库为空，保持原菜单不动"; exit 1; }
  PAGES=$(( (TOTAL + PERPAGE - 1) / PERPAGE ))
  [ "$PAGES" -lt 1 ] && PAGES=1
  [ "$PAGE" -ge "$PAGES" ] && PAGE=$((PAGES - 1))   # 越界归一（删配方后页数变少）
  printf '%s\n' "$PAGE" > $PG
  START=$((PAGE * PERPAGE))
  # 本页按钮数（纯算术，不额外 fork）
  N=$((TOTAL - START)); [ "$N" -gt "$PERPAGE" ] && N=$PERPAGE; [ "$N" -lt 0 ] && N=0

  # ---- 菜单缓存（★ 关键提速）：输入指纹一致 ⇒ 直接复用，不重建不写盘 ----
  SIG="$RMD5 $PAGE $CUR"
  OLD=""
  [ -f "$SIGF" ] && read -r OLD < "$SIGF" 2>/dev/null
  if [ -s "$OUT" ] && [ -n "$OLD" ] && [ "$OLD" = "$SIG" ]; then
    echo "mkgui: 菜单已是最新（缓存命中），跳过重建"
    exit 0
  fi

  #先写头部（务必 LF 行尾 —— CRLF 会让 mod_gui 解析失败）
  OUT_TMP="$OUT.$$.tmp"
  {
    echo "#====================================================================="
    echo "# gui_filmlab1b.NX500 —— FilmLab 一键配方（由filmlab.sh mkgui 自动生成）"
    echo "#   第 $((PAGE+1))/$PAGES 页（每页 $PERPAGE 个；配方库共 $TOTAL 个）"
    echo "#====================================================================="
    echo "# ★ 本文件是生成物，不要手改。改配方请编辑 SD卡 filmlab/recipes.json"
    echo "#   然后重新打开 mod_gui（或 telnet 执行 filmlab.sh mkgui）"
    echo "#格式：button|标签|命令"
    echo ""
  } > "$OUT_TMP"

  # ★ 单个 awk 生成本页按钮（原来每行 fork 3 次，18 行 = 54 次；这里 1 次）
  #   标签剥离 引号/逗号/CR/竖线（竖线会破坏 mod_gui 解析）；当前配方打 ★
  "$BB" awk -F'|' -v start="$START" -v per="$PERPAGE" -v cur="$CUR" '
    NR <= start { next }
    NR >  start + per { exit }
    {
      k = $1; if (k == "") next
      l = $2; if (l == "") l = k
      gsub(/["\r,|]/, "", l)
      if (start + n == cur) l = "★ " l
      n++
      printf "button|%s|/opt/usr/nx-ks/filmlab.sh apply %s --fast\n", l, k
    }
  ' "$TBL" >> "$OUT_TMP"

  {
    echo ""
    if [ "$PAGES" -gt 1 ]; then
      echo "button|◀ 上页$((PAGE+1))/$PAGES|/opt/usr/nx-ks/filmlab_page.sh prev"
      echo "button|▶ 下页$((PAGE+1))/$PAGES|/opt/usr/nx-ks/filmlab_page.sh next"
    fi
    echo "button|返回|@/opt/usr/nx-ks/gui_filmlab.NX500"
    echo "button|取消|/opt/usr/nx-ks/gui_exit.sh"
  } >> "$OUT_TMP"

  # ★ 原子替换：mod_gui 只会看到完整菜单文件，绝不读到半成品
  mv -f "$OUT_TMP" "$OUT" || { rm -f "$OUT_TMP"; exit 1; }
  # ★ 记录本次生成所用的输入指纹（下次比对；内容哈希，跨文件系统可靠）
  printf '%s\n' "$SIG" > "$SIGF"

  echo "mkgui: 已生成 $OUT — 第 $((PAGE+1))/$PAGES 页，$N 个配方按钮（配方库共 $TOTAL 个）"
  log "mkgui -> page $((PAGE+1))/$PAGES, $N buttons (of $TOTAL)"
  ;;

#---------------------------------------------------------------
export)
  # ★ 从 SD 卡 JSON 导出扁平配方表，给机内 UI 程序（nxfilmui.arm）读。
  #   nxfilmui 不解析 JSON（相机上也没有 jq），只读纯文本：
  #     key|label|R|G|B|HUE|SAT|SHARP|CON
  #   ★ 2026-10-09 优化：改用 jtable（单 awk 进程）——35 配方从 ~90s 降到 <1s。
  #   ★ 2026-10-25 守卫：label 空 ⇒ 直接判失败、保留原表不动。
  #     踩坑：recipes.json 被外部工具重排成 json.dump(indent=2)+CRLF 后，旧 jtable
  #     只能抓到 key，生成全 `key||||||||` 的表；nxui 的 nx_load_recipes 见空 label
  #     就 all-or-nothing 拒载（日志 "empty label"、READY recipes=0）⇒ 面板配方全空。
  #     坏表写盘比不写盘更糟，所以这里宁可失败也不落地。
  OUT=$LAB/recipes.txt
  TMP=$OUT.$$.tmp
  jtable > $TMP
  N=$(grep -c . $TMP 2>/dev/null)
  case "$N" in ""|*[!0-9]*) N=0 ;; esac
  EMPTY=0
  [ "$N" -gt 0 ] && EMPTY=$($BB awk -F'|' '$2 == "" { n++ } END { print n + 0 }' "$TMP" 2>/dev/null)
  case "$EMPTY" in ""|*[!0-9]*) EMPTY=0 ;; esac
  if [ "$N" -gt 0 ] && [ "$EMPTY" -eq 0 ]; then
    nx_swap "$TMP" "$OUT" || { rm -f "$TMP"; echo "export: cannot update $OUT"; exit 1; }
    echo "export: 已生成 $OUT — $N 个配方"
  else
    rm -f $TMP
    if [ "$EMPTY" -gt 0 ]; then
      echo "export: 拒绝写入 —— $EMPTY/$N 行 label 为空，配方库排版可疑（应为 LF、key 4 空格 / 字段 8 空格）"
      echo "        recipes.json 若被 json.dump(indent=2) 或 Windows CRLF 重写过，请用 test_server/filmlab/flab.py 重新保存"
    else
      echo "export: 生成失败（配方库空或格式异常），保持原$OUT 不变"
    fi
    exit 1
  fi
  ;;

#---------------------------------------------------------------
lib)
  # 配方库的机内增删排序（recipes.json 块级手术 + 自动 export）。
  # 实现独立成 recipelib.sh：filmlab.sh 是整条 PW 链的入口，不值得为库管理
  # 在这里塞 200 行 awk；两边都改的风险也比多一个文件高得多。
  # 用法：filmlab.sh lib list|move <key> up|down|top|del <key>|verify|backup|restore <f>
  shift
  exec sh /opt/usr/nx-ks/recipelib.sh "$@"
  ;;

#---------------------------------------------------------------
*)
  echo "filmlab-apply.sh — FilmLab SD 卡配方引擎"
  echo
  echo "  list              列出 SD 卡全部配方"
  echo "  show <recipe>     查看配方内容"
  echo "  apply <recipe> [slot] [--fast]   默认跟随当前画面向导栏位，应用配方"
  echo "  preview <recipe> [slot]         保持当前栏位即时预览，不保存到闪存"
  echo "  commit <recipe> [slot]          应用并保存当前栏位"
  echo "  quick <recipe>    只切风格（零写入，槽需已预写）"
  echo "  preset            预写 3 个可见槽并 save"
  echo "  dump [slot]       读回槽位值"
  echo "  slots             槽位映射表"
  echo "  wb <K> <a> <b> [manual|auto|keep]   单独设白平衡"
  echo "  wbdump            WB 段完整状态"
  echo "  preset <recipe> [slot]     预写一个槽（供 UI 零延迟选）"
  echo "  reset             全部槽位恢复出厂中性"
  echo "  mkgui             ★ 从 SD 卡配方库生成 mod_gui 菜单页（打开 mod_gui 时自动跑）"
  echo "  export            ★ 导出 recipes.txt（给机内 UI 程序读）"
  echo "  lib list|move|del|verify|backup|restore   ★ 配方库机内增删排序（recipelib.sh）"
  echo "  cycle              轮换到下一个配方（绑机身键用，零界面）"
  echo "  check [slot]      ★ 客观判据（只读）：ISP 手上的 7 维 vs prefman 槽位值"
  echo "  reload            ★ 只重触发（不写配方）+ 打印判据 —— 配方没变但画面没跟上时用"
  echo "  pwpush <recipe> [--yes]  ★ ③ PW 直推（10-15 = A2 全 7 维）：七维原始值直进 ISP（默认 dry-run）"
  echo "  quit               关闭 X11 选择器（已弃用，X11 在单核机上会吃满 CPU）"
  echo
  echo "★ 生效通道：①prefman 存储 ②setusr 选择 ③【PW 直推（A2 全 7 维）】"
  echo "  ① ② 到不了 ISP；③ = A2 档位池直写 0x134..0x13B（R/G/B/HUE/SAT/SHARP/CON 全 7 维）【10-15 实测 PASS】"
  echo "  · 全 7 维进 ISP 的自动路 = A2（已刷、已验证）；官方画面向导（自定义1）仍为保底"
  echo "  · 置 FILMLAB_PW=1 ⇒ apply 即一键生效（自动直推全 7 维）"
  ;;

esac
