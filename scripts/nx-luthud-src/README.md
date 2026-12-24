# nx-luthud

Minimal Panasonic Lumix Real-Time LUT style top overlay HUD for Samsung NX500 (Metol 2.0+).

- **Layout**: `480×46 px` translucent pill positioned at `(120, 44)` — cleanly below the top status bar and `NX-KS` badge, leaving >90% of live view unobstructed.
- **Libraries**: Opens on **Favorites** (falls back to **All** if empty); `Up`/`Down` cycles `Favorites ⇄ All ⇄ V-Log`.
- **Controls**:
  - `EV+WiFi`: toggle HUD on/off
  - `Left`/`Right` or EV dial: instant title cycling + 90 ms debounced async hot-apply
  - Top-right dial: 10% step strength (`0%–100%`)
  - `Play` (`XF86Tools`): one-tap favorite / unfavorite current LUT (golden `★`, persisted via `lut.sh fav`)
  - `Fn` (`XF86HomePage`): open full Metol 2.0 panel (`nxui.sh lut`)
  - Half-press shutter (`S1`), `OK`, or `EV+WiFi` again: exit and keep active LUT
  - `MENU` / `BACK`: cancel and revert to initial LUT
- **Reframe guard**: Runs read-only `reframe-color-check.sh` on startup; shows amber warning if Reframe native Picture Wizard LUT coverage is active.

## Build (ARMv7, glibc 2.13)

```powershell
.\build.ps1
```

Requires Zig 0.13.0 (`-target arm-linux-gnueabi.2.13 -mcpu=generic+v7a -marm -O2 -fno-lto -fPIC -Wl,-z,nocopyreloc -DNX_ZIG_GLIBC213_COMPAT -ldl -lpthread`). Dynamically loads `libX11.so.6` and `libXft.so.2` at runtime (zero `R_ARM_COPY`).
