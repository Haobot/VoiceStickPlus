#!/usr/bin/env python3
"""标点独词识别采样：把「标点名语音 → ASR final → 本地映射」三层失败分开。

对应 Doc/Plan/user-feedback-backlog.md F1 / 2026-12-10 新批次 F12
（「功能不正常：空格，() —— 《》""」）。F1 的第一步不是改代码，而是采样：
  ① ASR 根本没产出该词（引擎自动标点集 / 口语化）→ 换热词或写进文档；
  ② final 是近音词（如「左扩号」）→ 同义词表补录；
  ③ final 正确但未命中映射 → 代码 bug。

流程：macOS say 合成标点名语音 → ffmpeg 转 Ogg Opus 16k mono → 回放真实
ASR（腾讯/火山 WebSocket，凭据读本机 config.toml，不打印不落盘）→ 用仓库
spoken_punctuation.cc 的真实实现算映射结果。

用法：
    python3 probe_spoken_punctuation.py                     # 腾讯（本机默认）
    python3 probe_spoken_punctuation.py --provider volcengine
    python3 probe_spoken_punctuation.py --only 左括号,右括号,空格
    python3 probe_spoken_punctuation.py --with-hotwords     # 标点名进热词后复测

退出码：0 = 采样完成（结果里可能有不识别项，那是被诊断的对象）；
        2 = 环境缺失（无 say/ffmpeg/clang++/凭据）或 ASR 全部失败——不伪造结果。
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from asr_bench import tencent, volcengine  # noqa: E402

REPO_ROOT = HERE.parent.parent
MAC_CONFIG = Path.home() / "Library/Application Support/VoiceStick/config.toml"

# 全量覆盖：与 SpokenPunctuation.swift symbolsByName / spoken_punctuation.cc
# kSpokenPunctuationTable 同步的映射名 + 裸词对照。
DEFAULT_PHRASES = [
    # 点号与常用名
    "逗号", "逗点", "句号", "句点", "问号",
    "叹号", "感叹号", "惊叹号", "顿号", "冒号", "分号",
    # 符号名
    "省略号", "破折号", "波浪号", "间隔号", "空格",
    # 成对（显式方向）
    "左引号", "左双引号", "右引号", "右双引号",
    "左单引号", "右单引号", "左括号", "右括号",
    "左书名号", "右书名号",
    # 数学/技术符号名（2026-12-18 晚真人首测补）
    "百分号", "等号", "等于号", "圆括号", "方括号", "大括号",
    "加号", "减号", "乘号", "除号", "大于号", "小于号",
    # 裸词对照
    "书名号", "引号", "双引号", "单引号", "括号",
]


def load_config() -> dict:
    """读本机 config.toml 顶层键值（与桌面端同源；APPDATA 回退给 Windows 机）。"""
    candidates = [MAC_CONFIG]
    appdata = os.environ.get("APPDATA")
    if appdata:
        candidates.append(Path(appdata) / "VoiceStick" / "config.toml")
    for path in candidates:
        values: dict = {}
        try:
            lines = path.read_text(encoding="utf-8").splitlines()
        except OSError:
            continue
        for raw in lines:
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            value = value.strip()
            if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
                value = value[1:-1]
            values[key.strip()] = value
        if values:
            return values
    return {}


def synthesize(phrase: str, out_dir: Path) -> Path:
    """macOS say 合成 → Ogg Opus 16k mono（与 DebugAudio 同规格）。"""
    aiff = out_dir / (phrase + ".aiff")
    ogg = out_dir / (phrase + ".ogg")
    subprocess.run(["say", "-v", "Tingting", "-o", str(aiff), phrase],
                   check=True, capture_output=True)
    subprocess.run(
        ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-i", str(aiff),
         "-ar", "16000", "-ac", "1", "-c:a", "libopus", "-b:a", "32k", str(ogg)],
        check=True, capture_output=True)
    if not (ogg.exists() and ogg.stat().st_size > 0):
        raise RuntimeError("ogg 为空")
    return ogg


# 引擎↔上行格式配对，与 hy_asr_eval/common.py fmt_for 同口径：Hy-ASR 只收
# 16k 单声道 PCM（voice_format=1），其余引擎 Opus 直传（voice_format=10）。
# 服务端收错格式不报错也不出字（tencent_asr_engine.h:10），必须本地配对。
PCM_ONLY_ENGINES = {"Hy-ASR"}


def pcm_from_ogg(ogg: Path) -> Path:
    """Ogg Opus → 裸 s16le 16k mono PCM（PCM-only 引擎上行用）。"""
    pcm = ogg.with_suffix(".pcm")
    subprocess.run(
        ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-i", str(ogg),
         "-f", "s16le", "-ac", "1", "-ar", "16000", str(pcm)],
        check=True, capture_output=True)
    if not (pcm.exists() and pcm.stat().st_size > 0):
        raise RuntimeError("pcm 为空")
    return pcm


def duration_seconds(ogg: Path) -> float:
    try:
        out = subprocess.run(
            ["ffprobe", "-v", "error", "-show_entries", "format=duration",
             "-of", "csv=p=0", str(ogg)],
            check=True, capture_output=True, text=True).stdout.strip()
        return float(out)
    except (subprocess.CalledProcessError, ValueError):
        return 0.0


HELPER_SOURCE = '''#include "spoken_punctuation.h"
#include <cstdio>
#include <iostream>
#include <string>
int main() {
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto sym = voicestick::SpokenPunctuationOnlySymbol(line);
        // 未映射用 <none>：真实符号可能是 "-"（减号），旧哨兵 "-" 会假阴性。
        std::printf("%s\\t%s\\n", line.c_str(), sym ? sym->c_str() : "<none>");
    }
    return 0;
}
'''


def build_mapper():
    """编译仓库 spoken_punctuation.cc 的映射小工具（真实实现，非 Python 镜像）。"""
    src = REPO_ROOT / "desktop/windows/src/spoken_punctuation.cc"
    hdr_dir = REPO_ROOT / "desktop/windows/src"
    if not shutil.which("clang++") or not src.exists():
        return None
    out_dir = Path(tempfile.mkdtemp(prefix="punct_map_"))
    helper = out_dir / "punct_map.cc"
    binary = out_dir / "punct_map"
    helper.write_text(HELPER_SOURCE, encoding="utf-8")
    result = subprocess.run(
        ["clang++", "-std=c++20", "-O0", "-I" + str(hdr_dir), str(helper),
         str(src), "-o", str(binary)],
        capture_output=True, text=True)
    if result.returncode != 0:
        print("映射工具编译失败：", result.stderr, file=sys.stderr)
        return None
    return binary


def map_text(mapper: Path, text: str) -> str:
    proc = subprocess.run([str(mapper)], input=text + "\n",
                          capture_output=True, text=True)
    line = proc.stdout.rstrip("\n")
    if not line:
        return "<none>"
    return line.split("\t")[-1]


def tencent_hotword_list(words: list[str], weight: int = 10) -> str:
    """腾讯临时热词表格式："词|权重" 逗号分隔（与 run_hotword_bench 同格式）。

    weight=10（词表同步同档，未到 11 超级热词档）。注意腾讯 WS 同传
    hotword_id 与 hotword_list 时只有 hotword_list 生效——本工具只传
    list、不传 id，测的就是「标点名进热词」这一杠杆本身。
    """
    clean = [w for w in words if "|" not in w and "," not in w]
    return ",".join(f"{w}|{weight}" for w in clean[:128])


def main() -> int:
    parser = argparse.ArgumentParser(description="标点独词 ASR 采样")
    parser.add_argument("--provider", default="tencent",
                        choices=["tencent", "volcengine"])
    parser.add_argument("--only", default="", help="逗号分隔的词表子集")
    parser.add_argument("--with-hotwords", action="store_true",
                        help="把本次词表作为热词传入 ASR（复测热词注入效果）")
    parser.add_argument("--keep-audio", action="store_true",
                        help="保留合成音频（默认用后即删）")
    args = parser.parse_args()

    for tool in ("say", "ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            print("环境缺失：" + tool, file=sys.stderr)
            return 2
    cfg = load_config()
    if args.provider == "tencent":
        need = ["tencent_secret_id", "tencent_secret_key", "tencent_appid"]
    else:
        need = ["volcengine_api_key"]
    missing = [k for k in need if not cfg.get(k)]
    if missing:
        print("凭据缺失（config.toml 顶层键）：" + ", ".join(missing), file=sys.stderr)
        return 2
    mapper = build_mapper()

    phrases = [p.strip() for p in args.only.split(",") if p.strip()] or DEFAULT_PHRASES
    # 热词 = 本次被测词表本身（与桌面端「标点名全量进热词」同口径）。
    hotword_kwargs: dict = {}
    if args.with_hotwords:
        if args.provider == "tencent":
            hotword_kwargs["hotword_list"] = tencent_hotword_list(phrases)
        else:
            from asr_bench import hotword_select
            hotword_kwargs["hotwords"] = hotword_select.fit_token_budget(phrases)
    tencent_engine = cfg.get("tencent_engine_model_type", "16k_zh_en")
    out_dir = Path(tempfile.mkdtemp(prefix="punct_probe_"))
    rows = []
    asr_failures = 0
    for phrase in phrases:
        try:
            ogg = synthesize(phrase, out_dir)
        except (subprocess.CalledProcessError, RuntimeError) as exc:
            print(phrase + "\t合成失败: " + str(exc), file=sys.stderr)
            asr_failures += 1
            continue
        dur = duration_seconds(ogg)
        if args.provider == "tencent":
            engine = tencent_engine
            audio_path = ogg
            audio_format = "ogg"
            if engine in PCM_ONLY_ENGINES:
                audio_path = pcm_from_ogg(ogg)
                audio_format = "pcm"
            result = tencent.run_clip(
                audio_path, secret_id=cfg["tencent_secret_id"],
                secret_key=cfg["tencent_secret_key"], appid=cfg["tencent_appid"],
                engine=engine, duration_s=dur, clip_id=phrase, reference=phrase,
                audio_format=audio_format, **hotword_kwargs)
        else:
            result = volcengine.run_clip(
                ogg, api_key=cfg["volcengine_api_key"], duration_s=dur,
                clip_id=phrase, reference=phrase, **hotword_kwargs)
        if not result.success:
            asr_failures += 1
            rows.append({"phrase": phrase, "ok": False,
                         "error": result.error, "final": result.final_text})
            continue
        final = result.final_text
        mapped = map_text(mapper, final) if mapper else "<none>"
        rows.append({"phrase": phrase, "ok": True, "final": final,
                     "mapped": mapped, "hit": mapped != "<none>"})
    if not args.keep_audio:
        shutil.rmtree(out_dir, ignore_errors=True)

    engine_tag = ""
    if args.provider == "tencent":
        engine_tag = "  engine=%s" % tencent_engine
    print("provider=%s%s%s  样本=%d  ASR失败=%d" % (
        args.provider, engine_tag, "  热词=开" if args.with_hotwords else "",
        len(rows), asr_failures))
    header = "%-8s %-18s %-8s %s" % ("词", "ASR final", "映射结果", "判定")
    print(header)
    for row in rows:
        if not row["ok"]:
            print("%-8s %-18s %-8s %s" % (row["phrase"], "<ASR错误>", "-", row["error"]))
            continue
        final = row["final"].strip()
        if row["hit"]:
            verdict = "命中"
        elif final in ("", "，", "。"):
            verdict = "ASR 未产出该词"
        else:
            verdict = "映射未命中"
        print("%-8s %-18s %-8s %s" % (row["phrase"], row["final"],
                                      row["mapped"], verdict))
    print("")
    print(json.dumps(rows, ensure_ascii=False, indent=2))
    return 0 if rows and asr_failures < len(rows) else 2


if __name__ == "__main__":
    raise SystemExit(main())
