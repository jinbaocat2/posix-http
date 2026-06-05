from __future__ import annotations

import argparse
import math
import socket
import string
import struct
import sys
import time
from typing import Callable


PayloadFactory = Callable[[argparse.Namespace], bytes]


def build_sender_parser(description: str) -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--host", default="127.0.0.1", help="Gateway host")
    parser.add_argument("--port", type=int, default=16669, help="Gateway TCP port")
    parser.add_argument(
        "--source-ip",
        default="",
        help="Optional local source IP to bind before connecting, for example 127.0.0.1",
    )
    parser.add_argument(
        "--source-port",
        type=int,
        default=0,
        help="Optional local source port to bind before connecting, for example 50011",
    )
    parser.add_argument(
        "--count",
        type=int,
        default=1,
        help="Number of sends when finite count mode is used",
    )
    parser.add_argument(
        "--interval",
        type=float,
        default=5.0,
        help="Seconds between sends when multiple payloads are sent",
    )
    parser.add_argument(
        "--duration-sec",
        type=float,
        default=0.0,
        help="Send repeatedly for this many seconds and then stop",
    )
    parser.add_argument(
        "--single-shot",
        action="store_true",
        help="Send only once and exit",
    )
    parser.add_argument(
        "--infinite",
        action="store_true",
        help="Send indefinitely every --interval seconds; this is the default mode",
    )
    return parser


def compute_send_count(args: argparse.Namespace) -> int:
    if args.single_shot:
        return 1
    if args.duration_sec and args.duration_sec > 0:
        if args.interval <= 0:
            raise ValueError("--interval must be greater than 0 when --duration-sec is used")
        return max(1, int(math.ceil(args.duration_sec / args.interval)))
    if args.infinite:
        return -1
    if args.count <= 0:
        raise ValueError("--count must be greater than 0")
    return -1


def open_connection(host: str, port: int, source_ip: str = "", source_port: int = 0) -> socket.socket:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(5.0)
    try:
        if source_ip or source_port:
            # Manual test senders reconnect from the same local endpoint frequently.
            # On Windows this otherwise tends to fail with WinError 10048 due to TIME_WAIT.
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            # Force immediate connection reset on close to avoid TIME_WAIT state on Windows
            linger_struct = struct.pack('ii', 1, 0)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger_struct)
            sock.bind((source_ip or "0.0.0.0", source_port))
        sock.connect((host, port))
    except OSError:
        sock.close()
        raise
    return sock


def is_printable_text(payload: bytes) -> bool:
    try:
        text = payload.decode("utf-8")
    except UnicodeDecodeError:
        return False
    return all(ch in string.printable or ch in "\r\n\t" for ch in text)


def describe_payload(payload: bytes) -> str:
    lines = [f"payload_hex: {payload.hex(' ').upper()}"]
    if is_printable_text(payload):
        lines.append(f"payload_text: {payload.decode('utf-8').rstrip()}")
    return "\n".join(lines)


def send_payload_sequence(args: argparse.Namespace, payload: bytes, send_count: int) -> None:
    if send_count == -1:
        print("mode: infinite (press Ctrl+C to stop)")
        count = 0
        while True:
            sock = open_connection(args.host, args.port, args.source_ip, args.source_port)
            try:
                sock.sendall(payload)
                sock.shutdown(socket.SHUT_WR)
            finally:
                sock.close()
                # On Windows, add a small delay to ensure the port is fully released
                if args.source_ip or args.source_port:
                    time.sleep(0.2)
            count += 1
            print(f"sent {count}")
            time.sleep(args.interval)
        return

    for index in range(send_count):
        sock = open_connection(args.host, args.port, args.source_ip, args.source_port)
        try:
            sock.sendall(payload)
            sock.shutdown(socket.SHUT_WR)
        finally:
            sock.close()
            # On Windows, add a small delay to ensure the port is fully released
            if args.source_ip or args.source_port:
                time.sleep(0.2)
        print(f"sent {index + 1}/{send_count}")
        if index + 1 < send_count:
            time.sleep(args.interval)


def run_sender(parser: argparse.ArgumentParser, payload_factory: PayloadFactory) -> int:
    args = parser.parse_args()
    payload = payload_factory(args)
    send_count = compute_send_count(args)

    print(f"target: {args.host}:{args.port}")
    if args.source_ip or args.source_port:
        print(f"source: {args.source_ip or '0.0.0.0'}:{args.source_port}")

    if send_count == -1:
        print("mode: infinite")
        print(f"interval_sec: {args.interval}")
        print("send_count: unlimited")
    elif args.single_shot:
        print("mode: single_shot")
        print(f"send_count: {send_count}")
    elif args.duration_sec and args.duration_sec > 0:
        print(f"duration_sec: {args.duration_sec}")
        print(f"send_count: {send_count}")

    print(describe_payload(payload))

    try:
        send_payload_sequence(args, payload, send_count)
    except KeyboardInterrupt:
        print("\nStopped by user")
        return 0
    return 0


if __name__ == "__main__":
    def example_payload_factory(args: argparse.Namespace) -> bytes:
        return b"Hello Gateway\n"

    parser = build_sender_parser("Send TCP payload to gateway")
    sys.exit(run_sender(parser, example_payload_factory))
