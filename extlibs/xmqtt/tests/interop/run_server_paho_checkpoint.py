#!/usr/bin/env python3
"""Exercise durable MQTT 5 and 3.1.1 QoS 2 sessions with the independent Paho C library."""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import platform
import subprocess

from run_server_checkpoint import broker, session_keys, session_records


SUBSCRIBER = b"paho-checkpoint-subscriber"
TRANSPORTS = {"tcp": ("tcp", ""), "ws": ("ws", "/mqtt"),
              "tls": ("ssl", ""), "wss": ("wss", "/mqtt")}
SECURE = {"tls", "wss"}


def broker_prefix(transport, credentials):
    if transport in SECURE:
        return "--" + transport, str(credentials / "certificate.der"), str(credentials / "key.der")
    return ("--ws",) if transport == "ws" else ()


def probe(peer, scenario, address, transport, present=0, deliveries=0, *, credentials, version):
    secure = transport in SECURE
    scheme, path = TRANSPORTS[transport]
    host = "localhost" if secure and scenario != "reject-host" else address[0]
    command = [str(peer)]
    if version == "3.1.1":
        command.append("--mqtt311")
    command.extend((scenario, f"{scheme}://{host}:{address[1]}{path}"))
    if secure:
        authority = "wrong-ca.pem" if scenario == "reject-ca" else "ca.pem"
        command.append(str(credentials / authority))
    result = subprocess.run(command, text=True, capture_output=True, timeout=25)
    negative = scenario.startswith("reject-")
    expected = scenario if negative else f"{scenario} session_present={present} deliveries={deliveries}"
    if result.returncode or result.stdout.strip() != expected:
        raise RuntimeError(f"MQTT {version} {transport} {scenario} failed: {result.stderr.strip()} {result.stdout.strip()}")
    return {"scenario": scenario, "transport": transport, "session_present": None if negative else present,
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


def exercise(program, peer, out, before, after, credentials, version):
    out.mkdir()
    image = out / "checkpoint.bin"
    rows, images = [], []
    with broker(program, "capture", image, prefix=broker_prefix(before, credentials)) as address:
        rows.append(probe(peer, "seed", address, before, 0, credentials=credentials, version=version))
    images.append(inspect(image, "seeded", 0))
    with broker(program, "restore-online", image, prefix=broker_prefix(before, credentials), crash=True) as address:
        rows.append(probe(peer, "publish", address, before, 0, credentials=credentials, version=version))
    images.append(inspect(image, "queued", 2))
    with broker(program, "restore-online", image, prefix=broker_prefix(after, credentials), crash=True) as address:
        if after in SECURE:
            queued = image.read_bytes()
            for scenario in ("reject-ca", "reject-host"):
                rows.append(probe(peer, scenario, address, after, credentials=credentials, version=version))
                assert image.read_bytes() == queued, "a refused TLS peer changed the saved session"
        rows.append(probe(peer, "drain", address, after, 1, 2, credentials=credentials, version=version))
    images.append(inspect(image, "drained", 0))
    with broker(program, "restore-online", image, prefix=broker_prefix(before, credentials), crash=True) as address:
        rows.append(probe(peer, "empty", address, before, 1, credentials=credentials, version=version))
    images.append(inspect(image, "verified", 0))
    assert len({state["session_key"] for state in images}) == 1
    return {"before": before, "after": after, "probes": rows, "images": images}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("broker", type=Path, help="xmqtt server checkpoint example executable")
    parser.add_argument("peer", type=Path, help="paho_checkpoint_probe executable")
    parser.add_argument("output", type=Path, help="new evidence directory")
    parser.add_argument("--tls-directory", type=Path, help="TLS identity and only the intended CA and an unrelated CA")
    parser.add_argument("--mqtt-version", choices=("5", "3.1.1"), default="5")
    args = parser.parse_args()
    credentials = args.tls_directory
    paths = [("tcp", "tcp"), ("tcp", "ws"), ("ws", "tcp")]
    if credentials is not None:
        credentials = credentials.resolve(strict=True)
        for filename in ("ca.pem", "wrong-ca.pem", "certificate.der", "key.der"):
            if not (credentials / filename).is_file():
                parser.error(f"missing TLS test file {filename}")
        paths.extend((("tls", "tls"), ("tcp", "tls"), ("tls", "wss"), ("wss", "tls")))
    program, peer = args.broker.resolve(strict=True), args.peer.resolve(strict=True)
    out = args.output.resolve()
    out.mkdir()
    report = {"platform": platform.platform(), "mqtt_version": args.mqtt_version,
              "broker_sha256": sha256(program.read_bytes()).hexdigest(),
              "client_sha256": sha256(peer.read_bytes()).hexdigest(),
              "cases": []}
    for before, after in paths:
        label = f"{before}-to-{after}"
        report["cases"].append(exercise(program, peer, out / label, before, after, credentials, args.mqtt_version))
        print(f"{label} verified", flush=True)
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
