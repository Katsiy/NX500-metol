#!/bin/bash
# ★ 2026-10-17：mod 菜单（nxui）打开时，半按快门 = 关闭菜单；原 AF 微调不执行。
# ★ 2026-12-22：移除写 SD 卡 s1.log、sync 三连、drop_caches 与永久降权 di-camera-app。
if [ -f /tmp/nxui.visible ] && /opt/usr/nx-ks/busybox pidof nxui.arm >/dev/null 2>&1; then
    touch /tmp/nxui-close
    exit 0
fi
af_info=($(st cap iq af pos))
pos_temp=${af_info[2]}
tii=($(systemctl show-environment))
for i in "${tii[@]}"; do if [[ $i == "pos="* ]]; then pos_mv=$((${i:4} - $pos_temp)); fi; done
for i in "${tii[@]}"; do if [[ $i == "fps="* ]]; then fp_speed=${i:4}; fi; done
[[ $fp_speed =~ ^[0-9]+$ ]] || fp_speed=4
systemctl set-environment pos=$pos_temp
st cap iq af mv 10 $pos_mv $fp_speed
exit
