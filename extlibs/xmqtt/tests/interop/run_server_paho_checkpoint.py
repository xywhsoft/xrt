#!/usr/bin/env python3
"""Exercise durable MQTT 5 QoS 2 sessions with the independent Paho C library."""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import platform
import subprocess

from run_server_checkpoint import broker, session_keys, session_records


SUBSCRIBER = b"paho-checkpoint-subscriber"
TRANSPORTS = {"tcp": (), "ws": ("--ws",)}


def probe(peer, scenario, address, transport, present, deliveries=0):
    scheme, path = ("tcp", "") if transport == "tcp" else ("ws", "/mqtt")
    url = f"{scheme}://{address[0]}:{address[1]}{path}"
    result = subprocess.run([str(peer), scenario, url], text=True, capture_output=True, timeout=25)
    expected = f"{scenario} session_present={present} deliveries={deliveries}"
    if result.returncode or result.stdout.strip() != expected:
        raise RuntimeError(f"{transport} {scenario} failed: {result.stderr.strip()} {result.stdout.strip()}")
    return {"scenario": scenario, "transport": transport, "session_present": present,
            "deliveries": deliveries, "stdout": result.stdout}


def inspect(image, phase, expected_deliveries):
    data = image.read_bytes()
    keys = session_keys(image)
    assert set(keys) == {SUBSCRIBER}
    counts = Counter(data[at] for at, _, _ in session_records(data))
    assert counts[4] + counts[5] == expected_deliveries, (phase, counts)
    image.with_name(f"{phase}.bin").write_bytes(data)
    return {"phase": phase, "session_key": keys[SUBSCRIBER].hex(),
            "sha256": sha256(data).hexdigest(), "records": dict(counts)}


def exercise(program, peer, out, before, after):
    out.mkdir()
    image = out / "checkpoint.bin"
    rows, images = [], []
    with broker(program, "capture", image, prefix=TRANSPORTS[before]) as address:
        rows.append(probe(peer, "seed", address, before, 0))
    images.append(inspect(image, "seeded", 0))
    with broker(program, "restore-online", image, prefix=TRANSPORTS[before], crash=True) as address:
        rows.append(probe(peer, "publish", address, before, 0))
    images.append(inspect(image, "queued", 2))
    with broker(program, "restore-online", image, prefix=TRANSPORTS[after], crash=True) as address:
        rows.append(probe(peer, "drain", address, after, 1, 2))
    images.append(inspect(image, "drained", 0))
    with broker(program, "restore-online", image, prefix=TRANSPORTS[before], crash=True) as address:
        rows.append(probe(peer, "empty", address, before, 1))
    images.append(inspect(image, "verified", 0))
    assert len({state["session_key"] for state in images}) == 1
    return {"before": before, "after": after, "probes": rows, "images": images}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("broker", type=Path, help="xmqtt server checkpoint example executable")
    parser.add_argument("peer", type=Path, help="paho_checkpoint_probe executable")
    parser.add_argument("output", type=Path, help="new evidence directory")
    args = parser.parse_args()
    program, peer = args.broker.resolve(strict=True), args.peer.resolve(strict=True)
    out = args.output.resolve()
    out.mkdir()
    report = {"platform": platform.platform(),
              "broker_sha256": sha256(program.read_bytes()).hexdigest(),
              "client_sha256": sha256(peer.read_bytes()).hexdigest(),
              "cases": []}
    for before, after in (("tcp", "tcp"), ("tcp", "ws"), ("ws", "tcp")):
        label = f"{before}-to-{after}"
        report["cases"].append(exercise(program, peer, out / label, before, after))
        print(f"{label} verified", flush=True)
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
