#!/usr/bin/env python3
"""把语料回放到指定腾讯实时引擎，逐条打印 CER/首字延迟/尾延迟，末行给汇总。

常用：
  # 现网基线（Opus 直传）
  python probe_engine.py --engine 16k_zh    --format auto --clips-file ids.txt
  # Hy-ASR（自动改走 PCM；--format 显式指定可用来复现「Opus 发给 Hy-ASR 得空结果」）
  python probe_engine.py --engine Hy-ASR    --format auto --clips-file ids.txt
  # 临时热词表（hotword_list=词|权重） / 控制台热词表（hotword_id）
  python probe_engine.py --engine Hy-ASR --hw-mode direct_small --clips hw_01,hw_02
  python probe_engine.py --engine Hy-ASR --hotword-id <vocab_id> --clips hw_01,hw_02

输出每条两行转写（ref/hyp），仅适用于 TTS 语料；真实语音请用 replay_debug.py。
消耗真实额度（Hy-ASR 无免费额度，约 1.0 元/小时）。
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402
    clip_duration, corpus_dir, credentials, fmt_for, load_manifest, run_clip, summarize,
)
from asr_bench.metrics import cer  # noqa: E402


def parse_clips(value: str) -> list[str]:
    return [c.strip() for c in value.split(",") if c.strip()]


def read_ids(path: Path) -> list[str]:
    return [line.strip() for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--engine", required=True, help="engine_model_type，如 16k_zh / 16k_zh_en / Hy-ASR")
    ap.add_argument("--format", choices=["auto", "ogg", "pcm"], default="auto",
                    help="上行格式；auto=Hy-ASR 走 pcm，其余走 ogg")
    ap.add_argument("--clips", default="", help="逗号分隔的语料 id")
    ap.add_argument("--clips-file", type=Path, help="每行一个语料 id 的文件")
    ap.add_argument("--category", default="", help="只跑该分类（按语料清单 category 过滤）")
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--hotword-list", default="", help="临时热词表：词|权重,词|权重")
    ap.add_argument("--hw-mode", choices=["baseline", "direct_small"], default="baseline",
                    help="direct_small: 按语料清单标注的目标热词组临时热词表（词|10）")
    ap.add_argument("--hotword-id", default="", help="控制台热词表 ID（与 --hotword-list 同传时服务端只认 list）")
    ap.add_argument("--config", type=Path, default=None, help="config.toml 路径（默认按平台定位）")
    ap.add_argument("--out", type=Path, default=None, help="结果同时写入该文件")
    args = ap.parse_args()

    audio_format = fmt_for(args.engine) if args.format == "auto" else args.format
    creds = credentials(args.config)
    manifest = load_manifest()

    clips = parse_clips(args.clips)
    if args.clips_file:
        clips += read_ids(args.clips_file)
    if not clips and args.category:
        clips = [cid for cid, item in manifest.items() if item.get("category") == args.category]
    unknown = [c for c in clips if c not in manifest]
    if unknown:
        print(f"语料清单里没有这些 id: {', '.join(unknown)}", file=sys.stderr)
        return 2

    lines: list[str] = []
    results = []
    for clip in clips:
        item = manifest[clip]
        path = corpus_dir() / f"{clip}.{'pcm' if audio_format == 'pcm' else 'ogg'}"
        if not path.exists():
            print(f"缺音频文件 {path.name}（先跑 gen_corpus.py 重建语料）", file=sys.stderr)
            return 2
        duration = clip_duration(clip)
        for rnd in range(1, args.rounds + 1):
            hotword_list = args.hotword_list
            if args.hw_mode == "direct_small":
                hotword_list = ",".join(f"{w}|10" for w in item.get("hotwords", []))
            res = run_clip(path, creds=creds, engine=args.engine, audio_format=audio_format,
                           duration=duration, clip_id=clip, round_no=rnd,
                           category=item.get("category", ""), reference=item["text"],
                           hotword_list=hotword_list, hotword_id=args.hotword_id)
            results.append(res)
            if res.success:
                c = cer(res.reference, res.final_text)
                lines.append(
                    f"OK   {clip} r{rnd} dur={duration:.2f}s cer={c:.4f} "
                    f"first_partial={res.first_partial_latency_ms:.0f}ms "
                    f"tail={res.tail_latency_ms:.0f}ms partials={res.partial_count}\n"
                    f"     ref : {res.reference}\n     hyp : {res.final_text}")
            else:
                lines.append(
                    f"FAIL {clip} r{rnd} err={creds.scrub(res.error)} "
                    f"server_errors={[creds.scrub(e) for e in res.server_errors]}")
            print(lines[-1])

    summary = (f"\n== engine={args.engine} format={audio_format} hw_mode={args.hw_mode}"
               + (f" hotword_id={'yes' if args.hotword_id else 'no'}" if args.hotword_id else "")
               + f": {summarize(results)}")
    print(summary)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text("\n".join(lines) + "\n" + summary + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    return 0 if any(r.success for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
