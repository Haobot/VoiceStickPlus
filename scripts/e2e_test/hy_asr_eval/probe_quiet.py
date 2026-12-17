#!/usr/bin/env python3
"""真机「没人说话」录音的双引擎回放：验证幻听风险在真实麦克风音频上是否成立。

样本取自桌面端 DebugAudio（真实按键录音）里能量最低的一批——用户没说话/只碰到按键的
会话。对照引擎走 Opus 直传，Hy-ASR 走 PCM 并重复 --hy-rounds 轮（幻听有随机性）。
末两行给「出了字的条数/总条数」和「门控判无人声却出了字的轮数」，这是客户端能量门控
是否必要的直接证据；每行的 gate= 是桌面端 SpeechEnergyGate（-50 dBFS / 120ms）对这条
录音的判定。

  python probe_quiet.py --quietest 12 --out quiet.txt
  python probe_quiet.py --ids-file /tmp/quiet_ids.txt      # 名单来自 scan_debug_energy.py --names-out

默认输出可直接入库：录音名换成编号，识别文本只给去标点后的字数。真机录音的转写属于
个人数据，不入库；本机排查要看原文加 --show-text，产物只放仓库外。「门控判无人声却出字」
既可能是幻听，也可能是极轻的真实人声（2026-12-15 的 12 条里就有 1 条），要区分只能
用 --show-text 人工过目。
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402
    GATE_MIN_ACTIVE_MS, SAMPLE_RATE, credentials, debug_audio_dir, frame_energy, is_empty,
    normalize_text, pcm_from_ogg, require_ffmpeg, run_clip, scan_debug_energy, work_dir,
)


def text_cell(text: str, show_text: bool) -> str:
    if not text:
        return "''"
    if show_text:
        return repr(text)
    return f"text({len(normalize_text(text))})"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ids-file", type=Path, help="每行一个录音名（不含 .ogg）")
    ap.add_argument("--quietest", type=int, default=0, help="自动取能量最低的 N 条（需先扫描）")
    ap.add_argument("--debug-dir", type=Path, default=None)
    ap.add_argument("--ffmpeg", default=None)
    ap.add_argument("--legacy-engine", default="16k_zh")
    ap.add_argument("--hy-engine", default="Hy-ASR")
    ap.add_argument("--hy-rounds", type=int, default=2)
    ap.add_argument("--config", type=Path, default=None)
    ap.add_argument("--show-text", action="store_true", help="打印录音名与识别原文（不入库）")
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()
    if not args.ids_file and args.quietest <= 0:
        ap.error("需要 --ids-file 或 --quietest N")
    if args.show_text and args.out:
        repo = Path(__file__).resolve().parents[3]
        if args.out.resolve().is_relative_to(repo):
            ap.error("--show-text 的产物含真机转写，--out 必须在仓库外")

    debug_dir = args.debug_dir or debug_audio_dir()
    ffmpeg = require_ffmpeg(args.ffmpeg)
    if args.ids_file:
        names = [line.strip() for line in args.ids_file.read_text(encoding="utf-8").splitlines()
                 if line.strip()]
    else:
        rows = scan_debug_energy(debug_dir, 20, ffmpeg)
        names = [r["name"] for r in sorted(rows, key=lambda r: r["max_db"])[: args.quietest]]
    creds = credentials(args.config)
    cache = work_dir("hy_asr_eval/pcm")

    variants = [(args.legacy_engine, "ogg", 1), (args.hy_engine, "pcm", args.hy_rounds)]
    lines: list[str] = []
    nonempty: dict[str, int] = {}
    runs: dict[str, int] = {}
    gated_runs: dict[str, int] = {}
    gated_nonempty: dict[str, int] = {}
    gated_clips = 0
    for index, name in enumerate(names, start=1):
        ogg = debug_dir / f"{name}.ogg"
        if not ogg.exists():
            print(f"SKIP {name}: 找不到 {ogg.name}")
            continue
        pcm = pcm_from_ogg(ogg, cache, ffmpeg)
        duration = pcm.stat().st_size / (SAMPLE_RATE * 2)
        energy = frame_energy(pcm, 20, ffmpeg)
        active_ms = round(energy.get("active_frac", 0.0) * energy.get("dur", duration) * 1000)
        gated = active_ms < GATE_MIN_ACTIVE_MS
        gated_clips += gated
        cells = []
        for engine, fmt, rounds in variants:
            for rnd in range(1, rounds + 1):
                path = ogg if fmt == "ogg" else pcm
                res = run_clip(path, creds=creds, engine=engine, audio_format=fmt,
                               duration=duration, clip_id=name, round_no=rnd)
                runs[engine] = runs.get(engine, 0) + 1
                if gated:
                    gated_runs[engine] = gated_runs.get(engine, 0) + 1
                if res.success:
                    text = res.final_text
                    if text:
                        nonempty[engine] = nonempty.get(engine, 0) + 1
                        if gated:
                            gated_nonempty[engine] = gated_nonempty.get(engine, 0) + 1
                    cells.append(f"{engine} r{rnd}={text_cell(text, args.show_text)}")
                elif is_empty(res):
                    cells.append(f"{engine} r{rnd}=''")
                else:
                    cells.append(f"{engine} r{rnd}=ERR({creds.scrub(res.error)})")
        label = name[:19] if args.show_text else f"clip#{index:02d}"
        lines.append(f"{label} {duration:5.2f}s max={energy.get('max_db', 0.0):.1f}dBFS act={active_ms}ms "
                     f"gate={'no-speech' if gated else 'speech'} | " + " | ".join(cells))
        print(lines[-1])
    engines = [engine for engine, *_rest in variants if engine in runs]
    footer = "non-empty text count: " + ", ".join(
        f"{engine}={nonempty.get(engine, 0)}/{runs[engine]}" for engine in engines)
    print(footer)
    lines.append(footer)
    summary = (f"gated (no-speech) clips: {gated_clips}/{len(names)}; non-empty text on gated clips: "
               + ", ".join(f"{engine}={gated_nonempty.get(engine, 0)}/{gated_runs.get(engine, 0)}"
                           for engine in engines))
    print(summary)
    lines.append(summary)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
