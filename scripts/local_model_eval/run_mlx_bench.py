#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""MLX（mlx-audio-swift）离线评测：Cohere Transcribe 2.0 Nano / SenseVoice。

P2 spike 用；与 P0 基线严格同口径：
- 同一份语料 scripts/e2e_test/corpus（corpus.json，31 条 16kHz s16le mono）
- 同一套 CER 归一化（直接 import asr_bench.metrics，禁止复制漂移）
- 每引擎 3 轮全量回放，报跨轮抖动

本脚本只驱动外部 CLI 进程（mlx-audio-swift 的 `mlx-audio-swift-stt`），不链接 MLX。
每条独立进程调用：JSON 输出的 total_time 为「加载后纯推理」耗时（不含模型加载与
音频解码），peak_memory_usage 为 MLX 峰值显存/内存；冷墙钟另记（含模型加载）。

用法：
    MLX_STT_BIN=/path/to/mlx-audio-swift-stt \
    .venv/bin/python run_mlx_bench.py --model nativ-community/cohere-transcribe-2.0-nano-8bit \
        --transcript-mode clean --language zh
结果写入 results/asr_mlx_<ts>.{json,md}
"""
from __future__ import annotations

import argparse
import json
import os
import statistics
import subprocess
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
sys.path.insert(0, str(REPO / "scripts" / "e2e_test"))

from asr_bench.metrics import cer  # noqa: E402  与 P0/云端基线同款打分

CORPUS_DIR = REPO / "scripts" / "e2e_test" / "corpus"
WAV_CACHE = HERE / "wav_cache"
RESULTS_DIR = HERE / "results"
OUT_DIR = HERE / "mlx_out"

ROUNDS = 3

# P0 基线（2026-12-10，sherpa-onnx SenseVoice int8 provider=cpu），仅报告对比引用。
P0_BASELINE = {
    "sensevoice-int8-cpu": {"cer_mean": 0.0222, "cer_worst": 0.2174,
                            "hot_p50_ms": 42, "hot_p95_ms": 142, "load_ms": 380},
}


@dataclass
class ItemResult:
    item_id: str
    category: str
    round: int
    text: str = ""
    ok: bool = True
    error: str = ""
    wall_ms: float | None = None       # 进程墙钟（含模型加载）
    infer_ms: float | None = None      # JSON total_time（加载后纯推理）
    peak_gb: float | None = None       # MLX 峰值内存


@dataclass
class EngineResult:
    engine: str
    backend_note: str = ""
    items: list[ItemResult] = field(default_factory=list)


def load_corpus() -> list[dict]:
    """取与 P0 基线同一份 31 条（corpus.json 中带音频的前 31 条；maths_* 无文件）。"""
    corpus = json.loads((CORPUS_DIR / "corpus.json").read_text(encoding="utf-8"))
    out = []
    for entry in corpus:
        txt_path = CORPUS_DIR / f"{entry['id']}.txt"
        wav = WAV_CACHE / f"{entry['id']}.wav"
        if not txt_path.exists() or not wav.exists():
            continue
        out.append({"id": entry["id"], "category": entry["category"],
                    "reference": txt_path.read_text(encoding="utf-8").strip(),
                    "wav": str(wav)})
    return out


def run_mlx(corpus: list[dict], rounds: int, bin_path: str, model: str,
            transcript_mode: str | None, language: str | None,
            engine_name: str = "mlx-cohere-nano") -> EngineResult:
    res = EngineResult(
        engine_name,
        backend_note=f"mlx-audio-swift-stt model={model} "
                     f"transcript_mode={transcript_mode or 'n/a'} "
                     f"language={language or 'auto'}")
    OUT_DIR.mkdir(parents=True, exist_ok=True)

    for rnd in range(1, rounds + 1):
        for it in corpus:
            stem = OUT_DIR / f"{it['id']}_r{rnd}"
            json_path = Path(f"{stem}.json")
            cmd = [bin_path, "--model", model, "--audio", it["wav"],
                   "--output-path", str(stem), "--format", "json"]
            if transcript_mode:
                cmd += ["--transcript-mode", transcript_mode]
            if language:
                cmd += ["--language", language]
            t0 = time.perf_counter()
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
            wall = (time.perf_counter() - t0) * 1000
            if proc.returncode != 0 or not json_path.exists():
                res.items.append(ItemResult(
                    it["id"], it["category"], rnd, ok=False,
                    error=(proc.stderr.strip() or proc.stdout.strip())[-300:],
                    wall_ms=wall))
                continue
            d = json.loads(json_path.read_text(encoding="utf-8"))
            res.items.append(ItemResult(
                it["id"], it["category"], rnd, text=(d.get("text") or "").strip(),
                wall_ms=wall,
                infer_ms=(d.get("total_time") or 0) * 1000 or None,
                peak_gb=d.get("peak_memory_usage")))
    return res


def summarize(res: EngineResult, corpus: list[dict]) -> dict:
    ok = [i for i in res.items if i.ok]
    fails = [i for i in res.items if not i.ok]
    refs = {c["id"]: c["reference"] for c in corpus}
    cats = {c["id"]: c["category"] for c in corpus}

    cers = [cer(refs[i.item_id], i.text) for i in ok]
    by_cat: dict[str, list[float]] = {}
    for i in ok:
        by_cat.setdefault(cats[i.item_id], []).append(cer(refs[i.item_id], i.text))

    per_item: dict[str, list[float]] = {}
    for i in ok:
        per_item.setdefault(i.item_id, []).append(cer(refs[i.item_id], i.text))
    jitters = [max(v) - min(v) for v in per_item.values() if len(v) > 1]

    def pct(vals, p):
        if not vals:
            return None
        s = sorted(vals)
        return s[min(len(s) - 1, round(p / 100 * (len(s) - 1)))]

    infer = [i.infer_ms for i in ok if i.infer_ms is not None]
    wall = [i.wall_ms for i in ok if i.wall_ms is not None]
    peaks = [i.peak_gb for i in ok if i.peak_gb]

    worst = sorted(ok, key=lambda i: cer(refs[i.item_id], i.text), reverse=True)[:10]

    return {
        "engine": res.engine,
        "backend": res.backend_note,
        "runs": f"{len(ok)}/{len(res.items)}",
        "fail_rate": round(len(fails) / max(1, len(res.items)), 4),
        "cer_mean": round(statistics.mean(cers), 4) if cers else None,
        "cer_median": round(statistics.median(cers), 4) if cers else None,
        "cer_worst": round(max(cers), 4) if cers else None,
        "cer_by_category": {k: round(statistics.mean(v), 4)
                            for k, v in sorted(by_cat.items())},
        "jitter_mean": round(statistics.mean(jitters), 4) if jitters else None,
        "jitter_worst": round(max(jitters), 4) if jitters else None,
        "infer_ms_p50": pct(infer, 50), "infer_ms_p95": pct(infer, 95),
        "wall_ms_p50": pct(wall, 50), "wall_ms_p95": pct(wall, 95),
        "peak_gb_max": round(max(peaks), 3) if peaks else None,
        "failures": [{"item": i.item_id, "round": i.round, "error": i.error}
                     for i in fails],
        "top_worst": [{
            "item": i.item_id, "round": i.round,
            "cer": round(cer(refs[i.item_id], i.text), 4),
            "reference": refs[i.item_id], "hypothesis": i.text,
        } for i in worst],
    }


def write_report(summaries: list[dict], out_json: Path, out_md: Path) -> None:
    out_json.write_text(
        json.dumps({"generated_at": datetime.now(timezone.utc).isoformat(),
                    "p0_baseline": P0_BASELINE, "engines": summaries},
                   ensure_ascii=False, indent=1), encoding="utf-8")

    lines = ["# MLX 本地 ASR 评测报告（P2 spike）", "",
             f"- 生成时间：{datetime.now().strftime('%Y-%m-%d %H:%M')}",
             f"- 语料：{CORPUS_DIR.name}/ 31 条，每引擎 {ROUNDS} 轮全量回放",
             "- CER 口径与 P0/云端基线一致（asr_bench.metrics 归一化）", "",
             "## 总览（与 P0 基线对比）", "",
             "| 引擎 | 成功 | CER均值 | CER最差 | 推理p50/p95(ms) | 墙钟p50/p95(ms) | 峰值内存(GB) | 抖动均值 |",
             "|---|---|---|---|---|---|---|---|"]
    def f4(v):
        return "—" if v is None else f"{v:.4f}"

    for s in summaries:
        inf = (f"{s['infer_ms_p50']:.0f} / {s['infer_ms_p95']:.0f}"
               if s["infer_ms_p50"] is not None else "—")
        wl = (f"{s['wall_ms_p50']:.0f} / {s['wall_ms_p95']:.0f}"
              if s["wall_ms_p50"] is not None else "—")
        pk = f"{s['peak_gb_max']:.3f}" if s["peak_gb_max"] is not None else "—"
        jit = f"{s['jitter_mean']:.4f}" if s["jitter_mean"] is not None else "—"
        lines.append(
            f"| {s['engine']} | {s['runs']} | {f4(s['cer_mean'])} | {f4(s['cer_worst'])} "
            f"| {inf} | {wl} | {pk} | {jit} |")
    b = P0_BASELINE["sensevoice-int8-cpu"]
    lines.append(
        f"| (P0基线) SenseVoice int8 cpu | 93/93 | {b['cer_mean']:.4f} | {b['cer_worst']:.4f} "
        f"| {b['hot_p50_ms']} / {b['hot_p95_ms']} | — | — | 0.0000 |")

    lines += ["", "## 分类别 CER 均值", "",
              "| 类别 | " + " | ".join(s["engine"] for s in summaries) + " |",
              "|---" * (len(summaries) + 1) + "|"]
    all_cats = sorted({c for s in summaries for c in s["cer_by_category"]})
    for cat in all_cats:
        row = [cat] + [
            (f"{s['cer_by_category'].get(cat):.4f}" if cat in s["cer_by_category"] else "—")
            for s in summaries]
        lines.append("| " + " | ".join(row) + " |")

    for s in summaries:
        lines += ["", f"## {s['engine']} 明细", "",
                  f"backend: {s['backend']}", "",
                  "### CER 最差 Top 10", "",
                  "| 语料 | 轮次 | CER | 参考 | 识别 |", "|---|---|---|---|---|"]
        for w in s["top_worst"]:
            lines.append(f"| {w['item']} | {w['round']} | {w['cer']:.4f} "
                         f"| {w['reference'][:30]} | {w['hypothesis'][:30]} |")
        if s["failures"]:
            lines += ["", "### 失败用例", ""]
            for f in s["failures"]:
                lines.append(f"- {f['item']} r{f['round']}: {f['error']}")
    out_md.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.environ.get("MLX_STT_BIN", "mlx-audio-swift-stt"))
    ap.add_argument("--model", default=os.environ.get(
        "MLX_STT_MODEL", "nativ-community/cohere-transcribe-2.0-nano-8bit"))
    ap.add_argument("--transcript-mode", default="clean",
                    choices=["clean", "verbatim", ""],
                    help="Cohere 专用；空字符串=不传（用于 SenseVoice 等非 Cohere 模型）")
    ap.add_argument("--language", default="auto")
    ap.add_argument("--rounds", type=int, default=ROUNDS)
    ap.add_argument("--engine-name", default=None,
                    help="报告中的引擎名（默认按模型推断）")
    args = ap.parse_args()
    if args.transcript_mode == "":
        args.transcript_mode = None

    corpus = load_corpus()
    engine_name = args.engine_name or (
        "mlx-sensevoice" if "sensevoice" in args.model.lower() else "mlx-cohere-nano")
    t0 = time.perf_counter()
    res = run_mlx(corpus, args.rounds, args.bin, args.model,
                  args.transcript_mode, args.language, engine_name)
    s = summarize(res, corpus)
    print(f"[{s['engine']}] cer_mean={s['cer_mean']} worst={s['cer_worst']} "
          f"infer_p50={s['infer_ms_p50']} peak={s['peak_gb_max']}GB "
          f"({time.perf_counter()-t0:.0f}s)", flush=True)

    RESULTS_DIR.mkdir(exist_ok=True)
    ts = datetime.now().strftime("%Y%m%d-%H%M%S")
    out_json = RESULTS_DIR / f"asr_mlx_{ts}.json"
    out_md = RESULTS_DIR / f"asr_mlx_{ts}.md"
    write_report([s], out_json, out_md)
    print(f"written: {out_json}\n          {out_md}")


if __name__ == "__main__":
    main()
