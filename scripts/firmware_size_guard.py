#!/usr/bin/env python3
"""firmware_size_guard.py — 固件 Flash/RAM 体积门禁（CI 用）。

输入是 `idf.py size --format json` 的输出。预算在 firmware/size-budget.json，
每个指标有上限和 2026-12-23 的基线值。超过上限即 exit 1。

用法（在 firmware/ 下 build 完之后）：
    idf.py size --format json --output-file build/size.json
    python3 ../scripts/firmware_size_guard.py --size build/size.json

预算按「留出回归空间」设，不是目标值：总量 ~1.89 MB 对 2.2 MB 门限；
3 MB 应用分区还剩 ~40%。数字更新时请同时改 baseline（由 `--print-baseline` 生成）。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUDGET = ROOT / "firmware" / "size-budget.json"


def check(sizes: dict, budget: dict) -> list[str]:
    """返回违规列表；空列表 = 通过。sizes 来自 idf.py size --format json。"""
    errors: list[str] = []
    metrics = budget.get("metrics", {})
    if not metrics:
        return ["size budget has no metrics"]
    for key, spec in metrics.items():
        if key not in sizes:
            errors.append(f"{key}: missing from idf.py size JSON")
            continue
        try:
            value = float(sizes[key])
            limit = float(spec["max"])
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"{key}: invalid budget/size value ({exc})")
            continue
        if value > limit:
            errors.append(f"{key}: {value:g} > budget {limit:g}")
    return errors


def format_report(sizes: dict, budget: dict) -> str:
    lines = ["firmware size guard: metrics (baseline 2026-12-23)"]
    for key, spec in budget.get("metrics", {}).items():
        value = sizes.get(key)
        if value is None:
            lines.append(f"  MISSING {key}")
            continue
        limit = spec["max"]
        pct = 100.0 * float(value) / float(limit) if limit else 0.0
        status = "OK" if float(value) <= float(limit) else "OVER"
        lines.append(
            f"  {status:4} {key:20} {value!s:>12} <= {limit!s:>12}  ({pct:5.1f}% of budget; baseline {spec.get('baseline', 'n/a')})"
        )
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--size", required=True, help="idf.py size --format json 输出文件")
    ap.add_argument("--budget", default=str(DEFAULT_BUDGET))
    args = ap.parse_args()

    sizes = json.loads(Path(args.size).read_text(encoding="utf-8"))
    budget = json.loads(Path(args.budget).read_text(encoding="utf-8"))
    print(format_report(sizes, budget))
    errors = check(sizes, budget)
    if errors:
        print("firmware size guard: FAIL", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        print(f"budget: {args.budget}", file=sys.stderr)
        return 1
    print("firmware size guard: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())