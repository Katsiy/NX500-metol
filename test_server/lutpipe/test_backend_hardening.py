#!/usr/bin/env python3
"""Regression tests for v1.15.11+ backend hardening fixes (offline, no camera IO)."""
import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


class BackendHardeningTests(unittest.TestCase):
    def test_install_sh_dispatches_reframe_gamma_closure(self):
        body = (REPO / "install.sh").read_text(encoding="utf-8")
        self.assertIn("/mnt/mmc/metol-extensions/log117-reframe", body)
        self.assertIn("/mnt/mmc/metol-extensions/log117-reframe-v170", body)
        self.assertIn("/opt/usr/nx-ks/dropbear", body)

    def test_gamma_installer_variant_errors_work_before_source_verify(self):
        script = REPO / "scripts/gamma-log117-install.sh"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 1) invalid GAMMA_VARIANT must print RESULT=USAGE_BAD_VARIANT, not 'fail: not found'
            r = subprocess.run(
                ["sh", str(script), "check"],
                env=dict(os.environ, GAMMA_VARIANT="bogus"),
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(r.returncode, 1)
            self.assertIn("RESULT=USAGE_BAD_VARIANT", r.stdout)
            self.assertNotIn("not found", r.stderr)

            # 2) explicit reframe source with factory variant on install -> VARIANT_MISMATCH
            r2 = subprocess.run(
                ["sh", str(script), "install"],
                env=dict(
                    os.environ,
                    GAMMA_VARIANT="factory",
                    GAMMA_SRC=str(root / "log117-reframe"),
                ),
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(r2.returncode, 1)
            self.assertIn("RESULT=VARIANT_MISMATCH", r2.stdout)

    def test_vlog_ensure_run_creates_logs_subdir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks, run, audit = root / "ks", root / "run", root / "audit"
            (ks / "gamma").mkdir(parents=True)
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            engine = ks / "gamma/gamma-reload.sh"
            engine.write_text('#!/bin/sh\n[ -d "' + str(audit) + '/logs" ] || exit 9\necho mode=LOG\n')
            engine.chmod(0o755)
            src = (REPO / "scripts/vlog.sh").read_text(encoding="utf-8")
            src = src.replace("BB=/opt/usr/nx-ks/busybox", f"BB={bb}")
            src = src.replace("D=/opt/usr/nx-ks", f"D={ks}")
            src = src.replace("RUN=/tmp/nx-lut-lite", f"RUN={run}")
            src = src.replace("/mnt/mmc/NXDEMO51", str(audit))
            s = root / "vlog.sh"
            s.write_text(src, encoding="utf-8")
            r = subprocess.run(["sh", str(s), "on"], capture_output=True, text=True, timeout=10)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((audit / "logs").is_dir())

    def test_pwrlog_rotate_and_boot_prev_tail(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks = root / "ks"
            ks.mkdir()
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            sdlog = root / "sd/nx-ks/pwrlog.txt"
            sdlog.parent.mkdir(parents=True)
            # Pre-populate > 200 KB so rotate() runs
            sdlog.write_text(("x" * 99 + "\n") * 2200 + "LAST_BEFORE_SHUTDOWN\n", encoding="utf-8")
            self.assertGreater(sdlog.stat().st_size, 204800)

            src = (REPO / "scripts/pwrlog.sh").read_text(encoding="utf-8")
            src = src.replace("D=/opt/usr/nx-ks", f"D={ks}")
            src = src.replace("/mnt/mmc/nx-ks/pwrlog.txt", str(sdlog))
            src = src.replace("mkdir -p /mnt/mmc/nx-ks", f"mkdir -p {sdlog.parent}")
            s = root / "pwrlog.sh"
            s.write_text(src, encoding="utf-8")

            r = subprocess.run(["sh", str(s), "boot"], capture_output=True, text=True, timeout=10)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertLess(sdlog.stat().st_size, 150000, "pwrlog must have rotated below 150 KB")
            self.assertFalse(Path(str(sdlog) + ".tmp").exists())
            tail = sdlog.read_text(encoding="utf-8").splitlines()[-5:]
            self.assertTrue(any("LAST_BEFORE_SHUTDOWN" in line for line in tail), tail)

    def test_gen_menu_detects_nx1_on_line2_with_crlf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks = root / "ks"
            ks.mkdir()
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            ver = root / "version.info"
            ver.write_bytes(b"1.41\r\nNX1\r\n")
            (ks / "gui_tpl.NX1").write_text("label|%%IP%% %%TN%%\n", encoding="utf-8")
            (ks / "gui_tpl.NX500").write_text("WRONG_NX500\n", encoding="utf-8")
            (ks / "nxui").mkdir()
            (ks / "nxui/lang").write_text("en\n", encoding="utf-8")
            src = (REPO / "scripts/gen_menu.sh").read_text(encoding="utf-8")
            src = src.replace("/opt/usr/nx-ks", str(ks)).replace("/etc/version.info", str(ver))
            s = root / "gen_menu.sh"
            s.write_text(src, encoding="utf-8")
            r = subprocess.run(["bash", str(s)], capture_output=True, text=True, timeout=10)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((ks / "gui_ini.NX1").is_file())
            self.assertFalse((ks / "gui_ini.NX500").exists())

    def test_lut_apply_rejects_path_traversal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks = root / "ks"
            (ks / "lut").mkdir(parents=True)
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            src = (REPO / "scripts/lut.sh").read_text(encoding="utf-8")
            src = src.replace("/opt/usr/nx-ks", str(ks)).replace("/mnt/mmc", str(root / "card"))
            s = root / "lut.sh"
            s.write_text(src, encoding="utf-8")
            r = subprocess.run(
                ["sh", str(s), "apply", "../escape"],
                env=dict(os.environ, NX_RAM=str(root / "ram"), NX_BB=str(bb)),
                capture_output=True, text=True, timeout=10,
            )
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("ERR bad name", r.stdout)

    def test_filmlab_conf_blocks_shell_injection_and_parses_crlf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            lab = root / "lab"
            lab.mkdir()
            pwn = root / "pwned"
            (lab / "filmlab.conf").write_bytes(
                f"FILMLAB_PW=1\r\n$(touch {pwn})\r\nFILMLAB_SAVE=0\r\n".encode("utf-8")
            )
            (lab / "recipes.json").write_text('{"recipes":{},"presets":{}}\n', encoding="utf-8")
            ks = root / "ks"
            ks.mkdir()
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            src = (REPO / "scripts/filmlab.sh").read_text(encoding="utf-8")
            src = src.replace("/opt/usr/nx-ks", str(ks))
            s = root / "filmlab.sh"
            s.write_text(src, encoding="utf-8")
            r = subprocess.run(
                ["sh", str(s), "slots"],
                env=dict(os.environ, FILMLAB_LAB=str(lab), NX_RAM=str(root / "ram")),
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertFalse(pwn.exists(), "filmlab.conf must never execute shell commands")

    def test_recipelib_honors_filmlab_lab_and_crlf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks = root / "ks"
            ks.mkdir()
            bb = ks / "busybox"
            bb.write_text('#!/bin/sh\ncmd=$1; shift; exec "$cmd" "$@"\n')
            bb.chmod(0o755)
            shutil.copy(REPO / "scripts/nxstore.sh", ks / "nxstore.sh")
            shutil.copy(REPO / "scripts/storage-config.sh", ks / "storage-config.sh")
            lab = root / "internal-lab"
            lab.mkdir()
            (lab / "recipes.json").write_bytes(
                b'{\r\n  "recipes": {\r\n'
                b'    "alpha": {\r\n      "label": "Alpha",\r\n      "R_COLOR": 100\r\n    },\r\n'
                b'    "beta": {\r\n      "label": "Beta",\r\n      "R_COLOR": 110\r\n    }\r\n'
                b'  },\r\n  "presets": {}\r\n}\r\n'
            )
            src = (REPO / "scripts/recipelib.sh").read_text(encoding="utf-8")
            src = src.replace("/opt/usr/nx-ks", str(ks))
            s = root / "recipelib.sh"
            s.write_text(src, encoding="utf-8")
            r = subprocess.run(
                ["sh", str(s), "list"],
                env=dict(os.environ, FILMLAB_LAB=str(lab), NX_RAM=str(root / "ram"), NX_BB=str(bb)),
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.splitlines(), ["alpha", "beta"])

    def test_rvf_reinstall_preserves_original_rollback_and_exec_bits(self):
        script = REPO / "scripts/nxwifi-rvf-install.sh"
        manifest_files = [
            "bin/nxl-wifi-radio", "bin/nxl-wifi-server", "process.sh",
            "wireless/cfg80211-cn-low5g.ko", "wireless/web/app.js",
            "wireless/web/extra.js", "wireless/web/index.html",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            src, dst = base / "src", base / "dst"
            for rel in manifest_files:
                p = src / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes((rel + "\n").encode())
            (src / "bin/nxl-fileops").write_bytes(b"ops\n")
            (src / "wifi.sh").write_bytes(b"#!/bin/sh\nexit 0\n")
            mf = src / "data/wifi.manifest"
            mf.parent.mkdir(parents=True, exist_ok=True)
            mf.write_text(
                "\n".join(f"{hashlib.sha256((src / rel).read_bytes()).hexdigest()} {rel}" for rel in manifest_files) + "\n",
                encoding="utf-8",
            )
            (dst / "bin").mkdir(parents=True)
            (dst / "bin/nxl-wifi-server").write_bytes(b"orig-server")
            env = dict(os.environ, NX_RVF_SRC=str(src), NX_RVF_DST=str(dst), NX_RVF_BUSYBOX="")
            self.assertEqual(subprocess.run(["sh", str(script), "install"], env=env).returncode, 0)
            # Second install must NOT clobber original inventory
            self.assertEqual(subprocess.run(["sh", str(script), "install"], env=env).returncode, 0)
            self.assertEqual(subprocess.run(["sh", str(script), "rollback"], env=env).returncode, 0)
            self.assertEqual((dst / "bin/nxl-wifi-server").read_bytes(), b"orig-server")
            self.assertTrue(os.access(dst / "bin/nxl-wifi-server", os.X_OK))
            self.assertFalse((dst / "wireless/web/app.js").exists())

    def test_pack_release_excludes_bloat_and_includes_pwfast(self):
        r = subprocess.run(
            ["python3", str(REPO / "tools/pack_release.py"), "--list", "--variant", "reframe"],
            capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = r.stdout
        self.assertIn("scripts/pwfast.arm", out)
        self.assertIn("scripts/nx-rc/thumb/nxrange.arm", out)
        self.assertIn("scripts/nx-hist", out)
        self.assertIn("scripts/nx-eshutter-sound", out)
        self.assertIn("scripts/nx-rc/nx-remote-controller-daemon", out)
        self.assertIn("metol-extensions/log117-reframe/payload.sha256", out)
        self.assertIn("metol-extensions/log117-reframe-v170/payload.sha256", out)
        self.assertNotIn("metol-extensions/log117/", out)
        self.assertNotIn("metol-extensions/portrait6/", out)
        self.assertNotIn("metol-extensions/rvf-pc/", out)
        self.assertNotIn("scripts/nx-rc/wifi/src/", out)
        self.assertNotIn("scripts/nx-rc/v2-src/", out)
        self.assertNotIn("scripts/nx-hist-src/", out)
        self.assertNotIn("scripts/nx-eshutter-sound-src/", out)
        self.assertNotIn("metol-extensions/rvf041/src/", out)
        r_fac = subprocess.run(
            ["python3", str(REPO / "tools/pack_release.py"), "--list", "--variant", "factory"],
            capture_output=True, text=True, timeout=15,
        )
        self.assertEqual(r_fac.returncode, 0, r_fac.stdout + r_fac.stderr)
        self.assertIn("metol-extensions/log117/payload.sha256", r_fac.stdout)
        self.assertNotIn("metol-extensions/log117-reframe/", r_fac.stdout)
        self.assertNotIn("metol-extensions/log117-reframe-v170/", r_fac.stdout)

    def test_payload_sync_fast_fresh_and_incremental(self):
        script = REPO / "scripts/payload-sync.sh"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, dst = root / "src", root / "dst"
            (src / "sub").mkdir(parents=True)
            (src / "a.txt").write_text("alpha\n", encoding="utf-8")
            (src / "sub/b.txt").write_text("beta\n", encoding="utf-8")
            # 1) Fresh empty install
            r1 = subprocess.run(["sh", str(script), str(src), str(dst)], capture_output=True, text=True, timeout=10)
            self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
            self.assertEqual((dst / "a.txt").read_text(), "alpha\n")
            self.assertEqual((dst / "sub/b.txt").read_text(), "beta\n")
            # Preserve an extra file in dst and mark a.txt mtime in past to verify unchanged skip
            (dst / "keep.txt").write_text("user-owned\n", encoding="utf-8")
            os.utime(dst / "a.txt", (1700000000, 1700000000))
            # 2) Incremental update: only sub/b.txt changes; a.txt must NOT be rewritten
            (src / "sub/b.txt").write_text("beta-v2\n", encoding="utf-8")
            (src / "new.txt").write_text("gamma\n", encoding="utf-8")
            r2 = subprocess.run(["sh", str(script), str(src), str(dst)], capture_output=True, text=True, timeout=10)
            self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
            self.assertEqual(int((dst / "a.txt").stat().st_mtime), 1700000000)
            self.assertEqual((dst / "sub/b.txt").read_text(), "beta-v2\n")
            self.assertEqual((dst / "new.txt").read_text(), "gamma\n")
            self.assertEqual((dst / "keep.txt").read_text(), "user-owned\n")

    def test_gamma_installer_reframe_v170_profile_and_verify(self):
        script = REPO / "scripts/gamma-log117-install.sh"
        v170_src = REPO / "metol-extensions/log117-reframe-v170"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ver = root / "version.info"
            ver.write_text("1.12\nNX500\n", encoding="utf-8")
            dst = root / "gamma"
            # Mock app check by passing explicit V1.70 source and checking pin + sha256sum -c
            env = dict(
                os.environ,
                GAMMA_VARIANT="reframe",
                GAMMA_SRC=str(v170_src),
                GAMMA_DST=str(dst),
                GAMMA_VERSION_FILE=str(ver),
                GAMMA_RUN=str(root / "run"),
                GAMMA_APP_FILE=str(root / "fake-v170-app"),
            )
            # Without V1.70 app sha, V1.70 payload fails pin against V1.53 pin; with real V1.70 sha it succeeds
            r_bad = subprocess.run(["sh", str(script), "install"], env=env, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(r_bad.returncode, 0)
            # Verify V1.70 closure's own payload.sha256 matches the pinned hash in gamma-log117-install.sh
            pin = hashlib.sha256((v170_src / "payload.sha256").read_bytes()).hexdigest()
            self.assertIn(pin, script.read_text(encoding="utf-8"))

    def test_nxwifi_prefers_reframe_gallery_binaries(self):
        script = REPO / "scripts/nx-rc/wifi/nxwifi.sh"
        with tempfile.TemporaryDirectory() as tmp:
            gal = Path(tmp) / "gallery"
            (gal / "bin").mkdir(parents=True)
            (gal / "wireless").mkdir(parents=True)
            srv = gal / "bin/nxl-wifi-server"
            srv.write_text("#!/bin/sh\necho REFRAME_SRV_CALLED\n", encoding="utf-8")
            srv.chmod(0o755)
            rad = gal / "bin/nxl-wifi-radio"
            rad.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            rad.chmod(0o755)
            (gal / "wireless/cfg80211-cn-low5g.ko").write_bytes(b"ko")
            env = dict(os.environ, NXWIFI_REFRAME_GALLERY=str(gal))
            r = subprocess.run(["sh", str(script), "status"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("REFRAME_SRV_CALLED", r.stdout)

    def test_nxrange_arm_exact_slices_under_qemu(self):
        qemu = shutil.which("qemu-arm-static")
        if not qemu:
            self.skipTest("qemu-arm-static not installed")
        nxrange = REPO / "scripts/nx-rc/thumb/nxrange.arm"
        with tempfile.TemporaryDirectory() as tmp:
            sample = Path(tmp) / "blob.bin"
            # 150 KiB (> 2 x 64 KiB buffer)
            payload = bytes((i * 131 + 17) & 0xFF for i in range(150 * 1024))
            sample.write_bytes(payload)
            for start, length in [(0, 17), (1024, 70000), (140000, 13600), (150 * 1024 - 5, 5)]:
                with open(sample, "rb") as fh:
                    r = subprocess.run([qemu, str(nxrange), str(start), str(length)],
                                       stdin=fh, capture_output=True, timeout=10)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stdout, payload[start:start + length])
            # Invalid args refused
            r_bad = subprocess.run([qemu, str(nxrange), "abc", "10"], capture_output=True, timeout=10)
            self.assertNotEqual(r_bad.returncode, 0)

    def test_lut_hot_switch_skips_redundant_registry_writes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ks = root / "ks"
            (ks / "lut").mkdir(parents=True)
            looks = root / "card/looks"
            looks.mkdir(parents=True)
            (looks / "a.bin").write_bytes(bytes(19712))
            (looks / "b.bin").write_bytes(bytes(19712))
            calls = root / "calls"
            def tool(rel, body):
                p = ks / rel
                p.write_text("#!/bin/sh\n" + body + "\n")
                p.chmod(0o755)
            tool("busybox", 'cmd=$1; shift; exec "$cmd" "$@"')
            tool("lut/nx_slotwrite.arm",
                 'echo "SLOT $*" >> "$CALLS"\n'
                 '[ "$1" = read ] && { printf orig > "$3"; echo "SLOT dumped"; exit 0; }\n'
                 'echo "READBACK ok"')
            tool("lut/nx_regtabwrite.arm", 'echo "REGT $*" >> "$CALLS"\necho "READBACK ok"')
            shutil.copy(REPO / "scripts/nxstore.sh", ks / "nxstore.sh")
            src = (REPO / "scripts/lut.sh").read_text(encoding="utf-8")
            src = src.replace("/opt/usr/nx-ks", str(ks)).replace("/mnt/mmc", str(root / "card"))
            s = root / "lut.sh"
            s.write_text(src, encoding="utf-8")
            env = dict(os.environ, NX_RAM=str(root / "ram"), NX_BB=str(ks / "busybox"),
                       CALLS=str(calls), LUT_NOKICK="1")
            # 1st apply: full commit (writes View4/Still6/BV12)
            r1 = subprocess.run(["sh", str(s), "apply", "a"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)
            c1 = calls.read_text().splitlines()
            self.assertEqual(sum(x.startswith("REGT ") for x in c1), 3)
            # 2nd apply: hot switch (ONLY slotwrite, zero REGT calls!)
            calls.write_text("")
            r2 = subprocess.run(["sh", str(s), "apply", "b"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
            c2 = calls.read_text().splitlines()
            self.assertEqual(sum(x.startswith("SLOT write") for x in c2), 1)
            self.assertEqual(sum(x.startswith("REGT ") for x in c2), 0)
            # After off, next apply does full commit again
            r3 = subprocess.run(["sh", str(s), "off"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(r3.returncode, 0, r3.stdout + r3.stderr)
            calls.write_text("")
            r4 = subprocess.run(["sh", str(s), "apply", "a"], env=env, capture_output=True, text=True, timeout=10)
            self.assertEqual(r4.returncode, 0, r4.stdout + r4.stderr)
            c4 = calls.read_text().splitlines()
            self.assertEqual(sum(x.startswith("REGT ") for x in c4), 3)

    def test_arm_slotwrite_and_lutptr_bounds_under_qemu(self):
        qemu = shutil.which("qemu-arm-static")
        if not qemu:
            self.skipTest("qemu-arm-static not installed")
        # 1) nx_slotwrite.arm must refuse wraparound address 0xFFFFF000 and bad hex
        r1 = subprocess.run(
            [qemu, str(REPO / "scripts/lut/nx_slotwrite.arm"), "read", "0xFFFFF000", "/tmp/x"],
            capture_output=True, text=True, timeout=10,
        )
        self.assertNotEqual(r1.returncode, 0)
        self.assertIn("REFUSE", r1.stdout)
        r2 = subprocess.run(
            [qemu, str(REPO / "scripts/lut/nx_slotwrite.arm"), "read", "0x81119f00xyz", "/tmp/x"],
            capture_output=True, text=True, timeout=10,
        )
        self.assertNotEqual(r2.returncode, 0)
        self.assertIn("REFUSE", r2.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
