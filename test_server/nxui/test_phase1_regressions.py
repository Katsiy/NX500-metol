"""Phase 1 regression tests:
1. EV_EV.sh ready-file watchdog (fast exit after ready must NOT trigger classic fallback;
   exit before ready MUST trigger classic fallback).
2. Host nxui LUT browse mode: XF86ScrollDown sends `strength <key> 90` and
   XF86ScrollUp returns to `apply <key>`.
3. Dial debounce logic (`dial_accept` extracted verbatim from nxui.c):
   same-dir <25ms dropped, opposite-dir <80ms dropped, >=25ms/80ms accepted,
   synthetic send_event or time==0 accepted.
"""
import os
import re
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUT = HERE / "out"
RF = Path(os.environ.get("NXUI_ROOTFS", "/opt/nxks2/rootfs-112"))


def _make_script(path: Path, body: str) -> None:
    path.write_text("#!/bin/sh\n" + body)
    path.chmod(0o755)


class Phase1RegressionTests(unittest.TestCase):
    def _prepare_ev_env(self, root: Path, nxui_sh_body: str, busybox_body: str):
        (root / "nxui").mkdir(parents=True, exist_ok=True)
        _make_script(root / "nxui" / "nxui.arm", "exit 0\n")
        _make_script(root / "nxui.sh", nxui_sh_body)
        _make_script(root / "busybox", busybox_body)
        _make_script(root / "loadgui.sh", 'echo CLASSIC >> "$CALLS"\n')

        ev_src = (REPO / "scripts/EV_EV.sh").read_text()
        ev_src = (
            ev_src.replace("/opt/usr/nx-ks", str(root))
            .replace("/tmp/nxui.ready", str(root / "nxui.ready"))
            .replace("/tmp/nxui.toggled", str(root / "nxui.toggled"))
            .replace("/tmp/nxui.log", str(root / "nxui.log"))
        )
        ev_script = root / "EV_EV.sh"
        ev_script.write_text(ev_src)
        ev_script.chmod(0o755)
        return ev_script

    def test_ev_watchdog_ready_fast_exit_no_fallback(self):
        with tempfile.TemporaryDirectory(prefix="nxui-ev-ok-") as folder:
            root = Path(folder)
            calls = root / "calls"
            ready = root / "nxui.ready"
            busybox = '''cmd="$1"; shift
case "$cmd" in
pidof) exit 1 ;;
usleep) sleep 0.01 ;;
killall) exit 0 ;;
*) exit 127 ;;
esac
'''
            ev_script = self._prepare_ev_env(
                root,
                f'touch "{ready}"\nexit 0\n',
                busybox,
            )
            env = dict(os.environ, CALLS=str(calls), PATH="/usr/bin:/bin")
            r = subprocess.run(["bash", str(ev_script)], env=env, capture_output=True, text=True, timeout=5)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            time.sleep(0.35)
            self.assertFalse(calls.exists() and "CLASSIC" in calls.read_text(),
                             "fast exit AFTER /tmp/nxui.ready must not invoke classic fallback")

    def test_ev_watchdog_exit_without_ready_triggers_fallback(self):
        with tempfile.TemporaryDirectory(prefix="nxui-ev-fail-") as folder:
            root = Path(folder)
            calls = root / "calls"
            poll_count = root / "polls"
            # First pidof (pre-launch "was") returns empty.
            # Second pidof (first watchdog poll) returns 12345 ("seen").
            # Third pidof (second watchdog poll) returns empty ("exited before ready").
            busybox = f'''cmd="$1"; shift
case "$cmd" in
pidof)
    n=0
    [ -f "{poll_count}" ] && n=$(cat "{poll_count}")
    n=$((n + 1))
    echo "$n" > "{poll_count}"
    if [ "$n" -eq 2 ]; then
        echo 12345
        exit 0
    fi
    exit 1
    ;;
usleep) sleep 0.01 ;;
killall) exit 0 ;;
*) exit 127 ;;
esac
'''
            ev_script = self._prepare_ev_env(
                root,
                "exit 0\n",
                busybox,
            )
            env = dict(os.environ, CALLS=str(calls), PATH="/usr/bin:/bin")
            r = subprocess.run(["bash", str(ev_script)], env=env, capture_output=True, text=True, timeout=5)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            for _ in range(40):
                if calls.exists() and "CLASSIC" in calls.read_text():
                    break
                time.sleep(0.05)
            self.assertTrue(calls.exists() and "CLASSIC" in calls.read_text(),
                            "exit WITHOUT /tmp/nxui.ready must invoke classic fallback")

    def test_lut_browse_dial_strength(self):
        with tempfile.TemporaryDirectory(prefix="nxui-lut-dial-") as folder:
            work = Path(folder)
            calls = work / "calls"
            engine = work / "engine.sh"
            _make_script(engine, 'printf "%s\\n" "$*" >> "$NXUI_CALLS"\nexit 0\n')
            (work / "looks.rec").write_text("look_a|Look A|0|0|0|0|0|0|0\nlook_b|Look B|0|0|0|0|0|0|0\n")
            (work / "looks_vlog.rec").write_text("vlog_a|Vlog A|0|0|0|0|0|0|0\n")
            (work / "pw.txt").write_text("pw_a|PW A|10|20|30|4|5|6|7\n")

            display = ":97"
            env = dict(
                os.environ,
                DISPLAY=display,
                LC_ALL="C",
                LANG="C",
                LD_LIBRARY_PATH=str(OUT / "deps/usr/lib/x86_64-linux-gnu"),
                NXUI_CALLS=str(calls),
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
                try:
                    time.sleep(0.5)
                    self.assertIsNone(server.poll(), (work / "xvfb.log").read_text())
                    log = work / "run.log"
                    with log.open("w") as stream:
                        panel = subprocess.Popen(
                            [
                                str(OUT / "nxui"),
                                "--live",
                                "--root", str(work),
                                "--recipes", str(work / "pw.txt"),
                                "--lut-recipes", str(work / "looks.rec"),
                                "--lut-recipes-vlog", str(work / "looks_vlog.rec"),
                                "--lut-engine", str(engine),
                                "--engine", str(engine),
                                "--tab", "lut",
                                "--lifetime-ms", "8000",
                            ],
                            env=env,
                            stdout=stream,
                            stderr=subprocess.STDOUT,
                        )
                        for _ in range(160):
                            if "READY" in log.read_text():
                                break
                            self.assertIsNone(panel.poll(), log.read_text())
                            time.sleep(0.025)
                        else:
                            self.fail("nxui did not reach READY:\n" + log.read_text())

                        # Scroll down -> 90% strength
                        subprocess.run(
                            [str(OUT / "test_input"), "key", "XF86ScrollDown"],
                            env=env, check=True, timeout=6,
                        )
                        for _ in range(80):
                            if calls.exists() and "strength look_a 90" in calls.read_text():
                                break
                            time.sleep(0.05)
                        got = calls.read_text() if calls.exists() else ""
                        self.assertIn("strength look_a 90", got, f"expected strength look_a 90, got:\n{got}\nlog:\n{log.read_text()}")

                        # Scroll up -> back to 100% (apply)
                        subprocess.run(
                            [str(OUT / "test_input"), "key", "XF86ScrollUp"],
                            env=env, check=True, timeout=6,
                        )
                        for _ in range(80):
                            if calls.exists() and "apply look_a" in calls.read_text():
                                break
                            time.sleep(0.05)
                        got = calls.read_text() if calls.exists() else ""
                        self.assertIn("apply look_a", got, f"expected apply look_a, got:\n{got}\nlog:\n{log.read_text()}")
                finally:
                    if panel is not None and panel.poll() is None:
                        panel.terminate()
                        panel.wait(timeout=8)
                    server.terminate()
                    server.wait(timeout=6)

    def test_dial_debounce_logic(self):
        src = (HERE / "nxui_input.c").read_text()
        m = re.search(
            r"(static int dial_last_dir;.*?(?:static )?int dial_accept\(int dir, Time ev_time, Bool send_event\)\s*\{.*?\n\})",
            src,
            re.S,
        )
        self.assertIsNotNone(m, "could not locate dial_accept in nxui_input.c")
        # Keep only the state variables and dial_accept (skip dial_dir_for_key which calls parse_keysym)
        state_match = re.search(
            r"(static int dial_last_dir;\s*static Time dial_last_time;\s*static int dial_has_last;)",
            m.group(1),
            re.S,
        )
        fn_match = re.search(
            r"((?:static )?int dial_accept\(int dir, Time ev_time, Bool send_event\)\s*\{.*?\n\})",
            m.group(1),
            re.S,
        )
        self.assertIsNotNone(state_match)
        self.assertIsNotNone(fn_match)

        harness = f"""
#include <assert.h>
#include <stdio.h>
typedef unsigned long Time;
typedef int Bool;
{state_match.group(1)}
{fn_match.group(1)}
int main(void) {{
    /* First real event accepted */
    assert(dial_accept(-1, 1000, 0) == 1);
    /* Same-dir < 25ms dropped */
    assert(dial_accept(-1, 1024, 0) == 0);
    /* Same-dir == 25ms accepted */
    assert(dial_accept(-1, 1025, 0) == 1);
    /* Opposite-dir < 80ms dropped */
    assert(dial_accept(+1, 1104, 0) == 0);
    /* Opposite-dir == 80ms accepted */
    assert(dial_accept(+1, 1105, 0) == 1);
    /* Synthetic send_event accepted regardless of dt */
    assert(dial_accept(+1, 1106, 1) == 1);
    assert(dial_accept(-1, 1106, 1) == 1);
    /* time == 0 accepted regardless of last time */
    assert(dial_accept(-1, 0, 0) == 1);
    /* dir == 0 (non-dial key) always accepted */
    assert(dial_accept(0, 1106, 0) == 1);
    printf("DIAL_DEBOUNCE_OK\\n");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory(prefix="nxui-dial-c-") as folder:
            work = Path(folder)
            cfile = work / "test_dial.c"
            exe = work / "test_dial"
            cfile.write_text(harness)
            subprocess.run(["gcc", "-std=c99", "-O0", "-Wall", "-Wextra", "-Werror", str(cfile), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("DIAL_DEBOUNCE_OK", r.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
