#!/bin/bash
# 与「静音快门」互斥：清除其 auto 状态，确保两个电子快门开关不同时勾选
rm -f /opt/usr/nx-ks/auto/rolling_shutter.sh
/usr/bin/st cap capdtm setusr ADJUSTSHUTTERTYPE 0x750001
killall -q nx-eshutter-sound 2>/dev/null
nice -n 5 /opt/usr/nx-ks/nx-eshutter-sound >/dev/null 2>&1 </dev/null &
exit 0
