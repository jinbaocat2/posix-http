#!/usr/bin/env python3
from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in {None, ""}:
    sys.path.append(str(Path(__file__).resolve().parents[1]))

from device_senders.common import build_sender_parser, run_sender
from device_senders.payloads import JX_D10_DEFAULT_BODY, build_jx_d10_frame, parse_hex_payload


def build_payload(args: argparse.Namespace) -> bytes:
    if args.payload_hex:
        return parse_hex_payload(args.payload_hex)
    return build_jx_d10_frame(
        (
            args.device_code,
            args.function_code,
            args.data1,
            args.data2,
            args.data3,
            args.data4,
            args.data5,
            args.data6,
        )
    )


def main() -> int:
    parser = build_sender_parser("Send JX-D10 test payloads to the gateway TCP server.")
    parser.add_argument(
        "--payload-hex",
        default="",
        help="Optional full 10-byte hex payload; overrides the frame-body options below",
    )
    parser.add_argument("--device-code", type=int, default=JX_D10_DEFAULT_BODY[0])
    parser.add_argument("--function-code", type=int, default=JX_D10_DEFAULT_BODY[1])
    parser.add_argument("--data1", type=int, default=JX_D10_DEFAULT_BODY[2])
    parser.add_argument("--data2", type=int, default=JX_D10_DEFAULT_BODY[3])
    parser.add_argument("--data3", type=int, default=JX_D10_DEFAULT_BODY[4])
    parser.add_argument("--data4", type=int, default=JX_D10_DEFAULT_BODY[5])
    parser.add_argument("--data5", type=int, default=JX_D10_DEFAULT_BODY[6])
    parser.add_argument("--data6", type=int, default=JX_D10_DEFAULT_BODY[7])
    return run_sender(parser, build_payload)


if __name__ == "__main__":
    raise SystemExit(main())
