# nx-hist (On-Camera Real-Time Luma Histogram for Samsung NX500)

Lightweight X11 overlay daemon displaying a live pre-capture luma histogram on the Samsung NX500 LCD.

## Design
- Samples the live-view NV12 Y-plane read-only via `/dev/mem` (4×4 stride, row-by-row burst `memcpy`).
- Loads `/usr/lib/libX11.so.6` at runtime via `dlopen` (zero external X11 headers required).
- Non-focus-stealing passive overlay (`_NET_WM_WINDOW_TYPE_NOTIFICATION`, `_NET_WM_STATE_ABOVE`, `WM_HINTS.input=0`).
- Supports touch-drag repositioning, quick-tap corner cycling, and position persistence in `/mnt/mmc/nx-ks/hist.pos`.

## Building from Source (Cross-Compile with Zig 0.13)

```bash
zig cc -target arm-linux-gnueabi.2.13 -mcpu=generic+v7a -marm -O2 -fno-lto -fPIC \
  -Wl,-z,nocopyreloc -s -Wall -DNX_ZIG_GLIBC213_COMPAT \
  -o ../nx-hist nx_hist.c -ldl
```

*(When compiling with a traditional `arm-none-linux-gnueabi-gcc` toolchain instead of Zig, omit `-DNX_ZIG_GLIBC213_COMPAT` and `-Wl,-z,nocopyreloc`.)*
