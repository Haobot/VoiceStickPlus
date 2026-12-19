#!/usr/bin/env python3
"""热词表通道（hotword_id=控制台热词表）是否被各引擎承认。

只读引用账号里已有的热词表（--vocab-id，或 --vocab-name 按名查 ID；本脚本不创建、不修改
任何表），回放 hotword_corpus.json 的 hw_* 语料，对比各引擎的 CER。临时热词表
（hotword_list）的对照用 probe_engine.py --hw-mode direct_small。

  python probe_hotword_table.py --vocab-name VoiceStick-Bench-Hotwords --out G_table.txt
  python probe_hotword_table.py --vocab-id <id> --engines Hy-ASR,16k_zh
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402  须先于 asr_bench（它把 scripts/e2e_test 加进 sys.path）
    corpus_dir, credentials, fmt_for, load_manifest, percentile, run_clip,
)
from asr_bench import tencent_vocab  # noqa: E402
from asr_bench.metrics import cer  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--vocab-id", help="热词表 ID")
    src.add_argument("--vocab-name", help="按表名查 ID（只读 GetAsrVocabList）")
    ap.add_argument("--engines", default="Hy-ASR,16k_zh", help="逗号分隔；格式按引擎自动选择")
    ap.add_argument("--category", default="hotword", help="语料清单里的分类（默认 hotword 语料）")
    ap.add_argument("--config", type=Path, default=None)
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()

    creds = credentials(args.config)
    vocab_id = args.vocab_id
    if args.vocab_name:
        try:
            vocab_id = tencent_vocab.find_vocab_id(args.vocab_name, secret_id=creds.secret_id,
                                                   secret_key=creds.secret_key)
        except tencent_vocab.TencentVocabError as exc:
            print(f"查表失败: {creds.scrub(str(exc))}", file=sys.stderr)
            return 2
        if not vocab_id:
            print(f"账号下没有名为 {args.vocab_name!r} 的热词表", file=sys.stderr)
            return 2

    manifest = load_manifest()
    items = [item for item in manifest.values() if item.get("category") == args.category]
    if not items:
        print(f"语料清单里没有 category={args.category!r} 的条目", file=sys.stderr)
        return 2

    lines: list[str] = []
    for engine in [e.strip() for e in args.engines.split(",") if e.strip()]:
        audio_format = fmt_for(engine)
        results = []
        header = f"== engine={engine} hotword_id={vocab_id[:8]}…"
        print(header)
        lines.append(header)
        for item in items:
            clip = item["id"]
            path = corpus_dir() / f"{clip}.{'pcm' if audio_format == 'pcm' else 'ogg'}"
            duration = (corpus_dir() / f"{clip}.pcm").stat().st_size / 32000.0
            res = run_clip(path, creds=creds, engine=engine, audio_format=audio_format,
                           duration=duration, clip_id=clip, category=item.get("category", ""),
                           reference=item["text"], hotword_id=vocab_id)
            results.append(res)
            if not res.success:
                line = f"FAIL {clip} err={creds.scrub(res.error)}"
            else:
                c = cer(res.reference, res.final_text)
                line = (f"OK   {clip} cer={c:.4f} tail={res.tail_latency_ms:.0f}ms "
                        f"fp={res.first_partial_latency_ms:.0f}ms")
            print(line)
            lines.append(line)
        cers = [cer(r.reference, r.final_text) for r in results if r.success]
        tails = [r.tail_latency_ms for r in results if r.success and r.tail_latency_ms is not None]
        footer = (f"== engine={engine} hotword_id(table): success={len(cers)}/{len(items)} "
                  f"fails={len(items) - len(cers)} "
                  f"cer_mean={sum(cers) / len(cers) if cers else -1:.4f} "
                  f"tail_p50={percentile(tails, 50) if tails else 0:.0f}ms")
        print(footer)
        lines.append(footer)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
