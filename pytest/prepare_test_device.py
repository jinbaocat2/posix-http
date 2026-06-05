#!/usr/bin/env python3
from __future__ import annotations

import argparse
import sqlite3
from datetime import datetime, timezone
from pathlib import Path
import sys

THIS_FILE = Path(__file__).resolve()
if str(THIS_FILE.parent) not in sys.path:
    sys.path.append(str(THIS_FILE.parent))

from device_senders.device_catalog import DEVICE_CASES, DEVICE_ORDER, DEVICE_TEST_RANGE


REPO_ROOT = THIS_FILE.parents[1]
DEFAULT_DB_PATH = REPO_ROOT / "bin" / "gateway.db"


def utc_now_text() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Upsert one manual test device into bin/gateway.db."
    )
    parser.add_argument(
        "--device",
        required=True,
        choices=DEVICE_ORDER,
        help=f"Device preset key. Recommended test deviceCode range: {DEVICE_TEST_RANGE}.",
    )
    parser.add_argument(
        "--bind-ip",
        required=True,
        help="bindIp value to write into device_metadata, for example 127.0.0.1 or 127.0.0.1:50011",
    )
    parser.add_argument(
        "--db-path",
        default=str(DEFAULT_DB_PATH),
        help="SQLite path, defaults to ./bin/gateway.db",
    )
    parser.add_argument(
        "--disable-loopback-conflicts",
        action="store_true",
        help="Disable existing 127.0.0.1 or 127.0.0.1:* device_metadata rows before upsert",
    )
    parser.add_argument(
        "--enabled",
        type=int,
        default=1,
        choices=(0, 1),
        help="Write enabled flag, default is 1",
    )
    return parser


def disable_loopback_conflicts(conn: sqlite3.Connection, updated_at: str) -> int:
    cursor = conn.execute(
        """
        UPDATE device_metadata
        SET enabled = 0, updated_at = ?
        WHERE bindIp = '127.0.0.1' OR bindIp LIKE '127.0.0.1:%';
        """,
        (updated_at,),
    )
    return int(cursor.rowcount or 0)


def upsert_device(conn: sqlite3.Connection, case: dict, bind_ip: str, enabled: int, updated_at: str) -> None:
    conn.execute(
        """
        INSERT INTO device_metadata(
            deviceCode, deviceId, deviceType, bindIp,
            inspectionNo, snCode, enabled, last_sn, last_seen_at, updated_at
        ) VALUES(?, ?, ?, ?, '', '', ?, 0, '', ?)
        ON CONFLICT(deviceCode) DO UPDATE SET
            deviceId = excluded.deviceId,
            deviceType = excluded.deviceType,
            bindIp = excluded.bindIp,
            enabled = excluded.enabled,
            updated_at = excluded.updated_at;
        """,
        (
            case["device_code"],
            case["device_id"],
            case["device_type"],
            bind_ip,
            enabled,
            updated_at,
        ),
    )


def main() -> int:
    args = build_parser().parse_args()
    case = DEVICE_CASES[args.device]
    db_path = Path(args.db_path).resolve()
    updated_at = utc_now_text()

    if not db_path.exists():
        raise SystemExit(f"Database file does not exist: {db_path}")

    try:
        with sqlite3.connect(db_path, timeout=5.0) as conn:
            conn.execute("PRAGMA busy_timeout = 5000;")
            disabled_count = 0
            if args.disable_loopback_conflicts:
                disabled_count = disable_loopback_conflicts(conn, updated_at)
            upsert_device(conn, case, args.bind_ip, args.enabled, updated_at)
            conn.commit()
    except sqlite3.OperationalError as exc:
        raise SystemExit(
            "Failed to update device_metadata. "
            "If the backend is running and the DB is locked or readonly, stop it first and retry. "
            f"Details: {exc}"
        ) from exc

    print(f"db_path: {db_path}")
    print(f"device: {args.device}")
    print(f"deviceCode: {case['device_code']}")
    print(f"deviceId: {case['device_id']}")
    print(f"deviceType: {case['device_type']}")
    print(f"bindIp: {args.bind_ip}")
    print(f"enabled: {args.enabled}")
    if args.disable_loopback_conflicts:
        print(f"disabled_loopback_rows: {disabled_count}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
