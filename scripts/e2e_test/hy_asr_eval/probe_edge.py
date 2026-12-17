#!/usr/bin/env python3
"""合成边界样本的双引擎对拍：静音 / 低噪 / 纯音 / 极短语句 / 首尾静音。

目的：看各引擎在「没有人说话」或「几乎没人说话」的音频上会不会幻听出文字。
Voice Stick 现网把最终文本直接注入，Hy-ASR 在纯静音上会出字（见 results/edge.txt），
客户端因此必须有能量门控——这个脚本是那道门控的验收工具。

样本首次运行时用 ffmpeg 合成（macOS 另有两条 `say` TTS 短句），缓存在本机临时目录：
  silence_1s / whnoise_low_1s / whnoise_mid_3s / brownnoise_3s / tone_2s
  short_dui（「对。」）/ short_haode（「好的。」）/ short_dui_padded（对。+首尾各 1s 静音）
  lead_trail_sil（语料 short_01 首尾各加 1s 静音）

  python probe_edge.py                      # 全部样本，16k_zh×1 + Hy-ASR×2
  python probe_edge.py --clips silence_1s,tone_2s --hy-rounds 3 --out edge.txt

每行的 max= 是该样本 20ms 帧 RMS 的最大值（dBFS），对照门控门限 -50 dBFS 看：
门限以下的样本被门控直接判「没人说话」，门限以上的才轮到引擎出不出字。
消耗真实额度（样本都很短，一轮合计约半分钟音频）。
"""
from __future__ import annotations

import argparse
import platform
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import (  # noqa: E402
    SAMPLE_RATE, corpus_dir, credentials, frame_energy, is_empty, require_ffmpeg, run_clip, work_dir,
)

# 合成噪声/静音/纯音：ffmpeg lavfi 参数（-t 控制时长）。
# anoisesrc 的 amplitude 是均匀分布噪声的峰值，RMS ≈ amplitude/√3，比峰值低 4.8 dB。
SYNTH_CLIPS: dict[str, list[str]] = {
    "silence_1s": ["-f", "lavfi", "-i", "anullsrc=r=16000:cl=mono", "-t", "1"],
    # 白噪声 amplitude=0.001 ≈ -64 dBFS：比语音底噪还低的「极安静房间」，在门限（-50）以下
    "whnoise_low_1s": ["-f", "lavfi", "-i",
                       "anoisesrc=color=white:amplitude=0.001:r=16000:seed=11", "-t", "1"],
    # 白噪声 amplitude=0.02 ≈ -38 dBFS：风扇/空调量级的底噪，在门限以上（会被门控放行）
    "whnoise_mid_3s": ["-f", "lavfi", "-i",
                       "anoisesrc=color=white:amplitude=0.02:r=16000:seed=12", "-t", "3"],
    "brownnoise_3s": ["-f", "lavfi", "-i",
                      "anoisesrc=color=brown:amplitude=0.05:r=16000:seed=13", "-t", "3"],
    # 440 Hz 纯音，sine 默认幅度 ≈ -21 dBFS：响度与说话相当、但没有人声
    "tone_2s": ["-f", "lavfi", "-i", "sine=frequency=440:sample_rate=16000", "-t", "2"],
}
# macOS `say` 合成的极短语句（≤0.7s，考验 VAD 与尾延迟）。非 macOS 平台自动跳过。
TTS_CLIPS: dict[str, str] = {"short_dui": "对。", "short_haode": "好的。"}
DEFAULT_CLIPS = list(SYNTH_CLIPS) + list(TTS_CLIPS) + ["short_dui_padded", "lead_trail_sil"]


def ffmpeg(args: list[str], ffmpeg_bin: str) -> None:
    subprocess.run([ffmpeg_bin, "-v", "error", "-y", *args], check=True)


def pcm_to_ogg(pcm: Path, ffmpeg_bin: str) -> Path:
    """与语料同参数的 Opus 封装（gen_corpus.py：libopus 32k voip）。"""
    ogg = pcm.with_suffix(".ogg")
    if not ogg.exists() or ogg.stat().st_mtime < pcm.stat().st_mtime:
        ffmpeg(["-f", "s16le", "-ar", str(SAMPLE_RATE), "-ac", "1", "-i", str(pcm),
                "-c:a", "libopus", "-b:a", "32k", "-application", "voip", str(ogg)], ffmpeg_bin)
    return ogg


def synth(name: str, work: Path, ffmpeg_bin: str, say_voice: str) -> Path | None:
    """生成（或取缓存）样本的 .pcm 与 .ogg，返回 .pcm；无法生成的返回 None。"""
    pcm = work / f"{name}.pcm"
    if pcm.exists():
        return pcm
    if name in SYNTH_CLIPS:
        ffmpeg([*SYNTH_CLIPS[name], "-f", "s16le", "-ac", "1", "-ar", str(SAMPLE_RATE),
                str(pcm)], ffmpeg_bin)
    elif name in TTS_CLIPS:
        if platform.system() != "Darwin" or not say_voice:
            return None  # 非中文语音环境
        wav = work / f"{name}.wav"
        # --data-format 只对 .wav 输出生效；写 .aiff 会报「Opening output file failed: fmt?」
        subprocess.run(["say", "-v", say_voice, "-o", str(wav), "--data-format=LEI16@16000",
                        TTS_CLIPS[name]], check=True)
        ffmpeg(["-i", str(wav), "-f", "s16le", "-ac", "1", "-ar", str(SAMPLE_RATE), str(pcm)],
               ffmpeg_bin)
    elif name == "short_dui_padded":
        src = synth("short_dui", work, ffmpeg_bin, say_voice)
        if src is None:
            return None
        ffmpeg(["-f", "s16le", "-ar", str(SAMPLE_RATE), "-ac", "1", "-i", str(src),
                "-af", "adelay=1000,apad=pad_dur=1", "-f", "s16le", str(pcm)], ffmpeg_bin)
    elif name == "lead_trail_sil":
        src = corpus_dir() / "short_01.pcm"
        if not src.exists():
            return None
        ffmpeg(["-f", "s16le", "-ar", str(SAMPLE_RATE), "-ac", "1", "-i", str(src),
                "-af", "adelay=1000,apad=pad_dur=1", "-f", "s16le", str(pcm)], ffmpeg_bin)
    else:
        return None
    pcm_to_ogg(pcm, ffmpeg_bin)
    return pcm


def first_chinese_say_voice() -> str:
    out = subprocess.run(["say", "-v", "?"], capture_output=True, text=True, check=True).stdout
    # 行形如「Tingting (中文（中国大陆）)    zh_CN    # 你好！我是婷婷。」：语言码后面还有注释，
    # 只能按列匹配，不能 endswith。
    zh = [line.split()[0] for line in out.splitlines()
          if "zh_CN" in line.split() or "zh_TW" in line.split()]
    # Tingting 是标准普通话女声（其余多为趣味语音），有则优先
    return "Tingting" if "Tingting" in zh else zh[0] if zh else ""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--clips", default=",".join(DEFAULT_CLIPS), help="逗号分隔，默认全部")
    ap.add_argument("--hy-rounds", type=int, default=2, help="Hy-ASR 重复轮数（幻听有随机性）")
    ap.add_argument("--legacy-rounds", type=int, default=1, help="对照引擎重复轮数")
    ap.add_argument("--legacy-engine", default="16k_zh", help="对照引擎（Opus 直传）")
    ap.add_argument("--hy-engine", default="Hy-ASR")
    ap.add_argument("--ffmpeg", default=None)
    ap.add_argument("--say-voice", default="", help="macOS say 中文语音名（默认自动找 zh_CN/zh_TW）")
    ap.add_argument("--work-dir", type=Path, default=None, help="样本缓存目录（默认系统临时目录）")
    ap.add_argument("--config", type=Path, default=None)
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()

    ffmpeg_bin = require_ffmpeg(args.ffmpeg)
    work = args.work_dir or work_dir("hy_asr_eval/edge")
    work.mkdir(parents=True, exist_ok=True)
    creds = credentials(args.config)
    variants = [(args.legacy_engine, "ogg", args.legacy_rounds, ""), (args.hy_engine, "pcm", args.hy_rounds, "")]

    lines: list[str] = []
    nonempty: dict[str, int] = {}
    runs: dict[str, int] = {}
    for name in [c.strip() for c in args.clips.split(",") if c.strip()]:
        try:
            pcm = synth(name, work, ffmpeg_bin, args.say_voice or first_chinese_say_voice())
        except (subprocess.CalledProcessError, FileNotFoundError) as exc:
            print(f"SKIP {name}: 合成失败 {exc}")
            continue
        if pcm is None:
            print(f"SKIP {name}: 当前平台无法生成（TTS 样本需 macOS 且有中文 say 语音，可用 --say-voice 指定）")
            continue
        duration = pcm.stat().st_size / (SAMPLE_RATE * 2)
        level = frame_energy(pcm, 20, ffmpeg_bin).get("max_db", 0.0)
        for engine, fmt, rounds, tag in variants:
            for rnd in range(1, rounds + 1):
                res = run_clip(pcm.with_suffix(".ogg") if fmt == "ogg" else pcm, creds=creds,
                               engine=engine, audio_format=fmt, duration=duration,
                               clip_id=name, round_no=rnd)
                text = res.final_text if res.success else ""
                if text:
                    nonempty[engine] = nonempty.get(engine, 0) + 1
                runs[engine] = runs.get(engine, 0) + 1
                if res.success:
                    state = "ok"
                elif is_empty(res):
                    state = "EMPTY"
                else:
                    state = f"ERR({creds.scrub(res.error)})"
                tail = (f"{res.tail_latency_ms:.0f}ms"
                        if res.tail_latency_ms is not None else "-")
                lines.append(
                    f"{name:18s} {duration:4.2f}s max={level:7.1f}dBFS "
                    f"{engine:7s}{('r' + str(rnd)) if rounds > 1 else '':4s} "
                    f"{state:8s} tail={tail:6s} text={text!r} "
                    f"srv={[creds.scrub(e) for e in res.server_errors]}")
                print(lines[-1])
    footer = "non-empty text count: " + ", ".join(
        f"{engine}={nonempty.get(engine, 0)}/{runs[engine]}" for engine, *_rest in variants if engine in runs)
    print(footer)
    lines.append(footer)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"written: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
