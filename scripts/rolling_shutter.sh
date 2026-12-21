#!/bin/bash
# 与「有声电子快门」互斥：停止模拟快门音进程并清除其 auto 状态
rm -f /opt/usr/nx-ks/auto/eshutter_sound.sh
killall -q nx-eshutter-sound 2>/dev/null
/usr/bin/st cap capdtm setusr ADJUSTSHUTTERTYPE 0x750001
exit 0
