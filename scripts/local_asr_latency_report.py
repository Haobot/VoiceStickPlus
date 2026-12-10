#!/usr/bin/env python3
"""本地语音输入逐环节延迟评估报告生成器。

数据来源：macOS 客户端在 `VOICESTICK_LATENCY_TRACE=1` 时写入的单行埋点事件
（`LT <event> t=<uptime_ms> k=v ...`），落点是
`~/Library/Application Support/VoiceStick/VoiceStickApp.log`；也可直接吃
`swift run AsrReplayCli <ogg> --pace` 的 stderr 输出（诊断回放）。

用法：
    python3 scripts/local_asr_latency_report.py [log 路径] [-o 输出.md]
    python3 scripts/local_asr_latency_report.py -            # 从 stdin 读

事件口径（由 LocalAsrClient / VoiceStickCoordinator 埋点发出）：
    decode  kind=partial|final sid=.. wait_ms .. opus_ms .. infer_ms ..
            pcm_s .. since_start_ms .. lag_ms .. gap_ms .. chars ..
    decode  kind=final reused=1 ...        # 无新样本复用，未做推理
    session sid=.. chunks=.. span_ms=.. decodes=.. infer_avg_ms=.. infer_max_ms=..
    ui      stage=partial|subtitle_partial|final|final_paste|subtitle_final .. wait_ms .. total_ms ..
    timeline event=keyup|keyup_subtitle ..

指标定义：
    wait_ms = 最新音频块到达 → worker 开始解码（节流压住的时长）
    opus_ms = Ogg 解析 + 新增 packet 的 Opus 解码
    infer_ms= 全量重解码推理 engine.decode(pcm)（随音频增长）
    lag_ms  = 最新音频块到达 → 本次结果产出（流式时延，用户可感的"字幕落后）
    since_start_ms = 会话首个音频块到达 → 本次上屏（含 ASR 启动前的音频缓冲/门控）
    gap_ms  = 上次上屏 → 本次上屏（文字流动的间隔）
    ui wait_ms = 回调触发 → 主线程实际执行（主队列排空延迟）
"""
import argparse
import os
import re
import sys
from collections import defaultdict

LT_RE = re.compile(r"\bLT\s+(\w+)\s+(.*)$")


def parse_pairs(text):
    pairs = {}
    for token in text.split():
        if "=" in token:
            key, value = token.split("=", 1)
            pairs[key] = value
    return pairs


def to_float(value):
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def percentile(values, p):
    if not values:
        return float("nan")
    data = sorted(values)
    if len(data) == 1:
        return data[0]
    idx = (len(data) - 1) * p / 100.0
    lo = int(idx)
    hi = min(lo + 1, len(data) - 1)
    return data[lo] * (1 - (idx - lo)) + data[hi] * (idx - lo)


def stat(name, values):
    vals = [v for v in values if v is not None]
    if not vals:
        return f"| {name} | - | - | - | - | - |"
    return (f"| {name} | {len(vals)} | {sum(vals)/len(vals):.1f} | {percentile(vals,50):.1f} "
            f"| {percentile(vals,95):.1f} | {max(vals):.1f} |")


def read_lines(path):
    if path == "-":
        return sys.stdin.read().splitlines()
    with open(os.path.expanduser(path), "r", errors="replace") as handle:
        return handle.read().splitlines()


def parse_events(lines):
    decodes, sessions, uis, timelines = [], [], [], []
    unknown = 0
    for line in lines:
        match = LT_RE.search(line)
        if not match:
            continue
        event, rest = match.group(1), match.group(2)
        pairs = parse_pairs(rest)
        if event == "decode":
            decodes.append(pairs)
        elif event == "session":
            sessions.append(pairs)
        elif event == "ui":
            uis.append(pairs)
        elif event == "timeline":
            timelines.append(pairs)
        else:
            unknown += 1
    return decodes, sessions, uis, timelines, unknown


def buckets(partials):
    """按音频长度分桶统计 partial 推理耗时与上屏间隔——
    验证「全量重解码随音频增长 ⇒ 上屏间隔随音频增长」。"""
    edges = [(0, 2), (2, 4), (4, 6), (6, 8), (8, 10), (10, 1e9)]
    rows = []
    for lo, hi in edges:
        infer_vals, gap_vals = [], []
        for d in partials:
            pcm_s = to_float(d.get("pcm_s"))
            infer_ms = to_float(d.get("infer_ms"))
            gap_ms = to_float(d.get("gap_ms"))
            if pcm_s is not None and lo <= pcm_s < hi:
                if infer_ms is not None:
                    infer_vals.append(infer_ms)
                if gap_ms is not None and gap_ms >= 0:
                    gap_vals.append(gap_ms)
        label = f"{lo:g}-{hi:g}s" if hi < 1e9 else f"≥{lo:g}s"
        infer_avg = f"{sum(infer_vals)/len(infer_vals):.1f}" if infer_vals else "-"
        infer_max = f"{max(infer_vals):.1f}" if infer_vals else "-"
        gap_avg = f"{sum(gap_vals)/len(gap_vals):.1f}" if gap_vals else "-"
        rows.append(f"| {label} | {len(infer_vals)} | {infer_avg} | {infer_max} | {gap_avg} |")
    return rows


def build_report(decodes, sessions, uis, timelines, source):
    partials = [d for d in decodes if d.get("kind") == "partial"]
    finals = [d for d in decodes if d.get("kind") == "final"]
    out = []
    out.append("# 本地语音输入逐环节延迟评估报告\n")
    out.append(f"数据源: `{source}`\n")
    out.append(f"事件统计: decode={len(decodes)} (partial={len(partials)} final={len(finals)}) "
               f"session={len(sessions)} ui={len(uis)} timeline={len(timelines)}\n")

    out.append("\n## 会话摘要\n")
    out.append("| sid | chunks | span_ms | decodes | infer_avg_ms | infer_max_ms |")
    out.append("|---|---|---|---|---|---|")
    for s in sessions:
        out.append(f"| {s.get('sid','?')} | {s.get('chunks','?')} | {s.get('span_ms','?')} "
                   f"| {s.get('decodes','?')} | {s.get('infer_avg_ms','?')} | {s.get('infer_max_ms','?')} |")

    out.append("\n## 逐环节耗时（partial 解码，单位 ms）\n")
    out.append("| 环节 | n | avg | p50 | p95 | max |")
    out.append("|---|---|---|---|---|---|")
    out.append(stat("节流等待 wait_ms", [to_float(d.get("wait_ms")) for d in partials]))
    out.append(stat("Opus 解码 opus_ms", [to_float(d.get("opus_ms")) for d in partials]))
    out.append(stat("推理 infer_ms", [to_float(d.get("infer_ms")) for d in partials]))
    out.append(stat("流式时延 lag_ms", [to_float(d.get("lag_ms")) for d in partials]))
    out.append(stat("上屏间隔 gap_ms", [to_float(d.get("gap_ms")) for d in partials]))

    out.append("\n## 推理耗时 / 上屏间隔 vs 音频长度（验证全量重解码随音频增长）\n")
    out.append("| 音频长度 | n | infer avg_ms | infer max_ms | gap avg_ms |")
    out.append("|---|---|---|---|---|")
    out.extend(buckets(partials))

    out.append("\n## final（松键后）\n")
    out.append("| 环节 | n | avg | p50 | p95 | max |")
    out.append("|---|---|---|---|---|---|")
    out.append(stat("final wait_ms", [to_float(d.get("wait_ms")) for d in finals]))
    out.append(stat("final infer_ms", [to_float(d.get("infer_ms")) for d in finals]))
    out.append(stat("final lag_ms", [to_float(d.get("lag_ms")) for d in finals]))

    out.append("\n## UI 侧（主队列等待 / 上屏总耗时，单位 ms）\n")
    out.append("| stage | n | wait avg | wait p95 | wait max | total avg |")
    out.append("|---|---|---|---|---|---|")
    for stage in ["partial", "subtitle_partial", "final", "final_paste", "subtitle_final"]:
        rows = [u for u in uis if u.get("stage") == stage]
        if not rows:
            out.append(f"| {stage} | 0 | - | - | - | - |")
            continue
        waits = [v for v in (to_float(u.get("wait_ms")) for u in rows) if v is not None]
        totals = [v for v in (to_float(u.get("total_ms")) for u in rows) if v is not None]
        wait_avg = f"{sum(waits)/len(waits):.1f}" if waits else "-"
        wait_p95 = f"{percentile(waits,95):.1f}" if waits else "-"
        wait_max = f"{max(waits):.1f}" if waits else "-"
        total_avg = f"{sum(totals)/len(totals):.1f}" if totals else "-"
        out.append(f"| {stage} | {len(rows)} | {wait_avg} | {wait_p95} | {wait_max} | {total_avg} |")

    if partials:
        out.append("\n## 关键指标\n")
        first_text = to_float(partials[0].get("since_start_ms"))
        if first_text is not None and first_text >= 0:
            out.append(f"- 首字延迟（会话首个音频块 → 首个非空 partial 上屏, since_start_ms）≈ {first_text:.1f} ms")
        gaps = [v for v in (to_float(d.get("gap_ms")) for d in partials) if v is not None and v >= 0]
        if gaps:
            out.append(f"- 文字流动间隔（相邻上屏, gap_ms）p50 ≈ {percentile(gaps,50):.1f} ms，"
                       f"p95 ≈ {percentile(gaps,95):.1f} ms（用户感知的「一顿一顿」节奏）")
        infer_vals = [v for v in (to_float(d.get("infer_ms")) for d in partials) if v is not None]
        wait_vals = [v for v in (to_float(d.get("wait_ms")) for d in partials) if v is not None]
        if infer_vals and wait_vals:
            out.append(f"- partial 推理均值 {sum(infer_vals)/len(infer_vals):.1f} ms，"
                       f"节流等待均值 {sum(wait_vals)/len(wait_vals):.1f} ms")
    return "\n".join(out) + "\n"


def main():
    default = os.path.expanduser("~/Library/Application Support/VoiceStick/VoiceStickApp.log")
    parser = argparse.ArgumentParser(description="本地语音输入逐环节延迟评估报告")
    parser.add_argument("log", nargs="?", default=default, help="日志路径，'-' 表示 stdin")
    parser.add_argument("-o", "--output", help="输出到文件（默认 stdout）")
    args = parser.parse_args()

    lines = read_lines(args.log)
    decodes, sessions, uis, timelines, unknown = parse_events(lines)
    if not (decodes or sessions or uis):
        print("未找到 LT 埋点行。请以 VOICESTICK_LATENCY_TRACE=1 运行 app，"
              "或用 `AsrReplayCli ... --pace` 回放并重定向 stderr。", file=sys.stderr)
        return 1
    report = build_report(decodes, sessions, uis, timelines, args.log)
    if args.output:
        with open(args.output, "w") as handle:
            handle.write(report)
        print(f"已写入 {args.output}")
    else:
        print(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
