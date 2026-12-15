"""Hy-ASR 评测小套件的公共件：凭据（只读、不打印）、路径、语料清单、音频转换、结果摘要。

这套脚本来自 2026-12-15 的「腾讯 Hy-ASR（Hy ASR 3.0 实时引擎）评估」，用于回答
「现网腾讯实时 ASR 是不是最新模型、换 Hy-ASR 值不值」。评估结论与原始结果见同目录
results/ 与 README.md。

约定：
- 凭据只从桌面端 config.toml 读取（macOS ~/Library/Application Support/VoiceStick/，
  Windows %APPDATA%\\VoiceStick\\），与 asr_bench 同口径；可能回显服务端/异常文本的输出
  一律先过 Creds.scrub()。
- Hy-ASR（腾讯云标「大模型 2.0」，即 Hy ASR 3.0 的实时接口）**只收 16k 单声道 PCM**
  （voice_format=1），其余引擎走 Opus 直传（voice_format=10）。上行格式由 fmt_for(engine)
  统一决定——把 Opus 发给 Hy-ASR 不会报错，只会得到空结果。
- 无凭据/无音频/无 ffmpeg 时直接报错退出，不 mock 真实链路。
"""
from __future__ import annotations

import json
import os
import platform
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

E2E_DIR = Path(__file__).resolve().parents[1]  # scripts/e2e_test
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

from asr_bench import tencent  # noqa: E402
from asr_bench.metrics import cer  # noqa: E402
from asr_bench.result import ClipResult  # noqa: E402

# 大模型 2.0 实时引擎的规范名。旧名 Hy-ASR-3.0-preview 服务端仍接受，小写 hy-asr 被拒
#（见 results/ 里的 legacy_vad 日志），所以这里不做「友好」归一化，按原样透传。
HY_ENGINE = "Hy-ASR"
# 需要 PCM 上行的引擎；其余一律 Opus。
PCM_ONLY_ENGINES = {HY_ENGINE}
SAMPLE_RATE = 16000
BYTES_PER_SECOND = SAMPLE_RATE * 2  # s16le mono
EMPTY_TRANSCRIPT = "empty transcript"  # run_clip 对「成功但无文本」的 error 标记


# ---------------------------------------------------------------- 路径与凭据

def e2e_dir() -> Path:
    return E2E_DIR


def config_path() -> Path:
    if platform.system() == "Windows":
        appdata = os.environ.get("APPDATA")
        if not appdata:
            raise SystemExit("APPDATA 未设置，无法定位 config.toml")
        return Path(appdata) / "VoiceStick" / "config.toml"
    return Path.home() / "Library" / "Application Support" / "VoiceStick" / "config.toml"


def _parse_flat_toml(text: str) -> dict[str, str]:
    """只取顶层 key = "value"（够凭据用，与 asr_bench.wsproto.load_windows_config 同口径）。"""
    values: dict[str, str] = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or line.startswith("[") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        value = value.strip()
        if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
            value = value[1:-1].replace('\\"', '"').replace("\\\\", "\\")
        values[key.strip()] = value
    return values


def load_config(path: Path | None = None) -> dict[str, str]:
    path = path or config_path()
    try:
        return _parse_flat_toml(path.read_text(encoding="utf-8"))
    except OSError as exc:
        raise SystemExit(f"读不到配置文件 {path}: {exc}") from exc


@dataclass(frozen=True)
class Creds:
    secret_id: str
    secret_key: str
    appid: str

    def scrub(self, text: str) -> str:
        for secret in (self.secret_id, self.secret_key):
            if secret:
                text = text.replace(secret, "***")
        return text


def credentials(path: Path | None = None) -> Creds:
    cfg = load_config(path)
    creds = Creds(cfg.get("tencent_secret_id", ""), cfg.get("tencent_secret_key", ""),
                  cfg.get("tencent_appid", ""))
    missing = [name for name, value in (
        ("tencent_secret_id", creds.secret_id), ("tencent_secret_key", creds.secret_key),
        ("tencent_appid", creds.appid)) if not value]
    if missing:
        raise SystemExit(f"config.toml 缺少腾讯云凭据字段: {', '.join(missing)}"
                         "（集成探测不 mock，无凭据即退出）")
    return creds


# ---------------------------------------------------------------- 语料与音频

def corpus_dir() -> Path:
    return E2E_DIR / "corpus"


def load_manifest() -> dict[str, dict]:
    """合并 corpus.json / hotword_corpus.json / corpus_ext.json（后者不覆盖前者）。"""
    manifest: dict[str, dict] = {}
    for name in ("corpus.json", "hotword_corpus.json", "corpus_ext.json"):
        path = corpus_dir() / name
        if not path.exists():
            continue
        for item in json.loads(path.read_text(encoding="utf-8")):
            manifest.setdefault(item["id"], item)
    return manifest


def debug_audio_dir() -> Path:
    """桌面端 DebugAudio 落盘目录（真实按键录音，含用户语音——转写不得入库）。"""
    if platform.system() == "Windows":
        base = Path(os.environ.get("LOCALAPPDATA", "")) if os.environ.get("LOCALAPPDATA") else None
        if base is None:
            raise SystemExit("LOCALAPPDATA 未设置，请用 --debug-dir 指定 DebugAudio 目录")
        return base / "VoiceStick" / "DebugAudio"
    return Path.home() / "Library" / "Application Support" / "VoiceStick" / "DebugAudio"


def fmt_for(engine: str) -> str:
    return "pcm" if engine in PCM_ONLY_ENGINES else "ogg"


def require_ffmpeg(explicit: str | None = None) -> str:
    import shutil
    ffmpeg = explicit or shutil.which("ffmpeg")
    if not ffmpeg:
        raise SystemExit("找不到 ffmpeg（ogg→pcm 转换需要）；Windows 可用 --ffmpeg 指定路径")
    return ffmpeg


def pcm_from_ogg(ogg: Path, cache_dir: Path, ffmpeg: str | None = None) -> Path:
    """把 Ogg Opus 解成 s16le/16k/mono PCM（按文件名缓存；源文件更新则重转）。"""
    cache_dir.mkdir(parents=True, exist_ok=True)
    pcm = cache_dir / (ogg.stem + ".pcm")
    if pcm.exists() and pcm.stat().st_mtime >= ogg.stat().st_mtime:
        return pcm
    subprocess.run(
        [require_ffmpeg(ffmpeg), "-v", "error", "-y", "-i", str(ogg),
         "-f", "s16le", "-ac", "1", "-ar", str(SAMPLE_RATE), str(pcm)],
        check=True,
    )
    return pcm


def work_dir(name: str = "hy_asr_eval") -> Path:
    """本机临时工作目录（PCM 缓存、合成样本、含真实语音的转写）。"""
    path = Path(tempfile.gettempdir()) / name
    path.mkdir(parents=True, exist_ok=True)
    return path


def clip_duration(clip: str) -> float:
    """语料时长取自 corpus/<id>.pcm 的字节数（ogg/pcm 同源同长）。"""
    return (corpus_dir() / f"{clip}.pcm").stat().st_size / BYTES_PER_SECOND


def run_clip(path: Path, *, creds: Creds, engine: str, audio_format: str,
             duration: float, clip_id: str, reference: str = "", hotword_list: str = "",
             hotword_id: str = "", round_no: int = 1, category: str = "",
             timeout: float = 30.0) -> ClipResult:
    return tencent.run_clip(
        path, secret_id=creds.secret_id, secret_key=creds.secret_key, appid=creds.appid,
        engine=engine, timeout=timeout, duration_s=duration, clip_id=clip_id,
        round_no=round_no, category=category, reference=reference,
        hotword_list=hotword_list, hotword_id=hotword_id, audio_format=audio_format,
    )


def is_empty(res: ClipResult) -> bool:
    """服务端正常收尾但没出字（边界样本里这通常是「好结果」，不是失败）。"""
    return (not res.success) and res.error == EMPTY_TRANSCRIPT and not res.server_errors


# ---------------------------------------------------------------- 文本与统计

_PUNCT = "，。、！？；：“”‘’（）()[]{}<>,.!?:;\"'-—…·"


def normalize_text(text: str) -> str:
    """比对两条转写是否「相同」用的归一化：小写 + 去空白与中英标点。"""
    return "".join(ch for ch in text.lower() if not ch.isspace() and ch not in _PUNCT)


def percentile(values: list[float], q: float) -> float:
    """最近秩百分位（q∈[0,100]）；空列表返回 nan。"""
    if not values:
        return float("nan")
    ordered = sorted(values)
    idx = min(len(ordered) - 1, max(0, int(round(q / 100.0 * (len(ordered) - 1)))))
    return ordered[idx]


def summarize(results: list[ClipResult]) -> str:
    """一组回放的汇总行：成功率、CER 均值、尾延迟/首字延迟分位。"""
    ok = [r for r in results if r.success]
    cers = [cer(r.reference, r.final_text) for r in ok if r.reference]
    tails = [r.tail_latency_ms for r in ok if r.tail_latency_ms is not None]
    firsts = [r.first_partial_latency_ms for r in ok if r.first_partial_latency_ms is not None]
    parts = [f"success={len(ok)}/{len(results)}"]
    if cers:
        parts.append(f"cer_mean={sum(cers) / len(cers):.4f}")
    if tails:
        parts.append(f"tail_p50={percentile(tails, 50):.0f}ms tail_p95={percentile(tails, 95):.0f}ms "
                     f"tail_max={max(tails):.0f}ms")
    if firsts:
        parts.append(f"first_p50={percentile(firsts, 50):.0f}ms first_max={max(firsts):.0f}ms")
    return " ".join(parts)


# ---------------------------------------------------------------- 能量扫描（门控标定）

# 门控敏感性分析扫的门限 / 最短有声时长组合（dBFS / ms）。
GATE_GRID_THRESHOLDS_DBFS = (-60.0, -55.0, -50.0, -45.0, -40.0, -35.0)
GATE_GRID_MIN_ACTIVE_MS = (40, 80, 120, 240, 480)


def decode_pcm(path: Path, ffmpeg: str | None = None) -> bytes:
    """任意音频解成 s16le/16k/mono 的原始字节；.pcm 本来就是这个格式，直接读。"""
    if path.suffix == ".pcm":
        return path.read_bytes()
    return subprocess.run(
        [require_ffmpeg(ffmpeg), "-v", "error", "-i", str(path),
         "-f", "s16le", "-ac", "1", "-ar", str(SAMPLE_RATE), "-"],
        capture_output=True, check=True,
    ).stdout


def frame_energy(path: Path, frame_ms: int = 20, ffmpeg: str | None = None) -> dict[str, float]:
    """逐帧 RMS 能量统计（dBFS，满幅=0）：max/min 帧能量、样本峰值、超门限帧占比，
    外加各门限下的有声毫秒数（active_ms，键为门限整数值）。

    需 numpy。全零帧按 -100 dBFS 计。
    """
    try:
        import numpy as np
    except ImportError as exc:  # pragma: no cover
        raise SystemExit("需要 numpy（pip install numpy）") from exc
    raw = decode_pcm(path, ffmpeg)
    samples = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    size = SAMPLE_RATE * frame_ms // 1000
    count = len(samples) // size
    if count == 0:
        return {}
    frames = samples[: count * size].reshape(count, size)
    rms_db = 20.0 * np.log10(np.maximum(np.sqrt(np.mean(frames ** 2, axis=1)), 1e-5))
    return {
        "dur": round(len(samples) / SAMPLE_RATE, 2),
        "max_db": round(float(rms_db.max()), 2),
        "min_db": round(float(rms_db.min()), 2),
        "peak_db": round(float(20.0 * np.log10(max(float(np.abs(samples).max()), 1e-5))), 2),
        "active_frac": round(float(np.mean(rms_db > GATE_THRESHOLD_DBFS)), 4),
        # 门限敏感性分析用：各门限下有声帧的累计毫秒数
        "active_ms": {str(int(t)): round(float(np.mean(rms_db > t)) * frame_ms * count)
                      for t in GATE_GRID_THRESHOLDS_DBFS},
    }


def list_debug_recordings(debug_dir: Path) -> list[Path]:
    """设备录音 <时间>-<设备>-session-N.ogg；排除 .raw.ogg（增强前原件）与 host_*.wav。"""
    return sorted(p for p in debug_dir.glob("*.ogg") if not p.name.endswith(".raw.ogg"))


def scan_debug_energy(debug_dir: Path, frame_ms: int = 20, ffmpeg: str | None = None) -> list[dict]:
    """扫描目录下全部设备录音的能量统计（含文件名，仅供本机使用，不得入库）。"""
    rows: list[dict] = []
    for path in list_debug_recordings(debug_dir):
        stats = frame_energy(path, frame_ms, ffmpeg)
        if stats:
            rows.append({"name": path.stem, **stats})
    return rows


def histogram(values: list[float], bucket: float = 5.0, low: float = -90.0, high: float = 0.0) -> dict[str, int]:
    """按 bucket dB 分桶计数，键为桶下界；超出 [low, high) 的值截到边界桶。"""
    counts: dict[str, int] = {}
    for value in values:
        clipped = min(max(value, low), high - 1e-9)
        key = str(int(clipped // bucket * bucket))
        counts[key] = counts.get(key, 0) + 1
    return {key: counts[key] for key in sorted(counts, key=int)}


# 客户端能量门控的默认阈值/最短有声时长（与 macOS SpeechEnergyGate、Windows speech_energy_gate 同值）。
GATE_THRESHOLD_DBFS = -50.0
GATE_MIN_ACTIVE_MS = 120
