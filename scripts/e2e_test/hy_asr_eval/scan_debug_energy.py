#!/usr/bin/env python3
"""扫描 DebugAudio 里全部真实录音的逐帧能量，只输出聚合分布（不含文件名与任何转写）。

用途：给客户端能量门控定阈值——真机「没人说话」的录音帧能量分布 vs 有声录音的分布。
结论见 results/<日期>/gate_calibration.json：最静的一簇录音最响帧 ≤ -51 dBFS，正常说话
的录音最响帧几乎都 ≥ -40 dBFS（绝大多数 ≥ -20），-50 dBFS 门限贴着静音簇上沿；另有
一张「门限 × 最短有声时长 → 会被门控的录音数」的敏感性表，以及有侧车 json 的录音里
门控判定与现网引擎「当时有没有出字」的对照。

  python scan_debug_energy.py --out results/<日期>/gate_calibration.json
  python scan_debug_energy.py --quietest 12 --names-out /tmp/quiet_ids.txt   # 供 probe_quiet.py 用

--names-out 写出的文件含录音时间戳/设备号，只放本机临时目录，不要提交。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402
    GATE_GRID_MIN_ACTIVE_MS, GATE_GRID_THRESHOLDS_DBFS, GATE_MIN_ACTIVE_MS, GATE_THRESHOLD_DBFS,
    debug_audio_dir, histogram, scan_debug_energy,
)


def gate_grid(rows: list[dict]) -> dict:
    """各（门限, 最短有声时长）组合下会被门控（判「没人说话」）的录音数。"""
    return {
        str(int(threshold)): {
            str(min_active): sum(1 for r in rows if r["active_ms"][str(int(threshold))] < min_active)
            for min_active in GATE_GRID_MIN_ACTIVE_MS
        }
        for threshold in GATE_GRID_THRESHOLDS_DBFS
    }


def sidecar_labels(debug_dir: Path) -> dict[str, bool]:
    """有同名侧车 json 的录音：现网引擎当时有没有出字（finalText 非空）。只有较新的 app 写侧车。"""
    labels: dict[str, bool] = {}
    for path in debug_dir.glob("*.json"):
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if isinstance(data, dict) and "finalText" in data:
            labels[path.stem] = bool(str(data.get("finalText") or "").strip())
    return labels


def label_crosstab(rows: list[dict], labels: dict[str, bool], threshold: float, min_active: int) -> dict:
    """标准门控判定 × 现网是否出字 的对照计数（只有带侧车标签的录音参与）。"""
    key = str(int(threshold))
    table = {"production_text": {"gated": 0, "passed": 0},
             "production_empty": {"gated": 0, "passed": 0}}
    for row in rows:
        if row["name"] not in labels:
            continue
        gated = row["active_ms"][key] < min_active
        group = table["production_text" if labels[row["name"]] else "production_empty"]
        group["gated" if gated else "passed"] += 1
    return table


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--debug-dir", type=Path, default=None, help="DebugAudio 目录（默认按平台定位）")
    ap.add_argument("--ffmpeg", default=None)
    ap.add_argument("--frame-ms", type=int, default=20)
    ap.add_argument("--threshold", type=float, default=GATE_THRESHOLD_DBFS, help="门限 dBFS")
    ap.add_argument("--out", type=Path, default=None, help="聚合结果 JSON（可入库）")
    ap.add_argument("--quietest", type=int, default=0, help="额外列出最安静的 N 条（见 --names-out）")
    ap.add_argument("--names-out", type=Path, default=None, help="最安静 N 条的文件名写入本机文件")
    args = ap.parse_args()

    debug_dir = args.debug_dir or debug_audio_dir()
    if not debug_dir.is_dir():
        print(f"DebugAudio 目录不存在: {debug_dir}", file=sys.stderr)
        return 2
    rows = scan_debug_energy(debug_dir, args.frame_ms, args.ffmpeg)
    if not rows:
        print("DebugAudio 目录里没有设备录音", file=sys.stderr)
        return 2

    key = str(int(args.threshold))
    silent = [r for r in rows if r["max_db"] < args.threshold]
    too_short = [r for r in rows if r["active_ms"][key] < GATE_MIN_ACTIVE_MS]
    labels = sidecar_labels(debug_dir)
    summary = {
        "recordings": len(rows),
        "total_seconds": round(sum(r["dur"] for r in rows), 1),
        "frame_ms": args.frame_ms,
        "threshold_dbfs": args.threshold,
        "min_active_ms": GATE_MIN_ACTIVE_MS,
        "max_frame_rms_dbfs_hist": histogram([r["max_db"] for r in rows]),
        "peak_dbfs_hist": histogram([r["peak_db"] for r in rows]),
        "recordings_entirely_below_threshold": len(silent),
        "recordings_with_lt_min_active_above_threshold": len(too_short),
        "gated_recordings_by_threshold_and_min_active_ms": gate_grid(rows),
        "sidecar_labeled_recordings": sum(1 for r in rows if r["name"] in labels),
        "standard_gate_vs_production_text": label_crosstab(rows, labels, args.threshold, GATE_MIN_ACTIVE_MS),
        "note": "真实按键录音的统计量；不含文件名、设备号与任何转写",
    }
    print(json.dumps(summary, ensure_ascii=False, indent=1))
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(summary, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    if args.quietest:
        quiet = sorted(rows, key=lambda r: r["max_db"])[: args.quietest]
        if args.names_out:
            args.names_out.write_text("".join(f"{r['name']}\n" for r in quiet), encoding="utf-8")
            print(f"quietest {len(quiet)} names written: {args.names_out}（含录音标识，勿入库）")
        for r in quiet:
            print(f"  quiet: dur={r['dur']:6.2f}s max={r['max_db']:7.2f} dBFS "
                  f"peak={r['peak_db']:7.2f} active={r['active_frac']:.3f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
