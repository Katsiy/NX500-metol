# nx-eshutter-sound (Audible Electronic Shutter Daemon for Samsung NX500)

Zero-idle-CPU `inotify` daemon that plays a shutter sound via PulseAudio (`paplay`) whenever a new photo (`.JPG` / `.JPEG` / `.SRW` / `.DNG`) is written under `/mnt/mmc/DCIM` while the camera is in electronic shutter mode (`ADJUSTSHUTTERTYPE 0x750001`).

## Design
- Blocks in `poll()` on an `inotify` descriptor watching `/mnt/mmc/DCIM` and its subdirectories (discovered via `opendir()` for glibc 2.13 ABI compatibility).
- Deduplicates RAW+JPG pairs and `IN_CREATE`/`IN_CLOSE_WRITE` events sharing the same filename stem within 1.5 s, with a 100 ms burst throttle.
- Plays `/mnt/mmc/nx-ks/shutter.ogg` or `/mnt/mmc/nx-ks/shutter.wav` if present, otherwise falls back to `/usr/share/feedback/sound/operation/shutter.ogg`.

## Building from Source (Cross-Compile with Zig 0.13)

```bash
zig cc -target arm-linux-gnueabi.2.13 -mcpu=generic+v7a -marm -O2 -fno-lto -fPIC \
  -Wl,-z,nocopyreloc -s -Wall \
  -o ../nx-eshutter-sound nx_eshutter_sound.c -lrt
```

*(When compiling with a traditional `arm-none-linux-gnueabi-gcc` toolchain instead of Zig, omit `-Wl,-z,nocopyreloc`.)*
