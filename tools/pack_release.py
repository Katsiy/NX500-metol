#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
pack_release.py -- 把当前 mod 打包为可直接解压到 SD 卡根的发布 zip。

产物：
  dist/Metol-<version>.zip          中文包（默认）
  dist/Metol-<version>-EN.zip       英文包（--lang en）
  dist/<zip>.md5                    校验值（贴进 Release notes）

用法：
  python tools/pack_release.py                 # 中文包
  python tools/pack_release.py --lang en       # 英文包（菜单/README/面板二进制换成英文）
  python tools/pack_release.py --list          # 只打印将被打包的文件清单

设计原则：
  * 只打"相机真正需要的"：SD 根触发三件套 + scripts/ + 卸载包 + 顶层说明文件
  * 不打：raw8/ .uploads/ backup*/ docs/ test_server/ .git* （含固件镜像/实验产物/内部文档）
  * 过滤开发垃圾（__pycache__ / *.pyc / 编辑器临时文件）
  * 英文包 = 同一棵树 + i18n/en/ 覆盖层 + nxui_en.arm 顶替 nxui.arm + README 换位
"""
import os
import re
import sys
import zipfile
import hashlib
import subprocess
from datetime import datetime

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(REPO)

ROOT_FILES = [
    'install.sh', 'info.tg', 'nx_cs.adj',
    'README.md', 'README_EN.md', 'VERSION', 'LICENSE', 'ATTRIBUTION.md', 'SYNC.md',
]
ROOT_DIRS = ['scripts', 'looks', 'uninstall_pkg', 'metol-extensions', 'recovery']

EXCLUDE_DIRS = {'__pycache__', '.git', '.github', '.workbuddy', 'node_modules', '.idea'}
# 相机包不该带 PC 侧产物、开发源码、测试夹具、重复系统库及已由 Reframe 原生接管的组件：
#   portrait6/EyeAF 已直接由 Reframe 固件实现，Metol 发布包不再携带；
#   rvf-pc 是 Windows PC 端工具；wifi/src、rvf041/src、v2-src、nx-hist-src、
#   nx-eshutter-sound-src 是 C 源码/补丁文档，仓库完整保留（AGPL），运行期不需要进相机。
EXCLUDE_PATH_PREFIXES = (
    'metol-extensions/portrait6/',
    'metol-extensions/rvf-pc/',
    'metol-extensions/rvf041/src/',
    'scripts/nx-rc/wifi/src/',
    'scripts/nx-rc/v2-src/',
    'scripts/nx-hist-src/',
    'scripts/nx-eshutter-sound-src/',
)
EXCLUDE_FILE_RE = re.compile(
    r'(\.pyc$|\.pyo$|\.swp$|\.orig$|\.rej$|~$|^\.DS_Store$|^Thumbs\.db$|^\.gitignore$|\.log$)'
)

# 额外附件（源路径 → zip 内路径）：随包分发、但不属于 SD 根主树（如 A2 固件补丁镜像）
EXTRA_ASSETS = [
    ('fw/v1.12/a2/p7_a2.bin', 'patch-a2/p7_a2.bin'),
    ('fw/v1.12/a2/README-A2.md', 'patch-a2/README-A2.md'),
    ('fw/v1.12/a2/README-A2_EN.md', 'patch-a2/README-A2_EN.md'),
]

EN_OVERLAY = 'i18n/en'          # 英文覆盖层：i18n/en/scripts/xxx → scripts/xxx
EN_PANEL = ('scripts/nxui/nxui_en.arm', 'scripts/nxui/nxui.arm')

# 英文面板必须认识的命令行开关 —— 与 scripts/nxui.sh 里那串 `set --` 一一对应。
# ★ 2026-11-27 加这道门：1.15.8 起启动器开始传 --lut-recipes / --lut-engine /
#   --lut-recipes-vlog，而英文包里的 nxui_en.arm 还是 11-14 编的，参数表里没有
#   这三项 ⇒ 走到 else 分支打一行 Usage 就 return 2，面板一次都没起来。
#   症状是「双击 EV 没反应、没有菜单可卸载」，而打包脚本当时只检查文件在不在。
EN_PANEL_ARGS = (b'--lut-recipes', b'--lut-engine', b'--lut-recipes-vlog', b'--tab')
EN_PANEL_SRC = [
    'test_server/nxui/nxui_internal.h',
    'test_server/nxui/nxui.c',
    'test_server/nxui/nxui_focus.c',
    'test_server/nxui/nxui_favorites.c',
    'test_server/nxui/nxui_presets.c',
    'test_server/nxui/nxui_input.c',
    'test_server/nxui/nxui_render.c',
    'test_server/nxui/nxui_model.c',
    'test_server/nxui/nxui_services.c',
    'test_server/nxui/i18n/en.json',
]


def check_en_panel():
    """打包英文包之前先证明这个二进制与当前源码同代，且认得启动器的全部参数。"""
    src, _dst = EN_PANEL
    if not os.path.isfile(src):
        return '缺 %s —— 英文面板没编？先跑 test_server/nxui/build.sh arm-en' % src
    blob = open(src, 'rb').read()
    lost = [a.decode() for a in EN_PANEL_ARGS if a not in blob]
    if lost:
        return ('%s 不认识这些开关：%s\n'
                '  启动器会传它们，面板会打一行 Usage 后 return 2（双击 EV 无反应）。\n'
                '  重新编译：cd test_server/nxui && bash build.sh arm-en'
                % (src, ', '.join(lost)))
    t_panel = os.path.getmtime(src)
    for f in EN_PANEL_SRC:
        if os.path.isfile(f) and os.path.getmtime(f) > t_panel + 1:
            return ('%s 比 %s 旧 —— 面板源码改过但英文二进制没重编。\n'
                    '  重新编译：cd test_server/nxui && bash build.sh arm-en' % (src, f))
    return None



def version():
    for line in open('VERSION', encoding='utf-8'):
        m = re.match(r'^version\s+(\S+)', line.strip())
        if m:
            return m.group(1)
    return 'unknown'


def git(*args):
    try:
        return subprocess.check_output(['git'] + list(args), stderr=subprocess.DEVNULL,
                                       text=True).strip()
    except Exception:
        return ''


def collect(variant='factory'):
    out = []
    for f in ROOT_FILES:
        if os.path.isfile(f):
            out.append(f)
        else:
            print('  ! 缺失（跳过）:', f)
    for d in ROOT_DIRS:
        for base, dirs, files in os.walk(d):
            dirs[:] = [x for x in dirs if x not in EXCLUDE_DIRS]
            for fn in sorted(files):
                p = os.path.join(base, fn).replace('\\', '/')
                if p.startswith(EXCLUDE_PATH_PREFIXES):
                    continue
                # 固件变体：两个 gamma 闭包互斥，只带当前变体的那一棵（Reframe 同时带 V1.53 与 V1.70）
                if variant == 'factory' and (
                    p.startswith('metol-extensions/log117-reframe/')
                    or p.startswith('metol-extensions/log117-reframe-v170/')
                ):
                    continue
                if variant == 'reframe' and (
                    p.startswith('metol-extensions/log117/')
                    or p.startswith('scripts/nx-rc/wifi/bin/')
                    or p.startswith('scripts/nx-rc/wifi/modules/')
                ):
                    continue
                if EXCLUDE_FILE_RE.search(fn):
                    continue
                out.append(p)
    return sorted(set(out))


def md5_bytes(data):
    return hashlib.md5(data).hexdigest()


def md5(path):
    with open(path, 'rb') as fh:
        return md5_bytes(fh.read())


def build_entries(files, extras, lang):
    """返回 {zip 内路径: bytes}。lang=en 时套覆盖层、换 README、换面板二进制。"""
    entries = {}
    for f in files:
        with open(f, 'rb') as fh:
            entries[f] = fh.read()
    for s, d in extras:
        with open(s, 'rb') as fh:
            entries[d] = fh.read()
    # 保证机内 scripts/VERSION 永远与仓库根 VERSION 同步，避免菜单「Metol 版本」显示旧版本号
    if 'VERSION' in entries:
        entries['scripts/VERSION'] = entries['VERSION']

    if lang != 'en':
        # 中文包不带英文面板二进制（省 470 KB，也避免两份 arm 混淆）
        entries.pop(EN_PANEL[0], None)
        return entries

    # 1) 覆盖层：i18n/en/** → 同名相对路径
    for base, dirs, names in os.walk(EN_OVERLAY):
        dirs[:] = [x for x in dirs if x not in EXCLUDE_DIRS]
        for fn in names:
            src = os.path.join(base, fn)
            rel = os.path.relpath(src, EN_OVERLAY).replace('\\', '/')
            with open(src, 'rb') as fh:
                entries[rel] = fh.read()
            print('  EN overlay:', rel)

    # 2) 面板二进制：nxui_en.arm 顶替 nxui.arm，原英文件不进包
    src, dst = EN_PANEL
    if src in entries:
        entries[dst] = entries.pop(src)
    else:
        print('  ! 缺 %s —— 英文面板没编？先跑 test_server/nxui/build.sh en' % src)

    # 3) README：英文版当主文档，中文版留成 README.zh-CN.md
    if 'README_EN.md' in entries and 'README.md' in entries:
        en = entries.pop('README_EN.md')
        zh = entries['README.md']
        entries['README.md'] = en
        entries['README.zh-CN.md'] = zh

    return entries


def main():
    lang = 'zh'
    if '--lang' in sys.argv:
        lang = sys.argv[sys.argv.index('--lang') + 1]
    variant = 'factory'
    if '--variant' in sys.argv:
        variant = sys.argv[sys.argv.index('--variant') + 1]
    if variant not in ('factory', 'reframe'):
        print('!! --variant 只能是 factory 或 reframe')
        return 2
    ver = version()
    files = collect(variant)
    extras = [(s, d) for s, d in EXTRA_ASSETS if os.path.isfile(s)]

    if '--list' in sys.argv:
        for f in files:
            print('%9d  %s' % (os.path.getsize(f), f))
        for s, d in extras:
            print('%9d  %s  <- %s' % (os.path.getsize(s), d, s))
        print('共 %d 个文件（lang=%s, variant=%s）' % (len(files) + len(extras), lang, variant))
        return

    entries = build_entries(files, extras, lang)
    if lang == 'en':
        bad = check_en_panel()
        if bad:
            print('!! 英文包中止：' + bad)
            return 2
    suffix = '' if lang == 'zh' else '-' + lang.upper()
    vsuffix = '' if variant == 'factory' else '-reframe'
    os.makedirs('dist', exist_ok=True)
    zpath = os.path.join('dist', 'Metol-%s%s%s.zip' % (ver, vsuffix, suffix))

    if variant == 'factory':
        marker = (
            'Metol 包目标固件 / package target firmware\n'
            '==========================================\n'
            'variant : factory（原厂适用）\n'
            'target  : Samsung NX500 原厂 1.12（di-camera-app / p7 未改装）\n'
            '\n'
            '判定 / detection\n'
            '  gamma-log117-install.sh 读 /usr/lib/libnx500_native_features.so 判断：\n'
            '  存在 = Reframe ⇒ 本包会被拒（VARIANT_MISMATCH），请改用 -reframe 包。\n'
            '  absent = stock 1.12 ⇒ 安装 log117 闭包（原厂 app 指纹 0x24e04871）。\n'
            '\n'
            '两个变体只差 3 个二进制 + 3 个脚本的 SHA 链，其余逐字节相同。\n'
            'The two variants differ only in the gamma closure; everything else is identical.\n')
    else:
        marker = (
            'Metol 包目标固件 / package target firmware\n'
            '==========================================\n'
            'variant : reframe（Reframe 适用）\n'
            'target  : 已刷 Reframe V1.53 及以后的 NX500\n'
            '          （/usr/lib/libnx500_native_features.so 存在，di-camera-app 已重编）\n'
            '\n'
            '为什么需要单独的包 / why a separate package\n'
            '  Reframe 的 di-camera-app 打了 81 处 .text 补丁（2499 字节），gamma 引擎\n'
            '  第一跳硬校验原厂 app 指纹 fingerprint(app, 4773516, 0x24e04871) 会失败，\n'
            '  V-Log 报 CAMERA_IDENTITY_UNAVAILABLE。本包把该常量换成 Reframe app 的\n'
            '  0xeae0725a，并放行 gamma-life 的入口身份阻断；其余行为不变。\n'
            '\n'
            '两个变体只差 3 个二进制 + 3 个脚本的 SHA 链，其余逐字节相同。\n'
            'The two variants differ only in the gamma closure; everything else is identical.\n')
    entries['PACKAGE-VARIANT.txt'] = marker.encode('utf-8')

    commit = git('rev-parse', '--short', 'HEAD')
    branch = git('rev-parse', '--abbrev-ref', 'HEAD')
    manifest = [
        'Metol release manifest',
        '======================',
        'version      : %s' % ver,
        'language     : %s' % lang,
        'variant      : %s (%s)' % (variant, 'stock 1.12' if variant == 'factory' else 'Reframe V1.53+'),
        'git commit   : %s (%s)' % (commit, branch),
        'built at     : %s' % datetime.now().strftime('%Y-%m-%d %H:%M:%S'),
        'install      : 解压到 SD 卡根目录 -> 插卡自动安装/增量同步',
        '               (install.sh 会把 scripts/ 同步到相机 /opt/usr/nx-ks/)',
        '               unzip to the SD-card root -> insert the card to install/sync',
        '',
        '%9s  %-32s  %s' % ('size', 'md5', 'path'),
        '-' * 78,
    ]
    for name in sorted(entries):
        data = entries[name]
        manifest.append('%9d  %-32s  %s' % (len(data), md5_bytes(data), name))
    manifest.append('')
    manifest.append('共 %d 个文件（不含 manifest）' % len(entries))
    manifest.append('本包不含 raw8/ .uploads/ docs/ test_server/ 等逆向产物（见仓库）。')

    with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in sorted(entries):
            z.writestr(name, entries[name])
        z.writestr('Metol-MANIFEST.txt', '\n'.join(manifest) + '\n')

    size = os.path.getsize(zpath)
    print('已生成: %s  (%.1f MB, %d 文件 + manifest, lang=%s, variant=%s)' %
          (zpath, size / 1048576.0, len(entries), lang, variant))
    print('md5   : %s' % md5(zpath))
    with open(zpath + '.md5', 'w', encoding='utf-8') as fh:
        fh.write('%s  %s\n' % (md5(zpath), os.path.basename(zpath)))
    print('校验  : %s.md5' % zpath)


if __name__ == '__main__':
    # 必须过 sys.exit：入口裸调 main() 时 return 2 会被解释器丢掉，
    # 英文包被拒（check_en_panel 失败）仍以 0 退出，自动发布流程会误判成功。
    sys.exit(main() or 0)
