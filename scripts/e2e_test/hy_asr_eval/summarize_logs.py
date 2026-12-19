#!/usr/bin/env python3
"""把 probe_engine.py / probe_hotword_table.py 的结果日志汇成一张表（Markdown）。

逐条解析「OK <clip> … cer= … tail= …」行，重算 CER 均值与尾延迟/首字延迟分位；
results/ 里的 SUMMARY.md 数字全部由本脚本产出，改结果文件后重跑即可对账。
分位数为最近秩（common.percentile）。

  python summarize_logs.py results/2026-12-15/*.txt
  python summarize_logs.py results/2026-12-15/A_16k_zh_ogg.txt --long-clip-seconds 10
  python summarize_logs.py A.txt H1.txt --merge "通用31" A.txt H1.txt      # 多份日志并成一行
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import percentile  # noqa: E402

# 「OK   clip r1 dur=1.94s cer=0.0000 first_partial=678ms tail=104ms partials=5」（probe_engine）
ROW_ENGINE = re.compile(
    r"^OK\s+(\S+)(?:\s+r\d+)?(?:\s+dur=([\d.]+)s)?\s+cer=([\d.]+)(?:\s+first_partial=(\d+)ms)?"
    r"\s+tail=(\d+)ms(?:\s+fp=(\d+)ms)?")
# 末行上下文，三种历史写法：
#   「== engine=16k_zh format=ogg: …」
#   「== engine=Hy-ASR format=pcm hw_mode=baseline: …」
#   「== engine=Hy-ASR hotword_id(table): …」
CTX = re.compile(r"^==\s+engine=(\S+)\s+(?:format=(\S+)(?:\s+hw_mode=(\w+))?\s*:|hotword_id=\(table\))")
FAIL = re.compile(r"^FAIL\s+")
HW_LABELS = {"": "无", "baseline": "无", "direct_small": "hotword_list",
             "hotword_table": "hotword_id 表", "mixed": "仅热词条目带"}


def parse(path: Path) -> dict:
    cers, tails, firsts, dur_tails = [], [], [], []
    fails = 0
    context = {"engine": "", "format": "", "hw_mode": ""}
    for line in path.read_text(encoding="utf-8").splitlines():
        m = ROW_ENGINE.match(line)
        if m:
            clip, dur, cer_s, first, tail, fp = m.groups()
            cers.append(float(cer_s))
            tails.append(float(tail))
            firsts.append(float(first or fp))
            if dur:
                dur_tails.append((float(dur), float(tail)))
            continue
        if FAIL.match(line):
            fails += 1
            continue
        m = CTX.match(line)
        if m:
            engine, fmt, hw_mode = m.groups()
            if fmt is None:  # 「hotword_id(table)」写法
                fmt, hw_mode = "", "hotword_table"
            # 首轮日志的末行没有 hw_mode 字段，含义与 baseline（不带热词）相同
            context = {"engine": engine, "format": fmt, "hw_mode": hw_mode or "baseline"}
    return {"file": path.name, "cers": cers, "tails": tails, "firsts": firsts,
            "dur_tails": dur_tails, "fails": fails, **context}


def merge(label: str, parts: list[dict]) -> dict:
    """把多份同引擎日志并成一组（如 general21 + other10 = 全部通用语料）。"""
    first = parts[0]
    modes = {part["hw_mode"] for part in parts}
    merged = {"file": label, "engine": first["engine"], "format": first["format"],
              "hw_mode": first["hw_mode"] if len(modes) == 1 else "mixed"}
    for key in ("cers", "tails", "firsts", "dur_tails"):
        merged[key] = [item for part in parts for item in part[key]]
    merged["fails"] = sum(part["fails"] for part in parts)
    return merged


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+", type=Path)
    ap.add_argument("--long-clip-seconds", type=float, default=0.0,
                    help=">0 时额外给出 ≥ 该时长语料的尾延迟 max")
    ap.add_argument("--merge", action="append", nargs="+", metavar=("LABEL", "LOG"),
                    default=[], help="把多份日志并成一行：--merge 标签 日志1 日志2 …")
    args = ap.parse_args()
    with_long = args.long_clip_seconds > 0
    print("| 日志 | 引擎 | 上行 | 热词 | 条数 | CER 均值 | 尾延迟 p50 | p95 | max | 首字 p50 | max |"
          + (" 长句尾延迟 max |" if with_long else ""))
    print("|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|" + ("---:|" if with_long else ""))
    parsed = {path.resolve(): parse(path) for path in args.logs}
    rows = [parsed[path.resolve()] for path in args.logs]
    for group in args.merge:
        label, files = group[0], [Path(f) for f in group[1:]]
        for f in files:
            parsed.setdefault(f.resolve(), parse(f))
        rows.append(merge(label, [parsed[f.resolve()] for f in files]))
    for r in rows:
        hw = HW_LABELS.get(r["hw_mode"], r["hw_mode"])
        long_cell = " - |" if with_long else ""
        if not r["cers"]:
            print(f"| {r['file']} | {r['engine'] or '-'} | {r['format'] or '-'} | {hw} |"
                  f" 0（失败 {r['fails']}） | - | - | - | - | - | - |{long_cell}")
            continue
        if with_long:
            long_tails = [tail for dur, tail in r["dur_tails"] if dur >= args.long_clip_seconds]
            if long_tails:
                long_cell = f" {max(long_tails):.0f} ms (n={len(long_tails)}) |"
        print(f"| {r['file']} | {r['engine']} | {r['format'] or '-'} | {hw} | {len(r['cers'])}"
              + (f"（失败 {r['fails']}）" if r["fails"] else "")
              + f" | {sum(r['cers']) / len(r['cers']):.2%} | {percentile(r['tails'], 50):.0f} ms"
              f" | {percentile(r['tails'], 95):.0f} ms | {max(r['tails']):.0f} ms"
              f" | {percentile(r['firsts'], 50):.0f} ms | {max(r['firsts']):.0f} ms |{long_cell}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
