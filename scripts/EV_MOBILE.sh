#!/bin/bash
#=====================================================================
# EV_MOBILE.sh —— EV + WiFi → 松下风顶部实时 LUT 悬浮条（nx-luthud）
#=====================================================================
# 交互：
#   - 顶部紧凑胶囊条（480×46 px，y=44 避开顶部 NX-KS 徽章与状态栏）
#   - 默认优先滚「收藏 LUT」（为空自动回退到「全部」），上/下切换 收藏/全部/V-Log
#   - 左/右/EV 拨盘：瞬跳名字 + 90 ms 防抖异步热切 LUT
#   - 右上拨盘：10% 步进实时调强度（0%–100%）
#   - 播放键：一键收藏/取消收藏当前 LUT（金色 ★）
#   - Fn 键：切入完整版 Metol 2.0 面板（nxui.sh lut）
#   - 半按快门 S1 / OK / 再按 EV+WiFi：退出并保留当前 LUT
#   - MENU / BACK：取消并恢复打开前 LUT
# 不可用时自动回退至完整版 nxui.sh lut 面板。
#=====================================================================

D=/opt/usr/nx-ks
HUD=$D/nx-luthud
PID_FILE=/tmp/nx-luthud.pid

if [ -x "$HUD" ]; then
    if [ -f "$PID_FILE" ]; then
        OLD_PID=$(cat "$PID_FILE" 2>/dev/null)
        if [ -n "$OLD_PID" ] && [ -d "/proc/$OLD_PID" ]; then
            kill -TERM "$OLD_PID" 2>/dev/null
            exit 0
        fi
        rm -f "$PID_FILE"
    fi
    if pidof nx-luthud >/dev/null 2>&1; then
        killall -TERM nx-luthud 2>/dev/null
        exit 0
    fi
    if [ -f /tmp/nxui-close ] || pidof nxui.arm >/dev/null 2>&1; then
        touch /tmp/nxui-close
        sleep 0.15
    fi
    DISPLAY=:0 FONTCONFIG_PATH="$D/nxui" setsid "$HUD" >/dev/null 2>&1 </dev/null &
    exit 0
fi

if [ -x "$D/nxui.sh" ] && [ -x "$D/nxui/nxui.arm" ] && [ ! -f "$D/nxui/disabled" ]; then
    "$D/nxui.sh" lut
    exit $?
fi

if [ -x "$D/popup_timeout" ]; then
    nice -n +10 "$D/popup_timeout" " NXUI 未启用 " 3 >/dev/null 2>&1
fi
exit 1
