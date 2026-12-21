#!/bin/bash
# 若「有声电子快门」仍开启则保持电子快门(0x750001)，否则恢复机械快门
if [ ! -f /opt/usr/nx-ks/auto/eshutter_sound.sh ]; then
    /usr/bin/st cap capdtm setusr ADJUSTSHUTTERTYPE 0x750000
fi
exit 0
