from __future__ import annotations

import json
from typing import Iterable


JSON_DEVICE_PAYLOADS = {
    "hardness": {
        "data1": 111,
        "data2": 122,
        "data3": 133,
        "data4": 144,
        "data5": 155,
    },
    "torque": {
        "data1": 211,
        "data2": 222,
        "data3": None,
        "data4": None,
        "data5": None,
    },
    "scale": {
        "data1": "+90.87  GS",
        "data2": None,
        "data3": None,
        "data4": None,
        "data5": None,
    },
    "roughness": {
        "data1": 411,
        "data2": 422,
        "data3": None,
        "data4": None,
        "data5": None,
    },
    "moisture": {
        "data1": 511,
        "data2": None,
        "data3": None,
        "data4": None,
        "data5": None,
    },
    "transmittance": {
        "data1": 611,
        "data2": None,
        "data3": None,
        "data4": None,
        "data5": None,
    },
}

JX_D10_DEFAULT_BODY = (1, 3, 11, 22, 33, 44, 55, 66)


def crc16_modbus(payload: bytes) -> int:
    crc = 0xFFFF
    for value in payload:
        crc ^= value
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def build_json_payload_bytes(device_key: str) -> bytes:
    if device_key not in JSON_DEVICE_PAYLOADS:
        raise ValueError(f"unknown JSON device key: {device_key}")
    payload_text = json.dumps(
        JSON_DEVICE_PAYLOADS[device_key],
        ensure_ascii=False,
        separators=(",", ":"),
    )
    return (payload_text + "\n").encode("utf-8")


def build_jx_d10_frame(body: Iterable[int] = JX_D10_DEFAULT_BODY) -> bytes:
    values = list(body)
    if len(values) != 8:
        raise ValueError("JX-D10 frame body must contain exactly 8 bytes")
    for value in values:
        if value < 0 or value > 255:
            raise ValueError("JX-D10 frame bytes must be between 0 and 255")
    body_bytes = bytes(values)
    crc = crc16_modbus(body_bytes)
    return body_bytes + bytes((crc & 0xFF, (crc >> 8) & 0xFF))


def parse_hex_payload(value: str) -> bytes:
    compact = value.replace(" ", "").replace("-", "")
    if compact.startswith("0x"):
        compact = compact[2:]
    if len(compact) % 2 != 0:
        raise ValueError("hex payload must contain an even number of characters")
    return bytes.fromhex(compact)
