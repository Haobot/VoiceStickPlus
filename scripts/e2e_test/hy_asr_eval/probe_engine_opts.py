#!/usr/bin/env python3
"""引擎名与 needvad 的服务端行为探测（单轮，只看量级）。

A. 引擎名：旧名 Hy-ASR-3.0-preview 是否仍被接受、小写 hy-asr 是否被拒、规范名 Hy-ASR 基线。
B. needvad：Hy-ASR 下 needvad=0 / 1 对首字与尾延迟有无影响（结论：无稳定差异，
   见 results/<日期>/legacy_vad.txt）。

  python probe_engine_opts.py --out legacy_vad.txt
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import clip_duration, corpus_dir, credentials, load_manifest, run_clip  # noqa: E402  须先于 asr_bench（它把 scripts/e2e_test 加进 sys.path）
from asr_bench import tencent  # noqa: E402
from asr_bench.metrics import cer  # noqa: E402


def describe(res, creds) -> str:
    if not res.success:
        return f"ERR({creds.scrub(res.error)}) cer=-1.000"
    return (f"ok cer={cer(res.reference, res.final_text):.3f} "
            f"tail={res.tail_latency_ms or 0:.0f}ms fp={res.first_partial_latency_ms or 0:.0f}ms "
            f"partials={res.partial_count} text={res.final_text[:30]!r}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--clip", default="short_01", help="A 段用的语料")
    ap.add_argument("--clips", default="short_01,mix_01,long_02,verylong_01", help="B 段用的语料")
    ap.add_argument("--engine-names", default="Hy-ASR-3.0-preview,hy-asr,Hy-ASR")
    ap.add_argument("--needvad", default="0,1")
    ap.add_argument("--config", type=Path, default=None)
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()

    creds = credentials(args.config)
    manifest = load_manifest()
    lines: list[str] = []

    def emit(line: str) -> None:
        print(line)
        lines.append(line)

    def run(clip: str, engine: str) -> str:
        path = corpus_dir() / f"{clip}.pcm"
        res = run_clip(path, creds=creds, engine=engine, audio_format="pcm",
                       duration=clip_duration(clip), clip_id=clip, reference=manifest[clip]["text"])
        return describe(res, creds)

    emit("=== A: engine names (PCM) ===")
    for engine in [e.strip() for e in args.engine_names.split(",") if e.strip()]:
        emit(f"{engine:22s} {args.clip} -> {run(args.clip, engine)}")

    emit("")
    emit("=== B: needvad on Hy-ASR ===")
    original = tencent.build_signed_url

    def with_needvad(value: str):
        def build(sid, skey, appid, vid, engine=tencent.DEFAULT_ENGINE, needvad="1",
                  voice_format="10", hotword_id="", hotword_list=""):
            return original(sid, skey, appid, vid, engine, needvad=value,
                            voice_format=voice_format, hotword_id=hotword_id, hotword_list=hotword_list)
        return build

    try:
        for needvad in [v.strip() for v in args.needvad.split(",") if v.strip()]:
            tencent.build_signed_url = with_needvad(needvad)
            for clip in [c.strip() for c in args.clips.split(",") if c.strip()]:
                emit(f"needvad={needvad} {clip:12s} -> {run(clip, 'Hy-ASR')}")
    finally:
        tencent.build_signed_url = original

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
