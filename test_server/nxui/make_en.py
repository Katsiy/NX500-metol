#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_en.py -- 从 NXUI C 模块生成英文源码 out/en/*.c（只替换字符串字面量）。

为什么用"生成"而不是在源码里加 #ifdef：
  * UI 模块散落百余条用户可见中文，改 #ifdef 会污染每一处；
  * 生成器能机械校验"是否还有漏翻的中文"，翻译单独放 i18n/en.json，改文案不动 C；
  * 注释里的中文不受影响（只替换带引号的字面量）。

用法：
  python3 make_en.py            # 生成 out/en/*.c 并报告
  python3 make_en.py --check    # 只检查覆盖率，不写文件
"""
import json
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
SRCS = [
    "nxui.c",
    "nxui_focus.c",
    "nxui_favorites.c",
    "nxui_presets.c",
    "nxui_input.c",
    "nxui_render.c",
]
TABLE = HERE / "i18n" / "en.json"
OUT_DIR = HERE / "out" / "en"

CJK = re.compile("[\u4e00-\u9fff]")
LIT = re.compile(r'"((?:[^"\\]|\\.)*)"')


def unescape(s: str) -> str:
    return s.replace('\\"', '"').replace("\\\\", "\\")


def escape(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def mask_comments(src: str) -> str:
    """把 // 与 /* */ 注释整段换成空格（换行保留），长度与原文一一对应。"""
    out = list(src)
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            j = src.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif c == "/" and i + 1 < n and src[i + 1] == "*":
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            for k in range(i, j):
                if src[k] != "\n":
                    out[k] = " "
            i = j
        elif c in "\"'":
            quote = c
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                    continue
                if src[i] == quote:
                    i += 1
                    break
                i += 1
        else:
            i += 1
    return "".join(out)


def translate_file(name: str, table: dict, missing: list, used: set) -> str:
    src = (HERE / name).read_text(encoding="utf-8")
    masked = mask_comments(src)
    out = []
    prev = 0

    def repl(m: re.Match) -> str:
        text = unescape(m.group(1))
        if not CJK.search(text):
            return m.group(0)
        if text not in table:
            missing.append((name, text, masked[: m.start()].count("\n") + 1))
            return m.group(0)
        used.add(text)
        return '"' + escape(table[text]) + '"'

    for m in LIT.finditer(masked):
        out.append(src[prev:m.start()])
        out.append(repl(m))
        prev = m.end()
    out.append(src[prev:])
    out_text = "".join(out)

    rest = mask_comments(out_text)
    rest = LIT.sub('""', rest)
    if CJK.search(rest):
        hit = CJK.search(rest)
        line = rest[: hit.start()].count("\n") + 1
        raise RuntimeError(f"!! {name}:{line} 仍有字面量外的中文")
    return out_text


def main() -> int:
    table = json.loads(TABLE.read_text(encoding="utf-8"))
    missing, used = [], set()
    outputs = {}
    for name in SRCS:
        outputs[name] = translate_file(name, table, missing, used)

    if missing:
        print("!! 缺翻译 %d 条：" % len(missing))
        for fname, s, line in missing:
            print("    %s:%d  %s" % (fname, line, s))
        return 2

    unused = sorted(set(table) - used)
    print("替换 %d 条（%d 个文件）；表内未用 %d 条" % (len(used), len(SRCS), len(unused)))
    for s in unused[:10]:
        print("   未用:", s)

    if "--check" in sys.argv:
        return 0

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for name, out_text in outputs.items():
        dst = OUT_DIR / name
        dst.write_text(f"/* 由 make_en.py 从 {name} 生成，勿手改。文案见 i18n/en.json */\n" + out_text,
                       encoding="utf-8")
    print("已写:", OUT_DIR)
    return 0


if __name__ == "__main__":
    sys.exit(main())
