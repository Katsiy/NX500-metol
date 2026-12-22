#!/bin/bash
# 双击 EV：优先 nxui 面板；面板起不来就退回经典 popup（mod_gui）。
#
# ★ 2026-11-27 加回退：1.15.8/1.15.9 的英文包把「面板启动失败」变成了
#   「整机没有菜单」——启动器传的新参数老二进制不认识，面板打一行 Usage
#   就 return 2，而 nxui.sh 是后台起进程、照样 exit 0，于是双击 EV 看起来
#   像没反应。卸载入口只在菜单里，用户当场被锁死。
#   现在：面板 1 秒内没露面就自动拉起经典 popup，至少菜单（含卸载）还在。
classic() {
    st cap capdtm getusr MONITOROUT 2>/dev/null | grep -q LCD || { st app bb lcd on; st app disp lcd; sleep 1; } </dev/null >/dev/null 2>&1 &
    killall -q mod_gui 2>/dev/null
    # ★ 2026-11-28：必须带 NXUI_FALLBACK=1。loadgui.sh 自己也会优先走 nxui，
    #   否则这里"回退经典菜单"会变成"再起一次同一个坏面板"，mod_gui 永远不到。
    NXUI_FALLBACK=1 nice -n -15 /opt/usr/nx-ks/loadgui.sh </dev/null >/dev/null 2>&1 &
    killall -q popup_entry popup_ok focus_stack focus_buttons onscreen_ov onscreen_235 2>/dev/null </dev/null >/dev/null 2>&1 &
}

BB=/opt/usr/nx-ks/busybox
if [ -x /opt/usr/nx-ks/nxui.sh ] && [ -x /opt/usr/nx-ks/nxui/nxui.arm ] && [ ! -f /opt/usr/nx-ks/nxui/disabled ]; then
    # 先记下本来有没有面板：有 ⇒ 这一次是「再按一次关掉」，关掉后不该再弹菜单。
    was=$($BB pidof nxui.arm 2>/dev/null)
    [ -z "$was" ] && rm -f /tmp/nxui.ready /tmp/nxui.toggled
    /opt/usr/nx-ks/nxui.sh menu
    rc=$?
    [ -n "$was" ] || [ -f /tmp/nxui.toggled ] && exit $rc
    if [ $rc -ne 0 ]; then
        echo "EV_EV: nxui.sh rc=$rc，回退经典菜单" >> /tmp/nxui.log
        classic
        exit $rc
    fi
    # 后台守护：只判断是否真正画出了首帧（/tmp/nxui.ready）。
    # ★ 2026-12-22 修正：旧版在启动后固定轮询 400ms 要求同一 pid 存活，
    #   提速到 350ms 后用户正常快速开关面板会误触回退、把 mod_gui 顶出来。
    #   现在只要 /tmp/nxui.ready 落地（首帧已亮屏）立刻退出，绝不误触发 classic；
    #   且重定向全部 fd，不拖住 keyscan。
    (
        if $BB usleep 1000 2>/dev/null; then w() { $BB usleep 50000; }
        elif sleep 0.05 2>/dev/null; then w() { sleep 0.05; }
        else w() { sleep 1; }; fi
        i=0
        seen=
        while [ $i -lt 30 ]; do
            [ -f /tmp/nxui.ready ] || [ -f /tmp/nxui.toggled ] && exit 0
            p=$($BB pidof nxui.arm 2>/dev/null)
            if [ -n "$p" ]; then
                seen=${p%% *}
            elif [ -n "$seen" ]; then
                # 进程曾出现但未写出 /tmp/nxui.ready 就退出 ⇒ 真正的启动失败
                [ -f /tmp/nxui.ready ] && exit 0
                echo "EV_EV: 面板首帧前退出（pid $seen），回退经典菜单" >> /tmp/nxui.log
                classic
                exit 0
            fi
            w
            i=$((i + 1))
        done
        [ -f /tmp/nxui.ready ] && exit 0
        echo "EV_EV: 面板 1.5 s 内未就绪，回退经典菜单（面板日志见 /tmp/nxui.log）" >> /tmp/nxui.log
        classic
    ) </dev/null >/dev/null 2>&1 &
    exit $rc
fi
classic
