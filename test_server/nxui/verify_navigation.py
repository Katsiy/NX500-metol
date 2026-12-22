"""Real X11 clicks through production menus, with no camera/backend calls.

Run after build.sh host/arm/en. All binaries use --dry-run in an isolated Xvfb.
"""
from pathlib import Path
import json
import os
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUT = HERE / 'out'
RF = Path(os.environ.get('NXUI_ROOTFS', '/opt/nxks2/rootfs-112'))


def main():
    records = []
    with tempfile.TemporaryDirectory(prefix='nxui-navigation-') as folder:
        work = Path(folder)
        env = dict(os.environ, DISPLAY=':95', LC_ALL='C', LANG='C',
                   LD_LIBRARY_PATH=str(OUT / 'deps/usr/lib/x86_64-linux-gnu'))
        conf = work / 'fonts.conf'
        conf.write_text(f'<?xml version="1.0"?><fontconfig><dir>{RF}/usr/share/fonts</dir><cachedir>{work}/fonts</cachedir></fontconfig>')
        env['FONTCONFIG_FILE'] = str(conf)
        serverenv = dict(env, LD_PRELOAD=str(OUT / 'xvfb_local_paths.so'),
                         NXUI_XKB_BINDIR=str(OUT / 'deps/usr/bin'))
        with (work / 'xvfb.log').open('w') as serverlog:
            server = subprocess.Popen([str(OUT / 'deps/usr/bin/Xvfb'), ':95', '-screen', '0',
                                       '720x480x24', '-nolisten', 'tcp', '-ac', '-fp',
                                       str(OUT / 'deps/usr/share/fonts/X11/misc')],
                                      env=serverenv, stdout=serverlog, stderr=subprocess.STDOUT)
            try:
                time.sleep(.5)
                assert server.poll() is None, (work / 'xvfb.log').read_text()
                subprocess.run(['gcc', '-std=c99', '-O0', '-I'+str(HERE),
                                '-I'+str(OUT/'deps/usr/include'),
                                '-I'+str(OUT/'deps/usr/include/freetype2'),
                                str(HERE/'test_engine_argv.c'),
                                str(HERE/'nxui_focus.c'), str(HERE/'nxui_favorites.c'),
                                str(HERE/'nxui_presets.c'), str(HERE/'nxui_input.c'),
                                str(HERE/'nxui_render.c'),
                                str(HERE/'nxui_model.c'),
                                str(HERE/'nxui_services.c'), '-o', str(work/'argv-test'),
                                '-L'+str(OUT/'deps/usr/lib/x86_64-linux-gnu'),
                                '-l:libX11.so.6', '-l:libXft.so.2', '-l:libfontconfig.so.1',
                                '-l:libfreetype.so.6'], check=True)
                engine = work/'engine.sh'
                engine.write_text('printf "<%s>\\n" "$@"\n')
                result = subprocess.run([str(work/'argv-test'), str(work), str(engine)],
                                        env=env, check=True, text=True, capture_output=True)
                assert result.stdout.splitlines() == ['<blend>', '<Look With Spaces.bin>',
                                                      '<50>', '<look & echo MARKER>', '<25>'], result
                records.append(dict(case='engine-argv', result='PASS'))
                subprocess.run([str(OUT/'nxui'), '--dry-run', '--root', str(REPO/'scripts'),
                                '--menu', 'gui_ini.NX500', '--recipes', str(OUT/'recipes.txt'),
                                '--snapshot', str(OUT/'menu-highlight.ppm')], env=env,
                               check=True, capture_output=True, timeout=10)
                for tab in ('lut', 'pw'):
                    subprocess.run([str(OUT/'nxui'), '--dry-run', '--root', str(REPO/'scripts'),
                                    '--recipes', str(OUT/'recipes.txt'), '--lut-recipes', str(OUT/'recipes.txt'),
                                    '--tab', tab, '--snapshot', str(OUT/f'{tab}-highlight.ppm')],
                                   env=env, check=True, capture_output=True, timeout=10)

                def exercise(name, binary, root, initial, steps, arm=False, theme='default'):
                    runenv = dict(env, NXUI_THEME=theme)
                    prefix = [str(binary)]
                    input_prefix = [str(OUT / 'test_input')]
                    if arm:
                        runenv['LD_LIBRARY_PATH'] = f'{RF}/usr/lib:{RF}/lib'
                        prefix = ['qemu-arm-static', '-L', str(RF), str(binary)]
                        input_prefix = ['qemu-arm-static', '-L', str(RF), str(OUT / 'test_input.arm')]
                    logfile = work / f'{name}.log'
                    with logfile.open('w') as stream:
                        panel = subprocess.Popen(prefix + ['--dry-run', '--root', str(root), '--menu', initial,
                                                            '--recipes', str(OUT / 'recipes.txt'),
                                                            '--lifetime-ms', '20000'], env=runenv,
                                                 stdout=stream, stderr=subprocess.STDOUT)
                        def until(fragment, previous=0):
                            for _ in range(160):
                                text = logfile.read_text()
                                if text.count(fragment) > previous:
                                    time.sleep(.08)
                                    return
                                assert panel.poll() is None, text
                                time.sleep(.025)
                            raise AssertionError(f'{name}: missing {fragment}\n{logfile.read_text()}')
                        try:
                            until('READY')
                            for x, y, fragment in steps:
                                before = logfile.read_text().count(fragment) if fragment else 0
                                action = ['key', str(y)] if x == 'key' else ['click', str(x), str(y), '40']
                                subprocess.run(input_prefix + action,
                                               env=runenv, check=True, timeout=6)
                                if fragment:
                                    until(fragment, before)
                                else:
                                    time.sleep(.2)
                            subprocess.run(input_prefix + ['click', '576', '20', '40'],
                                           env=runenv, check=True, timeout=6)
                            panel.wait(timeout=8)
                            assert panel.returncode == 0, logfile.read_text()
                        finally:
                            if panel.poll() is None:
                                panel.terminate()
                                panel.wait(timeout=8)
                    (OUT / f'navigation-{name}.log').write_text(logfile.read_text())
                    records.append(dict(case=name, clicks=len(steps), result='PASS'))

                # Production order: root -> video -> resolution mappings.
                for name, binary, root, arm in [
                    ('host-zh', OUT/'nxui', REPO/'scripts', False),
                    ('arm-zh', REPO/'scripts/nxui/nxui.arm', REPO/'scripts', True),
                    ('arm-en', REPO/'scripts/nxui/nxui_en.arm', REPO/'i18n/en/scripts', True),
                ]:
                    exercise(name, binary, root, 'gui_ini.NX500', [
                        (360, 105, 'gui_video.NX500 items='),
                        (125, 55, 'gui_res.NX500 items=8'),
                        (360, 20, 'gui_video.NX500 items='),
                        (360, 20, 'gui_ini.NX500 items=6'),
                        (590, 105, 'gui_network.NX500 items=5'),
                        (360, 55, 'gui_wifi_ap.NX500 items='),
                        (360, 20, 'gui_network.NX500 items=5'),
                        (360, 20, 'gui_ini.NX500 items=6'),
                    ], arm=arm, theme='native')
                    exercise(name + '-keys', binary, root, 'gui_ini.NX500', [
                        ('key', 'Down', 'MENU_CURSOR index=3'),
                        ('key', 'Right', 'MENU_CURSOR index=4'),
                        ('key', 'Return', 'gui_video.NX500 items='),
                        ('key', 'Right', 'MENU_CURSOR index=1'),
                        ('key', 'Left', 'MENU_CURSOR index=0'),
                        ('key', 'Return', 'gui_res.NX500 items=8'),
                        ('key', 'Down', 'MENU_CURSOR index=3'),
                        ('key', 'Up', 'MENU_CURSOR index=0'),
                        ('key', 'Escape', 'gui_video.NX500 items='),
                        ('key', 'Escape', 'gui_ini.NX500 items=6'),
                    ], arm=arm, theme='native')

                exercise('shared-vlog', OUT/'nxui', REPO/'scripts', 'gui_video.NX500', [
                    (590, 55, 'gui_vlog.NX500 items='),
                    (360, 20, 'gui_video.NX500 items='),
                ])
                exercise('direct-submenu', OUT/'nxui', REPO/'scripts', 'gui_res.NX500', [
                    (360, 20, 'gui_video.NX500 items='),
                ])

                fixture = work/'pages'
                fixture.mkdir()
                (fixture/'gui_ini.NX500').write_text(''.join(f'button|Item{i}| \n' for i in range(12)) +
                                                       'button|Child|@gui_child.NX500\n')
                (fixture/'gui_child.NX500').write_text('button|Missing|@gui_missing.NX500\n'
                                                       'button|GO BACK|@gui_ini.NX500\n')
                exercise('page-and-failure', OUT/'nxui', fixture, 'gui_ini.NX500', [
                    (590, 230, ''),
                    (125, 55, 'gui_child.NX500 items=1'),
                    (125, 55, 'MENU FAIL parse'),
                    (360, 20, 'gui_ini.NX500 items=13'),
                    (125, 55, 'ACTION item=12'),
                ])
            finally:
                server.terminate()
                server.wait(timeout=6)
    print(json.dumps(records, ensure_ascii=False, indent=2))
    (OUT/'navigation-results.json').write_text(json.dumps(records, ensure_ascii=False, indent=2)+'\n')


if __name__ == '__main__':
    main()
