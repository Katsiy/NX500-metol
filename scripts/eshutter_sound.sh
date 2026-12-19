#!/bin/bash
/usr/bin/st cap capdtm setusr ADJUSTSHUTTERTYPE 0x750001
killall -q nx-eshutter-sound 2>/dev/null
nice -n 5 /opt/usr/nx-ks/nx-eshutter-sound >/dev/null 2>&1 </dev/null &
exit 0
