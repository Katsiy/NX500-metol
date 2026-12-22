"""Phase 2 end-to-end regression tests against host out/nxui in isolated Xvfb:
1. Favorites & Only-Favorites filter (NXUI_LUT_ORDER, Edit `★ 收藏`, `仅收藏`).
2. Real active LUT & Before/After compare (NXUI_LUT_CURRENT, `原厂对比`/`恢复LUT`).
3. My Presets tab (NXUI_PRESETS_PATH, `存为当前`, sequential LUT+PW `应用预设`, 2-step `清空槽位`).
"""
import contextlib
import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "out"
RF = Path(os.environ.get("NXUI_ROOTFS", "/opt/nxks2/rootfs-112"))

# Unified 3-tab layout coordinates (720x208)
TOP_Y = 20
TAB_LUT_X = 76
TAB_FILMLAB_X = 205
TAB_PRESET_X = 320
BTN_Y = 157

# LUT Browse (6 static)
BTN_FAV_FILTER_X = 128
BTN_COMPARE_X = 265

# LUT Edit (5 dynamic)
EDIT_FAV_X = 219
EDIT_DONE_X = 642

# Presets (4 dynamic)
COL1_X, COL2_X, COL3_X, COL4_X = 96, 272, 448, 624


def _make_script(path: Path, body: str) -> None:
    path.write_text("#!/bin/sh\n" + body)
    path.chmod(0o755)


def _wait_for_text(path: Path, needle: str, timeout: float = 6.0) -> str:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if path.exists():
            txt = path.read_text()
            if needle in txt:
                return txt
        time.sleep(0.05)
    actual = path.read_text() if path.exists() else "<missing>"
    raise AssertionError(f"Timed out waiting for {needle!r} in {path}:\n{actual[-1500:]}")


class Phase2RegressionTests(unittest.TestCase):
    @contextlib.contextmanager
    def _xvfb_panel(self, work: Path, extra_env: dict, extra_args: list, display: str = ":96"):
        env = dict(
            os.environ,
            DISPLAY=display,
            LC_ALL="C",
            LANG="C",
            LD_LIBRARY_PATH=str(OUT / "deps/usr/lib/x86_64-linux-gnu"),
            **extra_env,
        )
        conf = work / "fonts.conf"
        conf.write_text(
            f'<?xml version="1.0"?><fontconfig><dir>{RF}/usr/share/fonts</dir>'
            f'<cachedir>{work}/fonts</cachedir></fontconfig>'
        )
        env["FONTCONFIG_FILE"] = str(conf)
        serverenv = dict(
            env,
            LD_PRELOAD=str(OUT / "xvfb_local_paths.so"),
            NXUI_XKB_BINDIR=str(OUT / "deps/usr/bin"),
        )
        with (work / "xvfb.log").open("w") as serverlog:
            server = subprocess.Popen(
                [
                    str(OUT / "deps/usr/bin/Xvfb"), display, "-screen", "0",
                    "720x480x24", "-nolisten", "tcp", "-ac", "-fp",
                    str(OUT / "deps/usr/share/fonts/X11/misc"),
                ],
                env=serverenv,
                stdout=serverlog,
                stderr=subprocess.STDOUT,
            )
            panel = None
            log = work / "run.log"
            try:
                time.sleep(0.5)
                self.assertIsNone(server.poll(), (work / "xvfb.log").read_text())
                with log.open("w") as stream:
                    panel = subprocess.Popen(
                        [
                            str(OUT / "nxui"),
                            "--live",
                            "--root", str(work),
                            "--lifetime-ms", "12000",
                            *extra_args,
                        ],
                        env=env,
                        stdout=stream,
                        stderr=subprocess.STDOUT,
                    )
                    _wait_for_text(log, "READY", timeout=6.0)
                    self.assertIsNone(panel.poll(), log.read_text())

                    def send(*args):
                        subprocess.run(
                            [str(OUT / "test_input"), *args],
                            env=env, check=True, timeout=6,
                        )

                    yield panel, log, send
            finally:
                if panel is not None and panel.poll() is None:
                    panel.terminate()
                    panel.wait(timeout=8)
                server.terminate()
                server.wait(timeout=6)

    def test_favorites_and_fav_filter(self):
        with tempfile.TemporaryDirectory(prefix="nxui-p2-fav-") as folder:
            work = Path(folder)
            calls = work / "calls"
            order = work / "order.txt"
            order.write_text("look_a\n*look_b\nlook_c\n")
            (work / "looks.rec").write_text(
                "look_a|Look A|0|0|0|0|0|0|0\n"
                "look_b|Look B|1|0|0|0|0|0|0\n"
                "look_c|Look C|0|0|0|0|0|0|0\n"
            )
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")
            engine = work / "lut_engine.sh"
            _make_script(
                engine,
                '''printf "%s\\n" "$*" >> "$NXUI_CALLS"
case "$1" in
  list)
    sed 's/^\\*//' "$NXUI_LUT_ORDER"
    ;;
  fav)
    key="$2"
    tmp="$NXUI_LUT_ORDER.tmp"
    awk -v k="$key" '{
      if ($0 == k) print "*" k;
      else if ($0 == "*" k) print k;
      else print $0;
    }' "$NXUI_LUT_ORDER" > "$tmp" && mv "$tmp" "$NXUI_LUT_ORDER"
    ;;
esac
exit 0
''',
            )
            extra_env = {
                "NXUI_CALLS": str(calls),
                "NXUI_LUT_ORDER": str(order),
            }
            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(engine),
                "--engine", str(engine),
                "--tab", "lut",
            ]
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, log, send):
                # Enter Edit mode via F1
                send("key", "F1")
                time.sleep(0.35)
                # Click `★ 收藏` (219, 157) to favorite look_a
                send("click", str(EDIT_FAV_X), str(BTN_Y), "30")
                _wait_for_text(calls, "fav look_a")
                txt = _wait_for_text(log, "REFRESH lut:")
                self.assertIn("fav=2", txt, txt[-1200:])
                self.assertIn("*look_a", order.read_text().splitlines())

                # Exit Edit mode via `完成` (642, 157)
                send("click", str(EDIT_DONE_X), str(BTN_Y), "30")
                time.sleep(0.35)

                # Toggle `仅收藏` on
                send("click", str(BTN_FAV_FILTER_X), str(BTN_Y), "30")
                _wait_for_text(log, "FAV_FILTER on")

                # Toggle `仅收藏` off
                send("click", str(BTN_FAV_FILTER_X), str(BTN_Y), "30")
                _wait_for_text(log, "FAV_FILTER off")

    def test_real_active_lut_and_compare(self):
        with tempfile.TemporaryDirectory(prefix="nxui-p2-cmp-") as folder:
            work = Path(folder)
            calls = work / "calls"
            current = work / "current"
            current.write_text("strength:look_a@80%(stock)\n")
            (work / "looks.rec").write_text(
                "look_a|Look A|0|0|0|0|0|0|0\n"
                "look_b|Look B|0|0|0|0|0|0|0\n"
            )
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")
            engine = work / "lut_engine.sh"
            _make_script(
                engine,
                '''printf "%s\\n" "$*" >> "$NXUI_CALLS"
case "$1" in
  off)
    rm -f "$NXUI_LUT_CURRENT"
    ;;
  strength)
    printf "strength:%s@%s%%(stock)\\n" "$2" "$3" > "$NXUI_LUT_CURRENT"
    ;;
  apply)
    printf "%s\\n" "$2" > "$NXUI_LUT_CURRENT"
    ;;
esac
exit 0
''',
            )
            extra_env = {
                "NXUI_CALLS": str(calls),
                "NXUI_LUT_CURRENT": str(current),
            }
            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(engine),
                "--engine", str(engine),
                "--tab", "lut",
            ]
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, log, send):
                # Click `原厂对比` (265, 157)
                send("click", str(BTN_COMPARE_X), str(BTN_Y), "30")
                _wait_for_text(calls, "off")
                _wait_for_text(log, "COMPARE on key=look_a pct=80")
                self.assertFalse(current.exists(), "mock off should remove NXUI_LUT_CURRENT")

                # Click `恢复LUT` (265, 157)
                send("click", str(BTN_COMPARE_X), str(BTN_Y), "30")
                _wait_for_text(calls, "strength look_a 80")
                _wait_for_text(log, "COMPARE off")
                self.assertTrue(current.exists())
                self.assertIn("strength:look_a@80%", current.read_text())

    def test_presets_tab_save_apply_clear(self):
        """Preset save must record camera-active LUT/PW (NOT highlighted list cursor),
        apply LUT+PW sequentially, and clear in 2 steps."""
        with tempfile.TemporaryDirectory(prefix="nxui-p2-pre-") as folder:
            work = Path(folder)
            calls = work / "calls"
            presets_file = work / "presets.txt"
            lut_cur = work / "lut_current"
            pw_cur = work / "pw_current"
            # Camera actually has look_b@70% and pw_b active, while list cursor starts at look_a / pw_a.
            lut_cur.write_text("strength:look_b@70%(stock)\n")
            pw_cur.write_text("pw_b\n")
            (work / "looks.rec").write_text(
                "look_a|Look A|0|0|0|0|0|0|0\n"
                "look_b|Look B|0|0|0|0|0|0|0\n"
            )
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text(
                "pw_a|PW A|10|20|30|4|5|6|7\n"
                "pw_b|PW B|10|20|30|4|5|6|7\n"
            )
            lut_engine = work / "lut_engine.sh"
            pw_engine = work / "pw_engine.sh"
            _make_script(lut_engine, 'printf "LUT: %s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')
            _make_script(pw_engine, 'printf "PW: %s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')

            extra_env = {
                "NXUI_CALLS": str(calls),
                "NXUI_PRESETS_PATH": str(presets_file),
                "NXUI_LUT_CURRENT": str(lut_cur),
                "NXUI_PW_CURRENT": str(pw_cur),
            }
            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(lut_engine),
                "--engine", str(pw_engine),
                "--tab", "lut",
            ]
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, log, send):
                # Switch to `预设` tab (320, 20) without touching look_a/pw_a cursor
                send("click", str(TAB_PRESET_X), str(TOP_Y), "30")
                _wait_for_text(log, "LAYER preset entries=8")

                # Click `存为当前` (272, 157) -> MUST save active look_b@70 + pw_b (not cursor look_a / pw_a)
                send("click", str(COL2_X), str(BTN_Y), "30")
                _wait_for_text(log, "PRESET_SAVE slot=1 lut=look_b@70 pw=pw_b")
                self.assertTrue(presets_file.exists())
                first_line = presets_file.read_text().splitlines()[0]
                self.assertIn("|look_b|70|pw_b", first_line, first_line)

                # Click `应用预设` (96, 157) -> LUT strength then PW commit
                send("click", str(COL1_X), str(BTN_Y), "30")
                _wait_for_text(calls, "PW: commit pw_b")
                lines = calls.read_text().splitlines()
                self.assertIn("LUT: strength look_b 70", lines, lines)
                self.assertIn("PW: commit pw_b", lines, lines)
                self.assertLess(lines.index("LUT: strength look_b 70"), lines.index("PW: commit pw_b"), lines)

                # 2-step `清空槽位` (448, 157 twice)
                send("click", str(COL3_X), str(BTN_Y), "30")
                time.sleep(0.25)
                self.assertIn("|look_b|70|pw_b", presets_file.read_text().splitlines()[0],
                              "first click on 清空槽位 should only prompt confirmation")
                send("click", str(COL3_X), str(BTN_Y), "30")
                _wait_for_text(log, "PRESET_CLEAR slot=1")
                self.assertEqual(presets_file.read_text().splitlines()[0], "-|-|100|-")

    def test_preset_blend_and_zero_strength_and_save_failure_atomic(self):
        """1. Blend LUT active state saves full A+B+r+s and replays via `blend A r B s`.
        2. 0% strength LUT saves 0% and replays via `strength <key> 0` (NOT `off`).
        3. Unwritable presets path leaves in-memory slot untouched on save failure.
        4. Empty active state refuses to save bogus cursor selection.
        """
        with tempfile.TemporaryDirectory(prefix="nxui-p2-pre2-") as folder:
            work = Path(folder)
            calls = work / "calls"
            presets_file = work / "presets.txt"
            lut_cur = work / "lut_current"
            pw_cur = work / "pw_current"
            (work / "looks.rec").write_text(
                "look_a|Look A|0|0|0|0|0|0|0\n"
                "look_b|Look B|0|0|0|0|0|0|0\n"
            )
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")
            lut_engine = work / "lut_engine.sh"
            pw_engine = work / "pw_engine.sh"
            _make_script(lut_engine, 'printf "LUT: %s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')
            _make_script(pw_engine, 'printf "PW: %s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')

            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(lut_engine),
                "--engine", str(pw_engine),
                "--tab", "lut",
            ]

            # (a) Blend LUT save + apply & 0% strength save + apply
            lut_cur.write_text("blend:look_a+look_b r=40% s=70%(stock)\n")
            extra_env = {
                "NXUI_CALLS": str(calls),
                "NXUI_PRESETS_PATH": str(presets_file),
                "NXUI_LUT_CURRENT": str(lut_cur),
                "NXUI_PW_CURRENT": str(pw_cur),
            }
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, log, send):
                send("click", str(TAB_PRESET_X), str(TOP_Y), "30")
                _wait_for_text(log, "LAYER preset entries=8")

                # Save blend into slot 1
                send("click", str(COL2_X), str(BTN_Y), "30")
                _wait_for_text(log, "PRESET_SAVE slot=1 lut=blend:look_a+look_b@r40/s70 pw=-")
                self.assertIn("|look_a|70|-|look_b|40", presets_file.read_text().splitlines()[0])

                # Apply slot 1 -> must call `blend look_a 40 look_b 70`
                send("click", str(COL1_X), str(BTN_Y), "30")
                _wait_for_text(calls, "LUT: blend look_a 40 look_b 70")

                # Now switch active LUT to 0% strength, move to slot 2, save & apply
                lut_cur.write_text("strength:look_a@0%(stock)\n")
                send("key", "Right")
                time.sleep(0.2)
                send("click", str(COL2_X), str(BTN_Y), "30")
                _wait_for_text(log, "PRESET_SAVE slot=2 lut=look_a@0 pw=-")

                send("click", str(COL1_X), str(BTN_Y), "30")
                _wait_for_text(calls, "LUT: strength look_a 0")
                all_calls = calls.read_text().splitlines()
                self.assertNotIn("LUT: off", all_calls, f"0% preset must use strength 0, not off: {all_calls}")

            # (b) Save failure must NOT mutate in-memory slot (point presets_path to a directory)
            calls.unlink(missing_ok=True)
            bad_presets = work / "presets_is_dir"
            bad_presets.mkdir()
            lut_cur.write_text("look_a\n")
            extra_env_bad = {
                "NXUI_CALLS": str(calls),
                "NXUI_PRESETS_PATH": str(bad_presets),
                "NXUI_LUT_CURRENT": str(lut_cur),
                "NXUI_PW_CURRENT": str(pw_cur),
            }
            with self._xvfb_panel(work, extra_env_bad, extra_args) as (_p, log, send):
                send("click", str(TAB_PRESET_X), str(TOP_Y), "30")
                _wait_for_text(log, "LAYER preset entries=8")
                # Attempt save to unwritable path (directory) -> fails
                send("click", str(COL2_X), str(BTN_Y), "30")
                time.sleep(0.35)
                self.assertNotIn("PRESET_SAVE", log.read_text())
                # Attempting to apply slot 1 must still treat it as empty (no LUT call!)
                send("click", str(COL1_X), str(BTN_Y), "30")
                time.sleep(0.35)
                self.assertFalse(calls.exists() and calls.read_text().strip(),
                                 "failed preset save must not populate in-memory slot")

            # (c) Stock camera (no active LUT and no active PW) must refuse to save
            lut_cur.unlink(missing_ok=True)
            pw_cur.unlink(missing_ok=True)
            stock_presets = work / "stock_presets.txt"
            extra_env_stock = {
                "NXUI_CALLS": str(calls),
                "NXUI_PRESETS_PATH": str(stock_presets),
                "NXUI_LUT_CURRENT": str(lut_cur),
                "NXUI_PW_CURRENT": str(pw_cur),
            }
            with self._xvfb_panel(work, extra_env_stock, extra_args) as (_p, log, send):
                send("click", str(TAB_PRESET_X), str(TOP_Y), "30")
                _wait_for_text(log, "LAYER preset entries=8")
                send("click", str(COL2_X), str(BTN_Y), "30")
                time.sleep(0.35)
                self.assertFalse(stock_presets.exists(),
                                 "stock camera with no active LUT/PW must not save unapplied cursor item")

    def test_lut_strength_zero_uses_strength_not_off(self):
        with tempfile.TemporaryDirectory(prefix="nxui-p2-s0-") as folder:
            work = Path(folder)
            calls = work / "calls"
            (work / "looks.rec").write_text("look_a|Look A|0|0|0|0|0|0|0\n")
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")
            engine = work / "lut_engine.sh"
            _make_script(engine, 'printf "%s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')
            extra_env = {"NXUI_CALLS": str(calls)}
            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(engine),
                "--engine", str(engine),
                "--tab", "lut",
            ]
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, _log, send):
                # 10 steps down: 100% -> 0%
                for _ in range(10):
                    send("key", "XF86ScrollDown")
                    time.sleep(0.035)
                txt = _wait_for_text(calls, "strength look_a 0", timeout=6.0)
                lines = [l.strip() for l in txt.splitlines() if l.strip()]
                self.assertIn("strength look_a 0", lines)
                self.assertNotIn("off", lines, f"strength 0% must call 'strength look_a 0', never 'off': {lines}")

    def test_lut_inflight_strength_not_dropped(self):
        with tempfile.TemporaryDirectory(prefix="nxui-p2-inf-") as folder:
            work = Path(folder)
            calls = work / "calls"
            (work / "looks.rec").write_text("look_a|Look A|0|0|0|0|0|0|0\n")
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")
            engine = work / "lut_engine.sh"
            _make_script(
                engine,
                'printf "%s\\n" "$*" >> "$NXUI_CALLS"\nsleep 0.35\nexit 0\n',
            )
            extra_env = {"NXUI_CALLS": str(calls)}
            extra_args = [
                "--recipes", str(work / "pw.txt"),
                "--lut-recipes", str(work / "looks.rec"),
                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                "--lut-engine", str(engine),
                "--engine", str(engine),
                "--tab", "lut",
            ]
            with self._xvfb_panel(work, extra_env, extra_args) as (_p, _log, send):
                # Trigger 90% and wait until the slow mock engine starts it.
                send("key", "XF86ScrollDown")
                _wait_for_text(calls, "strength look_a 90", timeout=6.0)

                # While `strength look_a 90` is sleeping (0.35s), turn down twice to 70%.
                send("key", "XF86ScrollDown")
                time.sleep(0.035)
                send("key", "XF86ScrollDown")

                # Settled 70% must be dispatched after the 90% call completes (not dropped).
                txt = _wait_for_text(calls, "strength look_a 70", timeout=6.0)
                lines = [l.strip() for l in txt.splitlines() if l.strip()]
                self.assertIn("strength look_a 90", lines, lines)
                self.assertIn("strength look_a 70", lines, lines)
                self.assertLess(lines.index("strength look_a 90"), lines.index("strength look_a 70"), lines)


if __name__ == "__main__":
    unittest.main(verbosity=2)
