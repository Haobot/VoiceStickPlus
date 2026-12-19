#!/usr/bin/env python3
"""设备麦 vs 主机麦 A/B：把同一句话的两段录音送同一腾讯实时 ASR 端点，分离「拾音层」与「ASR 层」。

背景：用户反馈「同一句话，VoiceStick 采集的音频识别错误率高于微信语音输入法」。
项目离线基准已证明干净 16k Opus/32kbps 语料 CER 仅 ~0.009（见
Doc/Expe/asr-bench-baseline-2026-08-01.md），故差距只可能来自设备产出的那段音频。
本脚本用三条 lane 把差距拆开（回放是确定性的，同字节输入 → 同文本）：

  L1 device-opus  设备 DebugAudio 的 Ogg Opus 原样回放  ← 真实链路
  L2 device-pcm   L1 解码成 16k PCM 再回放             ← 去掉 Opus 编码损耗
  L3 host-pcm     主机（内置麦）录音解码成 16k PCM 回放  ← 换掉拾音前端

判读：
  L1 明显差于 L2  → 编码/丢帧是主因（查 Opus complexity/码率、frame_ratio）
  L2 明显差于 L3  → 拾音前端是主因（麦克风/摆位/AGC/缺 NS/click guard 起始门）

用法：
    # 只测客观指标（不联网、不需凭据）
    python3 compare_mic_ab.py --device ~/Library/Application\\ Support/VoiceStick/DebugAudio/xxx.ogg --no-replay

    # 录主机麦 6 秒，再和设备录音一起回放对比
    python3 compare_mic_ab.py --device xxx.ogg --capture-host 6 --host-input 0 --reference "同一句话的文本"

    # 已有主机录音文件
    python3 compare_mic_ab.py --device xxx.ogg --host /tmp/host.wav --reference "..."

凭据从 ~/Library/Application Support/VoiceStick/config.toml（macOS）或
%APPDATA%/VoiceStick/config.toml（Windows）读取，不打印不落盘。
退出码：0=跑完；2=前置缺失（ffmpeg/凭据/输入文件）；1=无有效结果。
"""
from __future__ import annotations

import argparse
import array
import json
import math
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from asr_bench import tencent  # noqa: E402
from asr_bench.metrics import cer  # noqa: E402
from asr_bench.wsproto import demux_ogg_packets  # noqa: E402

MAC_CONFIG = Path.home() / "Library/Application Support/VoiceStick" / "config.toml"
DEBUG_AUDIO_DIR = MAC_CONFIG.parent / "DebugAudio"
PCM_BYTES_PER_SEC = 32000  # 16kHz s16le mono
FRAME_SECONDS = 0.04       # 固件 Opus 帧长（audio_pipeline AUDIO_FRAME_MS=40）
FRAME_BYTES = 1280         # 40ms @16k s16le mono
SILENCE_THRESHOLD_DBFS = -45.0
WINDOW_MS = 20


# ---------------------------------------------------------------- 配置 / 工具

def load_config() -> dict[str, str]:
    """读本机 config.toml 顶层键值（不解析 section，够凭据用；与其余回放工具一致）。"""
    candidates = [MAC_CONFIG]
    appdata = os.environ.get("APPDATA")
    if appdata:
        candidates.append(Path(appdata) / "VoiceStick" / "config.toml")
    for path in candidates:
        try:
            lines = path.read_text(encoding="utf-8").splitlines()
        except OSError:
            continue
        values: dict[str, str] = {}
        for raw in lines:
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            value = value.strip()
            if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
                value = value[1:-1].replace('\\"', '"').replace("\\\\", "\\")
            values[key.strip()] = value
        if values:
            return values
    return {}


def require_ffmpeg() -> None:
    for tool in ("ffmpeg", "ffprobe"):
        if not _which(tool):
            print(f"需要 {tool}（brew install ffmpeg）", file=sys.stderr)
            sys.exit(2)


def _which(tool: str) -> str | None:
    from shutil import which
    return which(tool)


def probe_duration(path: Path) -> float:
    out = subprocess.run(
        ["ffprobe", "-v", "error", "-show_entries", "format=duration",
         "-of", "default=nw=1:nk=1", str(path)],
        capture_output=True, text=True, check=True).stdout.strip()
    return float(out)


def decode_pcm16k(path: Path) -> bytes:
    """任意音频 → 16kHz 单声道 s16le PCM。"""
    return subprocess.run(
        ["ffmpeg", "-v", "error", "-i", str(path),
         "-ac", "1", "-ar", "16000", "-f", "s16le", "-"],
        capture_output=True, check=True).stdout


def capture_host_mic(seconds: float, device_index: str, out: Path) -> None:
    """用 ffmpeg avfoundation 抓主机麦（首次会触发系统麦克风权限弹窗）。"""
    subprocess.run(
        ["ffmpeg", "-v", "error", "-y", "-f", "avfoundation",
         "-i", f":{device_index}", "-ac", "1", "-ar", "16000",
         "-t", str(seconds), str(out)],
        check=True)


# ---------------------------------------------------------------- 客观指标

def _as_int16(pcm: bytes) -> array.array:
    usable = len(pcm) - (len(pcm) % 2)
    a = array.array("h")
    a.frombytes(pcm[:usable])
    if sys.byteorder != "little":
        a.byteswap()
    return a


def rms_dbfs(pcm: bytes) -> float:
    a = _as_int16(pcm)
    if not a:
        return -120.0
    mean_sq = sum(float(x) * x for x in a) / len(a)
    rms = math.sqrt(mean_sq) / 32768.0
    return 20 * math.log10(rms) if rms > 1e-9 else -120.0


def peak_dbfs(pcm: bytes) -> float:
    a = _as_int16(pcm)
    if not a:
        return -120.0
    peak = max(abs(x) for x in a) / 32768.0
    return 20 * math.log10(peak) if peak > 1e-9 else -120.0


def lead_silence_ms(pcm: bytes) -> float | None:
    """首个 20ms 窗 RMS 越过 -45dBFS 的起点（ms）；全程安静返回 None。
    设备侧这里通常 = click guard 静音+淡入（120ms）叠加说话起始延迟。"""
    win = PCM_BYTES_PER_SEC // 1000 * WINDOW_MS
    for start in range(0, len(pcm) - win + 1, win):
        if rms_dbfs(pcm[start:start + win]) > SILENCE_THRESHOLD_DBFS:
            return start / PCM_BYTES_PER_SEC * 1000.0
    return None


def active_rms_dbfs(pcm: bytes) -> float | None:
    """只统计有语音的 20ms 窗（窗 RMS>-45dBFS），近似可与 AGC 目标(-12dBFS)对标的电平。
    整段 RMS 被句间停顿拉低，不能直接和 AGC 目标比；这个量才可以。"""
    win = PCM_BYTES_PER_SEC // 1000 * WINDOW_MS
    vals = [r for r in (rms_dbfs(pcm[s:s + win])
                        for s in range(0, len(pcm) - win + 1, win))
            if r > SILENCE_THRESHOLD_DBFS]
    if not vals:
        return None
    mean = sum(10 ** (v / 10) for v in vals) / len(vals)
    return 10 * math.log10(mean)


def frame_stats(path: Path, duration: float) -> dict:
    """Ogg 输入才有帧比例：frames*40ms / 时长。明显 <1 表示丢帧/截尾（设备端没发帧）。"""
    if path.suffix.lower() not in {".ogg", ".opus"}:
        return {}
    try:
        frames = len(demux_ogg_packets(path))
    except Exception as e:  # noqa: BLE001 - 损坏文件不阻断指标输出
        return {"frames": None, "frame_error": f"{type(e).__name__}: {e}"}
    expected = duration / FRAME_SECONDS if duration > 0 else 0
    return {
        "frames": frames,
        "frames_expected": round(expected, 1),
        "frame_ratio": round(frames / expected, 3) if expected > 0 else None,
    }


def audio_metrics(path: Path, pcm: bytes, with_frames: bool = False) -> dict:
    """with_frames 只对设备 DebugAudio 开：那份 Ogg 是 OggOpusMuxer 的一页一帧，
    才能用 frames*40ms/时长 判丢帧；主机录音（任意 ffmpeg 产物/20ms 帧）不适用。"""
    duration = len(pcm) / PCM_BYTES_PER_SEC
    m = {
        "file": str(path),
        "duration_s": round(duration, 3),
        "rms_dbfs": round(rms_dbfs(pcm), 1),
        "active_rms_dbfs": (None if (a := active_rms_dbfs(pcm)) is None else round(a, 1)),
        "peak_dbfs": round(peak_dbfs(pcm), 1),
        "lead_silence_ms": (None if (v := lead_silence_ms(pcm)) is None else round(v, 1)),
    }
    if with_frames:
        m.update(frame_stats(path, duration))
    return m


# ---------------------------------------------------------------- 回放

def replay_ogg(path: Path, cfg: dict, engine: str, timeout: float):
    return tencent.run_clip(
        path, secret_id=cfg["tencent_secret_id"], secret_key=cfg["tencent_secret_key"],
        appid=cfg["tencent_appid"], engine=engine, timeout=timeout,
        duration_s=probe_duration(path), clip_id=path.stem, audio_format="ogg")


def replay_pcm(pcm: bytes, tmp: Path, name: str, cfg: dict, engine: str, timeout: float):
    tmp_path = tmp / f"{name}.pcm"
    tmp_path.write_bytes(pcm)
    return tencent.run_clip(
        tmp_path, secret_id=cfg["tencent_secret_id"], secret_key=cfg["tencent_secret_key"],
        appid=cfg["tencent_appid"], engine=engine, timeout=timeout,
        duration_s=len(pcm) / PCM_BYTES_PER_SEC, clip_id=name, audio_format="pcm")


# ---------------------------------------------------------------- 主流程

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--device", default="", help="设备 DebugAudio 的 .ogg（不传则跑 --list-device 提示）")
    ap.add_argument("--host", default="", help="已录好的主机麦音频（wav/m4a/ogg…）")
    ap.add_argument("--capture-host", type=float, default=0.0,
                    help="现场抓主机麦 N 秒（ffmpeg avfoundation）")
    ap.add_argument("--host-input", default="0",
                    help="avfoundation 音频设备序号（ffmpeg -f avfoundation -list_devices true -i \"\" 查看）")
    ap.add_argument("--reference", default="", help="这句话的标准文本；给了就算 CER")
    ap.add_argument("--engine", default="", help="覆盖腾讯 engine_model_type（默认读 config，否则 16k_zh_en）")
    ap.add_argument("--timeout", type=float, default=20.0, help="单条等待结果超时秒数")
    ap.add_argument("--no-replay", action="store_true", help="只输出客观指标，不回放（离线）")
    ap.add_argument("--json", default="", help="把结果写成 JSON")
    args = ap.parse_args()

    require_ffmpeg()

    device: Path | None = Path(args.device).expanduser() if args.device else None
    if device and not device.exists():
        print(f"设备录音不存在: {device}", file=sys.stderr)
        return 2

    tmp = Path(tempfile.mkdtemp(prefix="mic_ab_"))
    host: Path | None = Path(args.host).expanduser() if args.host else None
    if args.capture_host > 0:
        host = tmp / "host_capture.wav"
        print(f"[抓麦克风 {args.capture_host}s → {host}]")
        capture_host_mic(args.capture_host, args.host_input, host)
    if host and not host.exists():
        print(f"主机录音不存在: {host}", file=sys.stderr)
        return 2
    if not device and not host:
        print("至少给 --device 或 --host/--capture-host 之一；"
              f"设备录音目录：{DEBUG_AUDIO_DIR}", file=sys.stderr)
        return 2

    report: dict = {"lanes": [], "metrics": {}}
    lanes: list[tuple[str, Path, bytes, str]] = []  # (lane, path, pcm, audio_format)

    if device:
        dev_pcm = decode_pcm16k(device)
        report["metrics"]["device"] = audio_metrics(device, dev_pcm, with_frames=True)
        lanes.append(("device-opus", device, dev_pcm, "ogg"))
        lanes.append(("device-pcm", device, dev_pcm, "pcm"))
    if host:
        host_pcm = decode_pcm16k(host)
        report["metrics"]["host"] = audio_metrics(host, host_pcm)
        lanes.append(("host-pcm", host, host_pcm, "pcm"))

    print("\n== 客观指标 ==")
    for who, m in report["metrics"].items():
        extra = ""
        if m.get("frame_ratio") is not None:
            extra = (f" frames={m['frames']}/{m['frames_expected']}"
                     f" ratio={m['frame_ratio']}")
        print(f"  [{who}] {m['duration_s']}s rms={m['rms_dbfs']}dBFS "
              f"active_rms={m['active_rms_dbfs']}dBFS peak={m['peak_dbfs']}dBFS "
              f"lead_silence={m['lead_silence_ms']}ms{extra}")

    if args.no_replay:
        _dump(args.json, report)
        return 0

    cfg = load_config()
    missing = [k for k in ("tencent_secret_id", "tencent_secret_key", "tencent_appid")
               if not cfg.get(k)]
    if missing:
        print(f"缺少凭据: {', '.join(missing)}（config.toml）", file=sys.stderr)
        return 2
    engine = args.engine or cfg.get("tencent_engine_model_type") or "16k_zh_en"

    print(f"\n== 回放（tencent {engine}）==")
    ok = 0
    for lane, path, pcm, fmt in lanes:
        if fmt == "ogg":
            res = replay_ogg(path, cfg, engine, args.timeout)
        else:
            res = replay_pcm(pcm, tmp, lane, cfg, engine, args.timeout)
        entry = {
            "lane": lane,
            "success": res.success,
            "text": res.final_text,
            "error": res.error,
            "server_errors": res.server_errors,
        }
        if args.reference:
            entry["cer"] = round(cer(args.reference, res.final_text), 4) if res.success else None
        report["lanes"].append(entry)
        ok += 1 if res.success else 0
        cer_txt = f" cer={entry.get('cer')}" if args.reference else ""
        status = "OK " if res.success else f"ERR({res.error})"
        print(f"  {lane:12s} {status} {res.final_text!r}{cer_txt}")

    print("\n判读：L1 device-opus vs L2 device-pcm 分离编码/丢帧；"
          "L2 device-pcm vs L3 host-pcm 分离拾音前端。")
    _dump(args.json, report)
    return 0 if ok else 1


def _dump(path_str: str, report: dict) -> None:
    if not path_str:
        return
    Path(path_str).expanduser().write_text(
        json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"已写出 {path_str}")


if __name__ == "__main__":
    sys.exit(main())
