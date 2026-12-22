#!/bin/bash
# ============================================================
# NX-KS2 智能引导器 (本文件放 SD 卡根目录, 被相机自动执行)
#
# 触发链(不可改, 相机固件行为):
#   SD 根 info.tg -> nx_cs.adj(内容固定为 "shell script /mnt/mmc/install.sh")
#   -> 相机 dfmsd 检测到后自动执行 /mnt/mmc/install.sh(即本文件), 无需任何按键
#
# 自动分派(按是否已安装):
#   [ 未安装 ] bluetoothd.orig 不存在 -> 全量安装(仅首次装机)
#       与经典 NX-KS 相同: 挂载蓝牙开机钩子 + cp -ar scripts -> /opt/usr/nx-ks
#   [ 已安装 ] bluetoothd.orig 存在   -> 增量同步(日常更新走这里, 安全)
#       只做 cp -ar /mnt/mmc/scripts/* 覆盖 /opt/usr/nx-ks/ (只覆盖不删除)
#       绝不触碰 bluetoothd 钩子, 绝不删除相机上已装文件, 永不"卸载"
#       需要卸载请用相机菜单里的 uninstall.sh(手动确认, 不会误触)
#
# 每次执行后只清理 SD 卡根的 3 个触发文件(info.tg / nx_cs.adj / 本脚本),
# SD 卡上的 scripts/ 母本【保留】, 你随时能在电脑上查看/编辑。
#
# 日常更新三步走(已装机器):
#   1. 电脑上把最新 scripts/ 拷进 SD 卡
#   2. 把 info.tg + nx_cs.adj + 本文件(仓库根的最新版)也拷进 SD 卡根
#   3. 插卡 -> 相机自动增量同步 -> 弹窗提示 -> 自动重启, 拔卡即可
# 全程不需要重刷固件, 也不会误触发卸载。
#
# 注意: 本文件为仓库根 install.sh 的新版。旧版"二象性"install.sh
#       (装过再跑=卸载) 已废弃, 请勿再使用。
# ============================================================

# ---- 确保在拍照界面(LCD 输出), 否则尝试切换 ----
[[ $(echo $(st cap capdtm getusr MONITOROUT) | grep LCD) > ""  ]] || { $( st app disp lcd ) &&  sleep 1 ; }
[[ $(echo $(st cap capdtm getusr MONITOROUT) | grep LCD) > ""  ]] || exit

# ---- 固件版本校验: NX500 1.12 / NX1 1.41 ----
VEROK=0
IS_NX1=0
{ /bin/grep -q '^NX500$' /etc/version.info && /bin/grep -q '^1.12$' /etc/version.info; } && VEROK=1
if { /bin/grep -q '^NX1$' /etc/version.info && /bin/grep -q '^1.41$' /etc/version.info; }; then
    VEROK=1; IS_NX1=1
fi
if [ "$VEROK" != "1" ]; then
    [ -x /mnt/mmc/scripts/popup_timeout ] && /mnt/mmc/scripts/popup_timeout " [  固件版本不支持  ] " 2 &
    exit 1
fi

POPUP=/mnt/mmc/scripts/popup_timeout
[ -x "$POPUP" ] || POPUP=/opt/usr/nx-ks/popup_timeout
# ★ popup_timeout 不是 .sh 文件, 上面的 *.sh chmod 兜底覆盖不到它
#   而 SD 卡 FAT 挂载常丢可执行位 -> 这里单独补, 否则后面所有弹窗静默失败
chmod +x "$POPUP" 2>/dev/null

[ -r /mnt/mmc/scripts/payload-sync.sh ] || { echo 'ERR missing payload-sync.sh'; exit 1; }
sync_payload() {
    /bin/sh /mnt/mmc/scripts/payload-sync.sh "$1" "$2" || {
        mkdir -p /mnt/mmc/nx-ks 2>/dev/null
        echo "$(date 2>/dev/null) ERR payload sync failed: $1 -> $2" >> /mnt/mmc/nx-ks/install.log 2>/dev/null
        echo 'ERR payload sync failed; installation incomplete'
        [ -x "$POPUP" ] && "$POPUP" " [ 错误: 同步失败 ] " 4
        exit 1
    }
}
if [ ! -x /usr/sbin/bluetoothd.orig ]; then
    # ================= 全量安装(仅首次装机) =================
    "$POPUP" " [  正在安装...  ] " 4 &
    mount -o remount,rw / || {
        mkdir -p /mnt/mmc/nx-ks 2>/dev/null
        echo "$(date 2>/dev/null) ERR remount rw / failed" >> /mnt/mmc/nx-ks/install.log 2>/dev/null
        [ -x "$POPUP" ] && "$POPUP" " [ 错误: 根分区挂载失败 ] " 4
        exit 1
    }
    mv /usr/sbin/bluetoothd /usr/sbin/bluetoothd.orig || {
        mount -o remount,ro / 2>/dev/null
        [ -x "$POPUP" ] && "$POPUP" " [ 错误: 备份蓝牙失败 ] " 4
        exit 1
    }
    cat >/usr/sbin/bluetoothd << EOF
#!/bin/bash
if [ -x /opt/usr/nx-ks/init.sh ]; then
  /opt/usr/nx-ks/init.sh
fi
EOF
    chmod +x /usr/sbin/bluetoothd
    mount -o remount,ro /
    sleep 5
    mkdir -p /opt/usr/nx-ks
    sync_payload /mnt/mmc/scripts /opt/usr/nx-ks
    # 扩展载荷在包根的 metol-extensions/，不在 scripts/ 下。不投递的话
    # eyeaf-install.sh / nxwifi-rvf-install.sh 的默认载荷路径会落空。
    if [ -d /mnt/mmc/metol-extensions ]; then
        mkdir -p /opt/usr/nx-ks/metol-extensions
        sync_payload /mnt/mmc/metol-extensions /opt/usr/nx-ks/metol-extensions
    fi
    sync;sync;sync
    "$POPUP" " [ 安装完成 ] " 3
else
    # ================= 增量同步(日常更新, 安全) =================
    if [ ! -d /mnt/mmc/scripts ]; then
        "$POPUP" " [ 错误: SD 卡无 scripts/ ] " 3
        exit 1
    fi
    "$POPUP" " [  正在同步...  ] " 4 &
    # 停掉运行中的 web 遥控/键控进程, 保证覆盖后干净重启
    killall -q nx-remote-controller-daemon 2>/dev/null
    killall -q nx-hist 2>/dev/null
    killall -q nx-eshutter-sound 2>/dev/null
    killall -q onscreen_rc 2>/dev/null
    killall -q nx-input-injector 2>/dev/null
    killall -q xev-nx 2>/dev/null
    # SD 母本全量覆盖相机内部运行副本(只覆盖不删除, 幂等可重复执行)
    sync_payload /mnt/mmc/scripts /opt/usr/nx-ks
    if [ -d /mnt/mmc/metol-extensions ]; then
        mkdir -p /opt/usr/nx-ks/metol-extensions
        sync_payload /mnt/mmc/metol-extensions /opt/usr/nx-ks/metol-extensions
    fi
    sync;sync;sync
    "$POPUP" " [  同步完成  ] " 3
    sleep 1
fi

# ---- ★ 2026-11-28 清掉「远程保存」自启（唯一的删除例外）----
# 病根：gui_func 里的 `checkbox|远程保存|rem.sh` 一勾选，mod_gui 就把 rem.sh
#       复制成 /opt/usr/nx-ks/auto/rem.sh；keyscan 启动时跑 auto/*.sh ⇒
#       每次「蓝牙初始化/开机」都弹出 rem_gui（窗口标题 NX-MOD GUI，
#       REMOTE/USER/PASS 三行，没装 nx-netfs 时全是 not entered）。
#       1.15.10 的包里直接带了 auto/rem.sh，等于给所有新装机默认打开这个窗。
# 本段是 install.sh「只覆盖不删除」原则的**唯一例外**，只删这一个已知脚本：
#   菜单入口已从 gui_func 去掉，用户若真要用 nx-netfs，重新勾选会再生成它。
#   清理必须放在 cp -ar 之后 —— 否则 SD 卡母本里的旧 auto/rem.sh 又会被拷回来。
rm -f /opt/usr/nx-ks/auto/rem.sh
killall -q rem_gui 2>/dev/null

# ---- NX1 特判(两分支共用; 幂等) ----
if [ "$IS_NX1" = "1" ]; then
    [ -f /opt/usr/nx-ks/EV_EV.sh ] && mv -f /opt/usr/nx-ks/EV_EV.sh /opt/usr/nx-ks/EV_OK.sh
    [ -f /opt/usr/nx-ks/keyscan1 ]  && cp -f /opt/usr/nx-ks/keyscan1 /opt/usr/nx-ks/keyscan
fi

# ---- 补可执行位 (2026-10-05, 2026-10-06 修正) ----
# SD 卡上的文件来自 PC 拷贝, FAT/NTFS 挂载常丢可执行位 -> cp -ar 会原样保留 0644,
# 结果脚本在相机上直接 "Permission denied"。这里统一兜底, 幂等可重复执行。
#
# ★ 2026-10-06 修正: 原版只匹配 *.sh, 漏掉了大量【无扩展名】的可执行文件:
#   keyscan / mod_gui / popup_timeout / capdtm / thumb-cgi / push-cgi ...
#   这些才是装机后真正要跑的东西。漏 chmod => "装完了但没反应"。
#   现改为对 /opt/usr/nx-ks 下所有普通文件补位(chmod +x 对普通文件无害)。
for _d in /opt/usr/nx-ks /opt/usr/nx-ks/dropbear /opt/usr/nx-ks/nx-rc /opt/usr/nx-ks/nx-rc/thumb /opt/usr/nx-ks/dicam /opt/usr/nx-ks/nxui /opt/usr/nx-ks/lut \
          /opt/usr/nx-ks/nx-rc/wifi /opt/usr/nx-ks/nx-rc/wifi/bin; do
    [ -d "$_d" ] || continue
    set --
    for _f in "$_d"/*; do
        [ -f "$_f" ] && [ ! -x "$_f" ] && set -- "$@" "$_f"
    done
    [ $# -gt 0 ] && chmod +x "$@" 2>/dev/null
done
unset _d _f

# ---- ★ 运行时数据目录（2026-10-17 加入）----
# 一批老脚本把数据文件写死在 SD 的这两处（原版设计是 mod 整体放 /mnt/mmc/scripts/
# 再 cp 到 /opt/usr/nx-ks/）。只从 tar 解压到 /opt/usr/nx-ks/ 的部署不会创建它们，
# 结果是「对焦堆栈 / 对焦按钮 / EV 档位」保存静默失败（无报错、重启后回默认）。
# 幂等；已存在则不动，绝不覆盖用户数据。
mkdir -p /mnt/mmc/scripts /sdcard/presets 2>/dev/null
[ -f /mnt/mmc/scripts/focus_stack.cfg ] || printf '10\n6\n' > /mnt/mmc/scripts/focus_stack.cfg 2>/dev/null

# ---- ★ FilmLab（NX500 专属）：配方库种子与子集字体缺字修复 ----
#   配方库在 SD 卡（/mnt/mmc/filmlab/recipes.json，插卡即可编辑，加配方不用改代码）
#   内部留只读种子（/opt/usr/nx-ks/filmlab/recipes.json，随 scripts/ 同步而来）
#   ★ 只在 SD 卡还没有配方库时复制 —— 绝不覆盖用户改过的配方
#   ★ 幂等把老卡配方里的非 GB2312 繁体字 鮮/銀 换成 鲜/银，防止 nxui 启动降级加载 10.7 MB 原厂字体
#   ★ 顺手清理已下线的旧菜单与废弃二进制目录
rm -f /opt/usr/nx-ks/gui_video_res.NX500 /opt/usr/nx-ks/poker /opt/usr/nx-ks/res_25k.sh \
      /opt/usr/nx-ks/EV_AEL.community.sh /opt/usr/nx-ks/filmlab_page.sh \
      /opt/usr/nx-ks/gui_filmlab*.NX500 /opt/usr/nx-ks/gui_tc.NX500 /opt/usr/nx-ks/gui_evwifi.NX500 2>/dev/null
rm -rf /opt/usr/nx-ks/_removed /opt/usr/nx-ks/discovery /opt/usr/nx-ks/nx-rc/video 2>/dev/null
if /bin/grep -q '^NX500$' /etc/version.info && [ -x /opt/usr/nx-ks/filmlab.sh ]; then
    mkdir -p /mnt/mmc/filmlab 2>/dev/null
    [ -f /mnt/mmc/filmlab/recipes.json ] || cp -f /opt/usr/nx-ks/filmlab/recipes.json /mnt/mmc/filmlab/recipes.json 2>/dev/null
    for _rf in /mnt/mmc/filmlab/recipes.json /mnt/mmc/filmlab/recipes.txt; do
        if [ -f "$_rf" ] && /opt/usr/nx-ks/busybox grep -q -E '鮮|銀' "$_rf" 2>/dev/null; then
            /opt/usr/nx-ks/busybox sed -i -e 's/鮮/鲜/g' -e 's/銀/银/g' "$_rf" 2>/dev/null || true
        fi
    done
    unset _rf
fi

# ---- ★ Log117 gamma 引擎（V-Log 曲线）随包安装（2026-11-28 加入）----
#   载荷在 SD 根 metol-extensions/log117/（Metol-<ver>.zip 自带，32 文件 1.3 MB，
#   payload.sha256 = a30ad550… 由安装器自己 pin）。
#   ★ 只装不激活：不改运行态 gamma，V-Log 开关仍走 vlog.sh；已有 gamma 树会先整个
#     备份到 gamma-before-log117-<时间戳>-<pid>，运行时 state/ 保留。
#   ★ 幂等：已装同版返回 ALREADY_INSTALLED。失败只记日志，绝不中断主模块安装。
if /bin/grep -q '^NX500$' /etc/version.info && [ -x /opt/usr/nx-ks/gamma-log117-install.sh ] \
   && { [ -d /mnt/mmc/metol-extensions/log117 ] || [ -d /mnt/mmc/metol-extensions/log117-reframe ] || [ -d /mnt/mmc/metol-extensions/log117-reframe-v170 ]; }; then
    /bin/sh /opt/usr/nx-ks/gamma-log117-install.sh install >>/tmp/nx-ks-gamma.log 2>&1 || true
fi

# ---- ★ 拉起 telnet + ftpd (2026-10-06) ----
# ★ 必须放在上面的 chmod 兜底【之后】—— SD 卡 FAT 挂载丢可执行位时,
#   /mnt/mmc/scripts/onboard.sh 本身也是 0644, 直接调用会 Permission denied。
# 为什么必须有: 原来 telnet 只能从 mod 菜单的 "IP: ... [Telnet关]" 那一行开启,
# 而那行来自 gui_ini.NX500, 由 gen_menu.sh 在【菜单启动时】现场生成
# ⇒ 死锁: 菜单没生成 -> 没 telnet 开关 -> 连不上 -> 无法排查 -> 菜单更起不来。
# 本行把 telnet 从"mod 功能"降级成"装机副产品", 是本项目唯一的远程排查通路。
if [ -x /mnt/mmc/scripts/onboard.sh ]; then
    /mnt/mmc/scripts/onboard.sh
elif [ -x /opt/usr/nx-ks/onboard.sh ]; then
    /opt/usr/nx-ks/onboard.sh
fi

# ---- 清理 SD 卡根触发文件(防止忘拔卡导致下次开机重复执行); scripts/ 与 odt 文档保留 ----
killall dfmsd 2>/dev/null
rm -f /mnt/mmc/info.tg
rm -f /mnt/mmc/nx_cs.adj
rm -f /mnt/mmc/install.sh
sync;sync;sync
reboot
