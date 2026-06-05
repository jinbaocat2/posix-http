#!/usr/bin/env python3
from __future__ import annotations

import sys
from pathlib import Path

if __package__ in {None, ""}:
    sys.path.append(str(Path(__file__).resolve().parents[1]))

from device_senders.common import build_sender_parser, run_sender
from device_senders.payloads import build_json_payload_bytes


def main() -> int:
    parser = build_sender_parser("Send TransmittanceMeter test payloads to the gateway TCP server.")
    return run_sender(parser, lambda _args: build_json_payload_bytes("transmittance"))


if __name__ == "__main__":
    raise SystemExit(main())
