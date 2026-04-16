"""Provision Node A's Wi-Fi credentials over BLE from the Mac (CoreBluetooth via bleak).

Mirrors the GATT layout in node_a/main/net/ble_prov.hpp.
"""

from __future__ import annotations

import asyncio
import ipaddress
from dataclasses import dataclass

from .protocol import LinkState

_BASE = "a9e9{:04x}-1f3c-4b5e-9d2a-54422d50524f"
SERVICE_UUID = _BASE.format(0x0000)
SSID_UUID = _BASE.format(0x0001)
PASS_UUID = _BASE.format(0x0002)
CTRL_UUID = _BASE.format(0x0003)
STATUS_UUID = _BASE.format(0x0004)
INFO_UUID = _BASE.format(0x0005)

CTRL_APPLY = 0x01
CTRL_FORGET = 0x02

PROV_STATES = {0: "waiting_creds", 1: "applying", 2: "connecting", 3: "connected", 4: "failed"}

# 802.11 reason codes after which retrying with the same credentials is pointless.
FATAL_REASONS = {
    15: "4-way handshake timeout (wrong password?)",
    201: "no AP found (wrong SSID or 5 GHz-only network?)",
    202: "authentication failed (wrong password?)",
    204: "handshake timeout (wrong password?)",
}


@dataclass
class ProvStatus:
    prov_state: str
    link_state: str
    reason: int
    rssi: int
    ip: str

    @classmethod
    def decode(cls, b: bytes) -> "ProvStatus":
        if len(b) != 8:
            raise ValueError(f"status must be 8 bytes, got {len(b)}")
        rssi = b[3] - 256 if b[3] > 127 else b[3]
        try:
            link = LinkState(b[1]).name
        except ValueError:
            link = str(b[1])
        return cls(PROV_STATES.get(b[0], str(b[0])), link, b[2], rssi, str(ipaddress.IPv4Address(bytes(b[4:8]))))


def _require_bleak():
    try:
        import bleak  # noqa: F401
    except ImportError as e:  # pragma: no cover - depends on optional extra
        raise SystemExit("BLE support needs the optional extra: pip install 'tbhost[ble]'") from e


async def scan(timeout: float = 5.0) -> list[tuple[str, str, int]]:
    """Return [(name, address, rssi)] of nodes advertising the provisioning service."""
    _require_bleak()
    from bleak import BleakScanner

    found = await BleakScanner.discover(timeout=timeout, service_uuids=[SERVICE_UUID], return_adv=True)
    return sorted(((adv.local_name or dev.name or "?", dev.address, adv.rssi) for dev, adv in found.values()),
                  key=lambda t: -t[2])


async def provision(ssid: str, password: str, address: str | None = None, timeout: float = 30.0,
                    log=print) -> ProvStatus:
    """Write credentials, APPLY, and wait for the node to report connected/failed."""
    _require_bleak()
    from bleak import BleakClient

    if not 1 <= len(ssid.encode()) <= 32 or len(password.encode()) > 64:
        raise ValueError("SSID must be 1..32 bytes and password at most 64 bytes")

    if address is None:
        nodes = await scan()
        if not nodes:
            raise RuntimeError("no node advertising the TB provisioning service (is it in PROVISIONING state?)")
        name, address, rssi = nodes[0]
        log(f"using {name} [{address}] rssi {rssi} dBm")

    done = asyncio.Event()
    last: list[ProvStatus] = []

    def on_status(_, data: bytearray) -> None:
        st = ProvStatus.decode(bytes(data))
        last.append(st)
        log(f"  status: {st.prov_state:<13} link={st.link_state:<15} reason={st.reason} ip={st.ip}")
        if st.prov_state == "connected":
            done.set()
        elif st.prov_state == "failed" and st.reason in FATAL_REASONS:
            log(f"  -> {FATAL_REASONS[st.reason]}")
            done.set()

    async with BleakClient(address, timeout=15.0) as client:
        info = (await client.read_gatt_char(INFO_UUID)).decode(errors="replace")
        log(f"connected: {info}")
        await client.start_notify(STATUS_UUID, on_status)
        await client.write_gatt_char(SSID_UUID, ssid.encode(), response=True)
        await client.write_gatt_char(PASS_UUID, password.encode(), response=True)
        await client.write_gatt_char(CTRL_UUID, bytes([CTRL_APPLY]), response=True)
        log("credentials sent, waiting for the node to join Wi-Fi ...")
        try:
            await asyncio.wait_for(done.wait(), timeout)
        except asyncio.TimeoutError:
            log("timed out waiting for a final status")
        try:
            await client.stop_notify(STATUS_UUID)
        except Exception:  # node may already have dropped the link (it reboots after success)
            pass
    if not last:
        raise RuntimeError("no status received")
    return last[-1]


async def forget(address: str) -> None:
    _require_bleak()
    from bleak import BleakClient

    async with BleakClient(address, timeout=15.0) as client:
        await client.write_gatt_char(CTRL_UUID, bytes([CTRL_FORGET]), response=True)
