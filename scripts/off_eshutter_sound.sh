#!/bin/bash
killall -q nx-eshutter-sound 2>/dev/null
/usr/bin/st cap capdtm setusr ADJUSTSHUTTERTYPE 0x750000
exit 0
