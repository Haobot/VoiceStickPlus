#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Bluetooth Wi-Fi provisioning + COS OTA acceptance helper for Stick S3.

Flow (all over VoiceStick BLE GATT, same control_rx/state_tx as the desktop app):
  1. connect (quit Desktop app first — on macOS/Windows it holds the BLE link;
     on macOS gateway mode the system HOGP link can keep the Stick out of
     advertising, so the script also enumerates connected CoreBluetooth peripherals)
  2. STATE_TX notify; send {"event":"wifi_provision","ssid":...,"password":...}
  3. wait for wifi_status.state == "connected" (error -> fail, nonzero exit)
  4. send {"event":"wifi_ota","manifest_url":...}
  5. wait for wifi_ota_status.ota_state == "success" (failed -> fail, nonzero exit)
  6. device reboots; reconnect and compare device_info.firmware_version with manifest

Protocol: Doc/Ref/protocol.md「Wi-Fi Provisioning & COS OTA」.

Usage:
  python3 scripts/e2e_test/wifi_provision_ota.py --self-test   # 无设备/无 bleak 可跑
  python3 scripts/e2e_test/wifi_provision_ota.py --ssid MyWiFi --password secret
  VOICESTICK_WIFI_PASSWORD=secret python3 ... --ssid MyWiFi  # 避免 ps 里出现密码
Add --skip-ota to stop after Wi-Fi connects. Add --device VS-1234 to pick a device.
"""

import argparse
import asyncio
import json
import os
import sys
import time
from typing import Any, Dict, List, Optional, Tuple

SERVICE_UUID = "8f2f0b84-6e6f-4b23-88f7-3a3ceafc5100"
STATE_TX_UUID = "8f2f0b84-6e6f-4b23-88f7-3a3ceafc5102"
CONTROL_RX_UUID = "8f2f0b84-6e6f-4b23-88f7-3a3ceafc5103"
DEFAULT_MANIFEST_URL = "https://dl.davenger.cloud/firmware/latest/manifest.json"


def parse_state_frame(data: bytes) -> Optional[Dict[str, Any]]:
    """4-byte state header (version=1,type=0x10,u16 LE len) + JSON -> dict or None."""
    if len(data) < 4 or data[0] != 1 or data[1] != 0x10:
        return None
    n = int.from_bytes(data[2:4], "little")
    if len(data) < 4 + n:
        return None
    try:
        obj = json.loads(bytes(data[4:4 + n]).decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    return obj if isinstance(obj, dict) else None


def build_control(obj: Dict[str, Any]) -> bytes:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def wifi_provision_payload(ssid: str, password: str) -> bytes:
    return build_control({"event": "wifi_provision", "ssid": ssid, "password": password})


def wifi_ota_payload(manifest_url: str) -> bytes:
    return build_control({"event": "wifi_ota", "manifest_url": manifest_url})


class WifiProgress:
    """Accumulates wifi_status / wifi_ota_status / device_info from state frames."""

    def __init__(self) -> None:
        self.wifi: Optional[Dict[str, Any]] = None
        self.ota: Optional[Dict[str, Any]] = None
        self.firmware_version: Optional[str] = None
        # True between writing wifi_provision and the first post-command state
        # (connecting/disabled/error). A connected snapshot received in that
        # window is the PREVIOUS state (e.g. auto-resume on BLE connect) and must
        # not satisfy the wait -- otherwise we send wifi_ota during reconnect.
        self.provision_armed = False
        self.connected = asyncio.Event()
        self.ota_terminal = asyncio.Event()
        self.device_info = asyncio.Event()

    def feed(self, obj: Dict[str, Any]) -> None:
        event = obj.get("event")
        if event == "wifi_status":
            self.wifi = obj
            state = obj.get("state")
            if self.provision_armed and state in ("connecting", "disabled", "error"):
                self.provision_armed = False
            if state == "connected" and not self.provision_armed:
                self.connected.set()
        elif event == "wifi_ota_status":
            self.ota = obj
            if obj.get("ota_state") in ("success", "failed"):
                self.ota_terminal.set()
        elif event == "device_info":
            v = obj.get("firmware_version")
            if isinstance(v, str):
                self.firmware_version = v
                self.device_info.set()

    def wifi_failed(self) -> Optional[str]:
        if self.wifi and self.wifi.get("state") == "error":
            return str(self.wifi.get("last_error") or "error")
        return None

    def ota_failed(self) -> Optional[str]:
        if self.ota and self.ota.get("ota_state") == "failed":
            return str(self.ota.get("error") or "failed")
        return None


def _one_line(text: str) -> str:
    return text.replace("\n", "\\n")[:600]


def parse_manifest_bytes(raw: bytes) -> Dict[str, Any]:
    m = json.loads(raw.decode("utf-8"))
    if not isinstance(m, dict):
        raise ValueError("manifest is not an object")
    if m.get("hardware") != "stick_s3":
        raise ValueError("manifest hardware != stick_s3")
    if not isinstance(m.get("version"), str) or not m["version"]:
        raise ValueError("manifest version missing")
    u = m.get("ota_url")
    if not isinstance(u, str) or not u.startswith("https://"):
        raise ValueError("manifest ota_url is not https")
    sha = m.get("ota_sha256")
    if not isinstance(sha, str) or len(sha) != 64:
        raise ValueError("manifest ota_sha256 invalid")
    size = m.get("ota_size")
    if not isinstance(size, int) or isinstance(size, bool) or size <= 0:
        raise ValueError("manifest ota_size invalid")
    return m


def fetch_manifest(url: str, timeout: float = 20.0) -> Dict[str, Any]:
    import urllib.request
    req = urllib.request.Request(url, headers={"User-Agent": "VoiceStick-wifi-ota-e2e/1.0"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        raw = resp.read(64 * 1024)
    return parse_manifest_bytes(raw)


def _device_name(device: Any) -> str:
    return getattr(device, "name", None) or ""


async def _find_device(target: str, timeout: float) -> Any:
    """Find by advertisement, or (macOS) among already-connected peripherals.

    In gateway mode macOS keeps a system HOGP (HID) link to the Stick after the
    desktop app / a previous Bleak client exits; the device then stops advertising
    because any link is active. CoreBluetooth can still enumerate it via
    retrieveConnectedPeripheralsWithServices_, so try that first on macOS.
    Alternate connected-lookup + short scans until the timeout: after an OTA reboot
    the HOGP link can come back a few seconds later and marketing stops.
    """
    from bleak import BleakScanner

    def match(dev: Any, adv: Any) -> bool:
        name = _device_name(dev) or ""
        if target:
            return target in name or name.endswith(target)
        try:
            uuids = adv.service_uuids or []
        except Exception:
            uuids = []
        return name.startswith("VS-") or SERVICE_UUID in uuids

    deadline = time.monotonic() + timeout
    while True:
        for dev in _macos_connected_devices():
            name = _device_name(dev)
            if (target and (target in name or name.endswith(target))) or (
                    not target and name.startswith("VS-")):
                return dev
        left = deadline - time.monotonic()
        if left <= 0:
            return None
        dev = await BleakScanner.find_device_by_filter(
            match, timeout=max(0.5, min(3.0, left)))
        if dev is not None:
            return dev
        await asyncio.sleep(0.2)


_macos_central_mgr: Any = None


def _macos_connected_devices() -> List[Any]:
    """macOS only: wrap system-connected CBPeripherals as Bleak BLEDevice objects."""
    global _macos_central_mgr
    if sys.platform != "darwin":
        return []
    try:
        from CoreBluetooth import CBUUID
        from bleak.backends.device import BLEDevice
        from bleak.backends.corebluetooth.CentralManagerDelegate import (
            CentralManagerDelegate,
        )

        # init() needs a running loop; _find_device is called from async code.
        # Reuse one delegate across retries (reboot wait) to avoid piling up
        # CBCentralManagers.
        if _macos_central_mgr is None:
            _macos_central_mgr = CentralManagerDelegate.alloc().init()
        mgr = _macos_central_mgr
        peripherals = mgr.central_manager.retrieveConnectedPeripheralsWithServices_(
            [CBUUID.UUIDWithString_(SERVICE_UUID)])
        devices: List[Any] = []
        for p in peripherals:
            name = p.name() or ""
            # Bleak's CoreBluetooth client reads the (CBPeripheral, delegate) tuple.
            devices.append(BLEDevice(p.identifier().UUIDString(), name,
                                     (p, mgr.central_manager.delegate())))
        return devices
    except Exception as exc:  # CoreBluetooth access denied / old bleak -> scan fallback
        print("WARN: macOS connected-peripheral lookup unavailable: %s" % exc)
        return []


def _reset_macos_central() -> None:
    """Drop the cached CoreBluetooth manager so post-reboot peers are re-enumerated."""
    global _macos_central_mgr
    _macos_central_mgr = None


async def _wait_rebooted(name: str, timeout: float) -> Any:
    """After OTA the device restarts and advertises again under its VS-XXXX name.

    Recreate the macOS connected-peripheral manager each round: the CBPeripheral
    object cached from before the reboot is stale (BleakClient connect fails).
    """
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        _reset_macos_central()
        left = max(1.0, min(5.0, deadline - time.monotonic()))
        dev = await _find_device(name, left)
        if dev is not None:
            return dev
        await asyncio.sleep(0.5)
    return None


async def _subscribe(client: Any, progress: WifiProgress) -> None:
    def on_notify(_handle: Any, data: bytearray) -> None:
        obj = parse_state_frame(bytes(data))
        if obj is None:
            return
        typ = obj.get("event")
        if typ in ("wifi_status", "wifi_ota_status"):
            print("  <-", _one_line(json.dumps(obj, ensure_ascii=False, separators=(",", ":"))))
        progress.feed(obj)

    await client.start_notify(STATE_TX_UUID, on_notify)


async def _wait_event(event: asyncio.Event, timeout: float, done) -> bool:
    """Wait until event is set or done() returns True; False on timeout."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if done():
            return True
        try:
            await asyncio.wait_for(event.wait(), timeout=min(1.0, max(0.05, deadline - time.monotonic())))
        except asyncio.TimeoutError:
            pass
    return bool(done())


async def run_live(args: argparse.Namespace) -> int:
    from bleak import BleakClient  # 延迟 import：--self-test 不需要 bleak

    password = args.password
    if password is None:
        password = os.environ.get("VOICESTICK_WIFI_PASSWORD")
    if password is None:
        if sys.stdin.isatty():
            import getpass
            password = getpass.getpass("Wi-Fi password: ")
        else:
            password = ""

    expected_version = args.expected_version
    if not args.skip_ota and not expected_version:
        try:
            manifest = fetch_manifest(args.manifest_url)
            expected_version = manifest["version"]
            print("manifest:", manifest["version"], manifest["ota_size"], "bytes",
                  manifest["ota_url"])
        except Exception as exc:
            print("WARN: cannot fetch manifest in this host (%s); skipping version check" % exc)

    print("scanning for Stick S3 ...")
    device = await _find_device(args.device, args.scan_timeout)
    if device is None:
        print("ERROR: no Stick S3 found. Is it awake/advertising? Is the desktop app holding the link?",
              file=sys.stderr)
        return 1
    name = _device_name(device)
    print("found:", name, getattr(device, "address", ""))

    progress = WifiProgress()
    try:
        async with BleakClient(device, timeout=20.0) as client:
            await _subscribe(client, progress)
            # subscribe 完成后可能错过了突发；主动要一份当前快照（幂等）。
            await client.write_gatt_char(CONTROL_RX_UUID,
                                         build_control({"event": "wifi_status_request"}),
                                         response=False)
            print("-> wifi_provision ssid=%s password=<redacted>" % args.ssid)
            progress.connected.clear()
            progress.provision_armed = True
            await client.write_gatt_char(CONTROL_RX_UUID,
                                         wifi_provision_payload(args.ssid, password),
                                         response=False)
            deadline_sec = args.provision_timeout
            ok = await _wait_event(progress.connected, deadline_sec,
                                   lambda: progress.connected.is_set() or progress.wifi_failed() is not None)
            if not ok:
                last = json.dumps(progress.wifi, ensure_ascii=False) if progress.wifi else "no wifi_status"
                print("ERROR: Wi-Fi did not connect within %.0fs: %s" % (deadline_sec, last),
                      file=sys.stderr)
                return 2
            if progress.wifi_failed() is not None:
                print("ERROR: Wi-Fi provisioning failed: %s" % progress.wifi_failed(),
                      file=sys.stderr)
                return 2
            print("Wi-Fi connected:", progress.wifi.get("ip"), "ssid:", progress.wifi.get("ssid"))
            if args.skip_ota:
                return 0

            print("-> wifi_ota manifest_url=%s" % args.manifest_url)
            await client.write_gatt_char(CONTROL_RX_UUID,
                                         wifi_ota_payload(args.manifest_url),
                                         response=False)
            ok = await _wait_event(progress.ota_terminal, args.ota_timeout,
                                   lambda: progress.ota_terminal.is_set())
            if not ok:
                last = json.dumps(progress.ota, ensure_ascii=False) if progress.ota else "no wifi_ota_status"
                print("ERROR: Wi-Fi OTA did not finish within %.0fs: %s" % (args.ota_timeout, last),
                      file=sys.stderr)
                return 3
            if progress.ota_failed() is not None:
                print("ERROR: Wi-Fi OTA failed: %s" % progress.ota_failed(), file=sys.stderr)
                return 3
            print("Wi-Fi OTA success: target version", progress.ota.get("version"))
            if progress.ota.get("version") and expected_version and \
                    progress.ota.get("version") != expected_version:
                print("ERROR: OTA success version mismatch: %s != %s" % (
                      progress.ota.get("version"), expected_version), file=sys.stderr)
                return 4
    except Exception as exc:
        print("ERROR: BLE session failed: %s: %s" % (type(exc).__name__, exc), file=sys.stderr)
        return 1

    # 等设备重启重新广播，确认真的跑在新版本。
    print("waiting for device reboot ...")
    await asyncio.sleep(args.reboot_delay)
    progress2 = WifiProgress()
    reboot_deadline = time.monotonic() + args.reboot_timeout
    last_reboot_error: Optional[str] = None
    while time.monotonic() < reboot_deadline and not progress2.firmware_version:
        dev2 = await _wait_rebooted(name, max(1.0, reboot_deadline - time.monotonic()))
        if dev2 is None:
            last_reboot_error = "device did not advertise again after reboot"
            break
        progress2 = WifiProgress()
        try:
            async with BleakClient(dev2, timeout=20.0) as client2:
                await _subscribe(client2, progress2)
                await _wait_event(progress2.device_info, 10.0,
                                  lambda: progress2.device_info.is_set())
            if not progress2.firmware_version:
                last_reboot_error = "no device_info after reboot"
        except Exception as exc:
            last_reboot_error = "reconnect after reboot failed: %s: %s" % (
                type(exc).__name__, exc)
        if not progress2.firmware_version:
            await asyncio.sleep(1.0)
    if not progress2.firmware_version:
        print("ERROR: %s" % (last_reboot_error or "no device_info after reboot"),
              file=sys.stderr)
        return 4
    print("device_info after reboot: firmware_version=%s" % progress2.firmware_version)
    if expected_version and progress2.firmware_version != expected_version:
        print("ERROR: running version %s != expected %s" % (
              progress2.firmware_version, expected_version), file=sys.stderr)
        return 4
    print("ACCEPTED: Wi-Fi provisioning + COS OTA + reboot on new version (%s)" %
          progress2.firmware_version)
    return 0


def self_test() -> int:
    # 1) frame parser
    payload = b'{"event":"wifi_status","state":"connected","ssid":"x"}'
    frame = bytes([1, 0x10, len(payload) & 0xFF, len(payload) >> 8]) + payload
    assert parse_state_frame(frame)["state"] == "connected"
    assert parse_state_frame(frame[:3]) is None
    assert parse_state_frame(bytes([1, 0x10, 0xFF, 0]) + payload) is None
    assert parse_state_frame(bytes([1, 0x11, 0, 0])) is None
    assert parse_state_frame(b"\x01\x10\x04\x00not-json") is None

    # 2) builders: valid compact JSON, password never logged by our own logger (not applicable).
    o = json.loads(wifi_provision_payload('My "WiFi"', "p@ss").decode())
    assert o == {"event": "wifi_provision", "ssid": 'My "WiFi"', "password": "p@ss"}
    assert json.loads(wifi_ota_payload(DEFAULT_MANIFEST_URL).decode()) == {
        "event": "wifi_ota", "manifest_url": DEFAULT_MANIFEST_URL}

    # 3) progress state machine
    p = WifiProgress()
    assert p.wifi_failed() is None and p.ota_failed() is None
    p.feed({"event": "wifi_status", "state": "connecting", "ssid": "x"})
    assert not p.connected.is_set() and p.wifi_failed() is None
    p.feed({"event": "wifi_status", "state": "error", "last_error": "auth_failed"})
    assert p.wifi_failed() == "auth_failed"
    p.feed({"event": "wifi_status", "state": "connected", "ip": "192.168.1.2"})
    assert p.connected.is_set() and p.wifi_failed() is None
    p.feed({"event": "wifi_ota_status", "ota_state": "downloading", "pct": 10})
    assert not p.ota_terminal.is_set()
    p.feed({"event": "wifi_ota_status", "ota_state": "failed", "error": "ota_sha256_mismatch"})
    assert p.ota_terminal.is_set() and p.ota_failed() == "ota_sha256_mismatch"
    p2 = WifiProgress()
    p2.feed({"event": "wifi_ota_status", "ota_state": "success", "version": "2.6.1"})
    assert p2.ota_terminal.is_set() and p2.ota_failed() is None
    p2.feed({"event": "device_info", "firmware_version": "2.6.1"})
    assert p2.firmware_version == "2.6.1" and p2.device_info.is_set()

    # 4) manifest validation (same rules as firmware policy)
    good = {"hardware": "stick_s3", "version": "2.6.1", "ota_url": "https://e.com/x.bin",
            "ota_sha256": "0" * 64, "ota_size": 123}
    assert parse_manifest_bytes(json.dumps(good).encode())["version"] == "2.6.1"
    for k, v in [("hardware", "stick_s4"), ("ota_url", "http://e.com/x"),
                 ("ota_sha256", "abc"), ("ota_size", 0), ("version", "")]:
        bad = dict(good); bad[k] = v
        try:
            parse_manifest_bytes(json.dumps(bad).encode())
        except ValueError:
            pass
        else:
            raise AssertionError("bad manifest accepted: %s=%r" % (k, v))
    print("wifi_provision_ota self-test: ALL PASS")
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--self-test", action="store_true", help="offline logic self-test (no bleak/device)")
    ap.add_argument("--ssid", help="target Wi-Fi SSID (1..32 bytes)")
    ap.add_argument("--password", default=None,
                    help="Wi-Fi password (0..63 bytes); prefer VOICESTICK_WIFI_PASSWORD env or prompt")
    ap.add_argument("--manifest-url", default=DEFAULT_MANIFEST_URL)
    ap.add_argument("--device", default="", help="name substring, e.g. VS-1234")
    ap.add_argument("--skip-ota", action="store_true", help="only provision Wi-Fi and verify connected")
    ap.add_argument("--expected-version", default=None,
                    help="expected firmware_version after reboot (default: fetched from manifest)")
    ap.add_argument("--scan-timeout", type=float, default=15.0)
    ap.add_argument("--provision-timeout", type=float, default=45.0)
    ap.add_argument("--ota-timeout", type=float, default=600.0,
                    help="seconds (image download can take minutes on a weak 2.4GHz link)")
    ap.add_argument("--reboot-delay", type=float, default=2.5)
    ap.add_argument("--reboot-timeout", type=float, default=60.0)
    return ap


def main(argv: Optional[List[str]] = None) -> int:
    ap = build_arg_parser()
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.ssid:
        ap.error("--ssid is required (or use --self-test)")
    return asyncio.run(run_live(args))


if __name__ == "__main__":
    sys.exit(main())
