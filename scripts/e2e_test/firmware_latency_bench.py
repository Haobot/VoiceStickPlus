#!/usr/bin/env python3
"""固件启动/音频初始化延迟真机采集工具（2026-12-23）。

用途：给 Doc/Plan/firmware-latency-baseline 等基线补 N 次可重复样本。
- boot→广播：通过 pyserial 重新打开串口复位设备（reset_reason=USB），读设备日志里
  'voice_ble: advertising as VS-...' 的毫秒时间戳。
- audio 首帧：BLE 连接后下发 remote_button_down 保持 hold-ms，再 remote_button_up；
  解析串口日志 'latency: init_i2s/init_codec/init_opus' 和 'first frame enqueued'。

依赖：pyserial、bleak；macOS 需先退出 VoiceStick.app（它占了 state_tx 订阅时，
脚本重连会拿不到 state burst）。设备名字默认 VS-53A8。

用法:
  python3 scripts/e2e_test/firmware_latency_bench.py --port /dev/cu.usbmodem11301 \
      --device-id 53A8 --boot-samples 5 --sessions 10 --out /tmp/vs_latency.json
  python3 scripts/e2e_test/firmware_latency_bench.py --self-test
"""
import argparse
import asyncio
import json
import math
import re
import statistics
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wifi_provision_ota as wi
from bleak import BleakClient

AUDIO_TX_UUID = '8f2f0b84-6e6f-4b23-88f7-3a3ceafc5101'

RE_ADV = re.compile(r'I \((\d+)\) voice_ble: advertising as VS-')
RE_INIT = {
    'init_i2s_us': re.compile(r'latency: init_i2s (\d+)us'),
    'init_codec_us': re.compile(r'latency: init_codec (\d+)us'),
    'init_opus_us': re.compile(r'latency: init_opus (\d+)us'),
    'first_frame_enqueued_us': re.compile(r'latency: first frame enqueued (\d+)us'),
}


def percentile(values, pct):
    if not values:
        return None
    a = sorted(values)
    idx = max(0, min(len(a) - 1, math.ceil(pct / 100.0 * len(a)) - 1))
    return a[idx]


def summary(values):
    if not values:
        return None
    return {
        'n': len(values),
        'mean': round(statistics.mean(values), 1),
        'p50': percentile(values, 50),
        'p95': percentile(values, 95),
        'p99': percentile(values, 99),
        'min': min(values),
        'max': max(values),
    }


def parse_metrics(text):
    out = {}
    for key, rx in RE_INIT.items():
        out[key] = [int(x) for x in rx.findall(text)]
    return out


def parse_boot_adv_ms(text):
    m = RE_ADV.search(text)
    return int(m.group(1)) if m else None


def collect_boot_samples(port, samples, per_try=3.0):
    import serial
    vals = []
    for i in range(samples):
        s = serial.Serial(port, 115200, timeout=0.1)
        s.dtr = False
        s.rts = False
        buf = bytearray()
        deadline = time.time() + per_try
        try:
            while time.time() < deadline:
                chunk = s.read(4096)
                if chunk:
                    buf.extend(chunk)
                    if parse_boot_adv_ms(buf.decode(errors='replace')) is not None:
                        break
        finally:
            s.close()
        v = parse_boot_adv_ms(buf.decode(errors='replace'))
        print('boot sample %d: %s ms' % (i + 1, v if v is not None else 'MISS'), flush=True)
        if v is not None:
            vals.append(v)
        time.sleep(.25)
    return vals


async def collect_audio(port, device_id, sessions, hold_ms=1000):
    import serial
    s = serial.Serial(port, 115200, timeout=.1)
    s.dtr = False
    s.rts = False
    buf = bytearray()
    done = threading.Event()
    host_first_ms = []
    first_audio_ts = [None]

    def on_audio(*_args):
        if first_audio_ts[0] is None:
            first_audio_ts[0] = time.monotonic()

    def rd():
        while not done.is_set():
            d = s.read(4096)
            if d:
                buf.extend(d)

    threading.Thread(target=rd, daemon=True).start()
    try:
        await asyncio.sleep(4.0)
        dev = await wi._find_device(device_id, 15)
        if dev is None:
            print('ERROR: BLE device not found (VoiceStick.app quit?)', file=sys.stderr)
            return None
        print('found:', dev.name, flush=True)
        p = wi.WifiProgress()
        async with BleakClient(dev, timeout=20) as c:
            await c.start_notify(wi.STATE_TX_UUID, lambda h, d: p.feed(wi.parse_state_frame(bytes(d)) or {}))
            await c.start_notify(AUDIO_TX_UUID, on_audio)
            await asyncio.sleep(.8)
            for i in range(sessions):
                req = 8000 + i
                first_audio_ts[0] = None
                t0 = time.monotonic()
                await c.write_gatt_char(wi.CONTROL_RX_UUID, json.dumps(
                    {'event': 'remote_button_down', 'button': 'primary', 'request_id': req}).encode(),
                    response=False)
                await asyncio.sleep(hold_ms / 1000.0)
                await c.write_gatt_char(wi.CONTROL_RX_UUID, json.dumps(
                    {'event': 'remote_button_up', 'button': 'primary', 'request_id': req}).encode(),
                    response=False)
                await asyncio.sleep(.8)
                if first_audio_ts[0] is not None:
                    host_first_ms.append(round((first_audio_ts[0] - t0) * 1000.0, 1))
                print('audio session %d/%d done%s' % (i + 1, sessions,
                      ' host_first=%.1fms' % host_first_ms[-1] if host_first_ms else ''), flush=True)
    finally:
        done.set()
        time.sleep(.2)
        s.close()
    return bytes(buf).decode(errors='replace').replace('\r', ''), host_first_ms


def self_test():
    txt = 'I (996) voice_ble: advertising as VS-53A8 mode=fast\n'
    assert parse_boot_adv_ms(txt) == 996
    t = 'latency: init_i2s 1164us\nlatency: init_codec 28444us\nlatency: init_opus 854us\nlatency: first frame enqueued 67418us after pipeline start'
    m = parse_metrics(t)
    assert m['init_i2s_us'] == [1164] and m['init_codec_us'] == [28444]
    assert m['init_opus_us'] == [854] and m['first_frame_enqueued_us'] == [67418]
    assert percentile([1, 2, 3, 4, 5], 50) == 3
    assert summary([10, 20, 30])['p50'] == 20
    print('firmware_latency_bench self-test: ALL PASS')
    return 0


def main():
    ap = argparse.ArgumentParser(description='Measure firmware boot/audio init latency over BLE+serial')
    ap.add_argument('--port', default='/dev/cu.usbmodem11301')
    ap.add_argument('--device-id', default='53A8')
    ap.add_argument('--boot-samples', type=int, default=5)
    ap.add_argument('--sessions', type=int, default=5)
    ap.add_argument('--hold-ms', type=int, default=1000)
    ap.add_argument('--out', default='/tmp/vs_firmware_latency_bench.json')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    boot = collect_boot_samples(a.port, a.boot_samples) if a.boot_samples else []
    got = asyncio.run(collect_audio(a.port, a.device_id, a.sessions, a.hold_ms))
    if got is None:
        return 1
    text, host_first = got
    m = parse_metrics(text)
    report = {
        'created': time.strftime('%Y-%m-%d %H:%M:%S'),
        'device_id': a.device_id,
        'boot_to_adv_ms': summary(boot),
        'boot_samples': boot,
        'audio': {k: summary(v) for k, v in m.items()},
        'audio_samples': m,
        'host_remote_down_to_first_audio_ms': summary(host_first),
        'host_remote_down_to_first_audio_samples': host_first,
    }
    Path(a.out).write_text(json.dumps(report, ensure_ascii=False, indent=2))
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print('saved:', a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
