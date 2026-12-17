#!/usr/bin/env python3
"""真机真实语音的多变体对拍：现网（16k_zh 无热词）vs 16k_zh+热词 vs Hy-ASR 无/有热词。

样本来自桌面端 DebugAudio（用户真实说话）。完整转写**只落本机临时目录**（默认
<系统临时目录>/hy_asr_eval/debug_replay.json；默认拒绝写进仓库树），stdout 只打摘要。
要入库的只有聚合统计：analyze_debug.py --aggregate-json 导出后再提交。

  python replay_debug.py --ids-file /tmp/debug_ids.txt
  python analyze_debug.py --aggregate-json real_device_summary.json

--ids-file 每行一个录音名（不含 .ogg）；想挑「含特定词」的录音，先在本机用
grep 过 DebugAudio 同名 .json 侧车（finalText 字段）自行筛选，名单勿入库。
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402  须先于 asr_bench（它把 scripts/e2e_test 加进 sys.path）
    HY_ENGINE, SAMPLE_RATE, credentials, debug_audio_dir, e2e_dir, load_config, normalize_text,
    pcm_from_ogg, require_ffmpeg, run_clip, work_dir,
)
from asr_bench.metrics import cer  # noqa: E402

VARIANTS = [
    ("zh_prod", "16k_zh", "ogg", False),
    ("zh_hw", "16k_zh", "ogg", True),
    ("hy_base", HY_ENGINE, "pcm", False),
    ("hy_hw", HY_ENGINE, "pcm", True),
]


def hotword_list_from_config(config: Path | None) -> str:
    """把 config.toml 的 asr_hotwords（空格/逗号分隔）转成热词表串「词|10,…」。"""
    raw = load_config(config).get("asr_hotwords", "")
    words = [w for w in re.split(r"[,，\s]+", raw.strip()) if w]
    return ",".join(f"{w}|10" for w in words)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ids-file", type=Path, required=True)
    ap.add_argument("--debug-dir", type=Path, default=None)
    ap.add_argument("--ffmpeg", default=None)
    ap.add_argument("--hotword-list", default="", help="默认取 config.toml 的 asr_hotwords")
    ap.add_argument("--config", type=Path, default=None)
    ap.add_argument("--out", type=Path, default=None, help="完整转写 JSON（默认临时目录，不得在仓库内）")
    args = ap.parse_args()

    out = args.out or work_dir("hy_asr_eval") / "debug_replay.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    try:
        inside_repo = e2e_dir().resolve() in out.resolve().parents
    except OSError:
        inside_repo = False
    if inside_repo:
        print(f"拒绝：{out} 在仓库树内（转写含真实语音，不得入库）", file=sys.stderr)
        return 2

    debug_dir = args.debug_dir or debug_audio_dir()
    ffmpeg = require_ffmpeg(args.ffmpeg)
    creds = credentials(args.config)
    cache = work_dir("hy_asr_eval/pcm")
    hotwords = args.hotword_list or hotword_list_from_config(args.config)

    names = [line.strip() for line in args.ids_file.read_text(encoding="utf-8").splitlines()
             if line.strip()]
    rows: list[dict] = []
    for name in names:
        ogg = debug_dir / f"{name}.ogg"
        if not ogg.exists():
            print(f"SKIP {name}: 找不到 {ogg.name}")
            continue
        pcm = pcm_from_ogg(ogg, cache, ffmpeg)
        duration = pcm.stat().st_size / (SAMPLE_RATE * 2)
        row: dict = {"name": name, "dur": round(duration, 2)}
        for tag, engine, fmt, with_hotwords in VARIANTS:
            res = run_clip(ogg if fmt == "ogg" else pcm, creds=creds, engine=engine,
                           audio_format=fmt, duration=duration, clip_id=name,
                           hotword_list=hotwords if with_hotwords else "")
            row[tag] = {
                "text": res.final_text, "ok": res.success, "err": creds.scrub(res.error),
                "srv": [creds.scrub(e) for e in res.server_errors],
                "fp": res.first_partial_latency_ms, "tl": res.tail_latency_ms,
                "n": res.partial_count,
            }
        rows.append(row)
        out.write_text(json.dumps(rows, ensure_ascii=False, indent=1), encoding="utf-8")
        zh, hy = row["zh_prod"], row["hy_base"]
        both_ok = zh["ok"] and hy["ok"]
        same = normalize_text(zh["text"]) == normalize_text(hy["text"])
        print(f"{name[:19]} {duration:5.2f}s | zh ok={zh['ok']} len={len(normalize_text(zh['text'])):3d} "
              f"fp={zh['fp']} tl={zh['tl'] or 0:.0f} | hy ok={hy['ok']} "
              f"len={len(normalize_text(hy['text'])):3d} fp={hy['fp']} tl={hy['tl'] or 0:.0f} | "
              f"same={same} d={cer(zh['text'], hy['text']) if both_ok else -1:.3f}")
    print(f"done: {len(rows)} clips -> {out}（含真实语音转写，勿入库）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
