from __future__ import annotations

DEVICE_TEST_RANGE = "220-299"

DEVICE_ORDER = [
    "hardness",
    "torque",
    "scale",
    "roughness",
    "moisture",
    "transmittance",
    "jx_d10",
]

DEVICE_CASES = {
    "hardness": {
        "key": "hardness",
        "device_code": 220,
        "device_id": "HT-AUTO-240",
        "device_type": "HardnessTester",
        "protocol_name": "json_measure",
        "suggested_source_port": 50011,
        "expected_latest_data_keys": ["MAX", "MIN", "result", "AVG", "R"],
    },
    "torque": {
        "key": "torque",
        "device_code": 221,
        "device_id": "TQ-AUTO-241",
        "device_type": "TorqueTester",
        "protocol_name": "json_measure",
        "suggested_source_port": 50012,
        "expected_latest_data_keys": ["SMD", "result"],
    },
    "scale": {
        "key": "scale",
        "device_code": 222,
        "device_id": "SC-AUTO-242",
        "device_type": "ElectronicScale",
        "protocol_name": "json_measure",
        "suggested_source_port": 50013,
        "expected_latest_data_keys": ["result"],
    },
    "roughness": {
        "key": "roughness",
        "device_code": 223,
        "device_id": "RF-AUTO-243",
        "device_type": "RoughnessTester",
        "protocol_name": "json_measure",
        "suggested_source_port": 50014,
        "expected_latest_data_keys": ["lambda_c", "lambda_s"],
    },
    "moisture": {
        "key": "moisture",
        "device_code": 224,
        "device_id": "MS-AUTO-224",
        "device_type": "MoistureMeter",
        "protocol_name": "json_measure",
        "suggested_source_port": 50015,
        "expected_latest_data_keys": ["result"],
    },
    "transmittance": {
        "key": "transmittance",
        "device_code": 225,
        "device_id": "TM-AUTO-225",
        "device_type": "TransmittanceMeter",
        "protocol_name": "json_measure",
        "suggested_source_port": 50016,
        "expected_latest_data_keys": ["result"],
    },
    "jx_d10": {
        "key": "jx_d10",
        "device_code": 226,
        "device_id": "JX-AUTO-226",
        "device_type": "JX-D10",
        "protocol_name": "10byte_crc",
        "suggested_source_port": 50017,
        "expected_latest_data_keys": ["data1", "data2", "data3", "data4", "data5", "data6"],
    },
}


def iter_device_cases() -> list[dict]:
    return [DEVICE_CASES[key] for key in DEVICE_ORDER]
