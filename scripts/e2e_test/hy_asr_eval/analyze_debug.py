#!/usr/bin/env python3
"""分析 replay_debug.py 的转写结果。

默认在终端打印：各变体的成功数/空结果数/延迟分位，以及两两差异（含差异片段——那是
用户真实语音，只能看终端）。要入库的聚合统计用 --aggregate-json 导出（不含任何转写）。

  python analyze_debug.py --input /tmp/hy_asr_eval/debug_replay.json
  python analyze_debug.py --input ... --aggregate-only --aggregate-json real_device_summary.json
"""
from __future__ import annotations

import argparse
import difflib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import normalize_text, percentile  # noqa: E402  须先于 asr_bench（它把 scripts/e2e_test 加进 sys.path）
from asr_bench.metrics import cer  # noqa: E402

VARIANT_LABELS = {
    "zh_prod": "现网 16k_zh 无热词",
    "zh_hw": "16k_zh + 热词",
    "hy_base": "Hy-ASR 无热词",
    "hy_hw": "Hy-ASR + 热词",
}
PAIRS = [("zh_prod", "zh_hw"), ("zh_prod", "hy_base"), ("hy_base", "hy_hw")]


def fragments(a: str, b: str, context: int = 7) -> list[str]:
    out = []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if tag == "equal":
            continue
        out.append(f"{tag}: …{a[max(0, i1 - context):i1]}【{a[i1:i2]} ‖ {b[j1:j2]}】{a[i2:i2 + context]}…")
    return out


def variant_stats(rows: list[dict], tag: str) -> dict:
    oks = [r for r in rows if r[tag]["ok"]]
    tails = [r[tag]["tl"] for r in rows if r[tag]["tl"] is not None]
    firsts = [r[tag]["fp"] for r in rows if r[tag]["fp"] is not None]
    return {
        "label": VARIANT_LABELS.get(tag, tag),
        "ok": len(oks),
        "empty": sum(1 for r in oks if not normalize_text(r[tag]["text"])),
        "tail_p50_ms": round(percentile(tails, 50)),
        "tail_max_ms": round(max(tails)) if tails else None,
        "first_partial_p50_ms": round(percentile(firsts, 50)),
    }


def pair_stats(rows: list[dict], x: str, y: str) -> dict:
    comparable = [r for r in rows if r[x]["ok"] and r[y]["ok"]]
    same = sum(1 for r in comparable
               if normalize_text(r[x]["text"]) == normalize_text(r[y]["text"]))
    return {"x": x, "y": y, "comparable": len(comparable),
            "identical_after_normalization": same, "differing": len(comparable) - same}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--input", type=Path, required=True)
    ap.add_argument("--aggregate-only", action="store_true", help="不打印差异片段")
    ap.add_argument("--aggregate-json", type=Path, default=None, help="聚合统计写出（可入库）")
    args = ap.parse_args()

    rows = json.loads(args.input.read_text(encoding="utf-8"))
    tags = [t for t in VARIANT_LABELS if t in rows[0]]
    aggregate = {
        "clips": len(rows),
        "total_seconds": round(sum(r["dur"] for r in rows), 1),
        "variants": {tag: variant_stats(rows, tag) for tag in tags},
        "pairs": [pair_stats(rows, x, y) for x, y in PAIRS if x in tags and y in tags],
        "note": "真实按键语音的聚合统计；不含文件名、设备号与任何转写",
    }
    print(f"files: {aggregate['clips']}  total dur: {aggregate['total_seconds']}s")
    for tag in tags:
        s = aggregate["variants"][tag]
        print(f"{tag:8s} ok={s['ok']}/{len(rows)} empty={s['empty']} "
              f"tail p50={s['tail_p50_ms']}ms max={s['tail_max_ms']}ms | "
              f"first-partial p50={s['first_partial_p50_ms']}ms")
    for p in aggregate["pairs"]:
        print(f"{p['x']} vs {p['y']}: identical after normalization "
              f"{p['identical_after_normalization']}/{p['comparable']}; differing={p['differing']}")

    if not args.aggregate_only:
        for x, y in PAIRS:
            if x not in tags or y not in tags:
                continue
            print(f"\n=== {VARIANT_LABELS[x]}  vs  {VARIANT_LABELS[y]} ===")
            for r in rows:
                if not (r[x]["ok"] and r[y]["ok"]):
                    continue
                a, b = normalize_text(r[x]["text"]), normalize_text(r[y]["text"])
                if a == b:
                    continue
                print(f"- {r['name'][:19]} ({r['dur']:.1f}s) d={cer(r[x]['text'], r[y]['text']):.3f}")
                for frag in fragments(a, b)[:4]:
                    print("     ", frag[:150])

    if args.aggregate_json:
        args.aggregate_json.parent.mkdir(parents=True, exist_ok=True)
        args.aggregate_json.write_text(json.dumps(aggregate, ensure_ascii=False, indent=1) + "\n",
                                       encoding="utf-8")
        print(f"written: {args.aggregate_json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
