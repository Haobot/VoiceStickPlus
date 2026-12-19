#!/usr/bin/env python3
"""只读列出腾讯云账号下的热词表（GetAsrVocabList），可选打印某张表的词（GetAsrVocab）。

用于确认桌面端的热词表自动同步是否真的生效（2026-12-15 之前双端把 X-TC-Action 请求头
转小写发送，API 回 InvalidAction，账号下从没出现过 VoiceStick-Hotwords 表）。本脚本只读，
不创建、不修改任何表；输出里的 VocabId 不是凭据，可入库。

  python vocab_inspect.py
  python vocab_inspect.py --name VoiceStick-Hotwords
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import credentials  # noqa: E402  须先于 asr_bench（它把 scripts/e2e_test 加进 sys.path）
from asr_bench import tencent_vocab  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="", help="额外打印该表的词与权重")
    ap.add_argument("--config", type=Path, default=None)
    args = ap.parse_args()

    creds = credentials(args.config)
    try:
        tables = tencent_vocab.call_api("GetAsrVocabList", {"Limit": 30},
                                        secret_id=creds.secret_id, secret_key=creds.secret_key)
    except tencent_vocab.TencentVocabError as exc:
        print(f"GetAsrVocabList 失败: {creds.scrub(str(exc))}", file=sys.stderr)
        return 1
    vocab_list = tables.get("VocabList", [])
    print(f"vocab count: {len(vocab_list)}")
    for item in vocab_list:
        print(f"  name={item.get('Name')!r} id={item.get('VocabId')} state={item.get('State')}")
    if args.name:
        vocab_id = next((item.get("VocabId") for item in vocab_list
                         if item.get("Name") == args.name), "")
        if not vocab_id:
            print(f"target table {args.name!r}: NOT FOUND")
            return 1
        detail = tencent_vocab.call_api("GetAsrVocab", {"VocabId": vocab_id},
                                        secret_id=creds.secret_id, secret_key=creds.secret_key)
        words = [(w.get("Word"), w.get("Weight")) for w in detail.get("WordWeights", [])]
        print(f"target table {args.name!r}: id={vocab_id} state={detail.get('State')} words(n={len(words)}):")
        for word, weight in words:
            print(f"  {weight:>4}  {word}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
