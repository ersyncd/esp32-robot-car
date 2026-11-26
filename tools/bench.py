#!/usr/bin/env python3
"""Measure the two paths a command can take to the rover.

HTTP: request latency from the host to /api/cmd (LAN path, what the embedded UI uses).
MQTT: publish echo/cmd and wait for the matching echo/state update (broker path).

Needs the MQTT password; pass it with --password or ECHO_MQTT_PASSWORD.
"""

from __future__ import annotations

import argparse
import json
import os
import statistics
import sys
import time
import urllib.error
import urllib.request

BROKER = "z16bf613.ala.asia-southeast1.emqxsl.com"
CA_FILE = "emqxsl-ca.crt"
CMD = "echo/cmd"
STATE = "echo/state"


def percentile(values: list[float], pct: float) -> float:
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(pct / 100 * len(ordered)))]


def summarize(label: str, samples: list[float]) -> None:
    if not samples:
        print(f"{label}: no samples")
        return
    print(
        f"{label}: n={len(samples)} min={min(samples):.1f} p50={percentile(samples, 50):.1f} "
        f"p95={percentile(samples, 95):.1f} max={max(samples):.1f} ms"
    )


def bench_http(host: str, count: int) -> list[float]:
    url = f"http://{host}/api/cmd"
    body = json.dumps({"move": "stop", "speed": 60}).encode()
    samples: list[float] = []
    for _ in range(count):
        request = urllib.request.Request(url, data=body, headers={"content-type": "application/json"})
        started = time.perf_counter()
        try:
            with urllib.request.urlopen(request, timeout=3) as response:
                json.loads(response.read())
        except (urllib.error.URLError, TimeoutError) as error:
            print(f"http: {error}")
            break
        samples.append((time.perf_counter() - started) * 1000)
    return samples


def status(host: str) -> dict | None:
    try:
        with urllib.request.urlopen(f"http://{host}/api/status", timeout=3) as response:
            return json.loads(response.read())
    except (urllib.error.URLError, TimeoutError) as error:
        print(f"http: {error}")
        return None


def mqtt_client(password: str, client_id: str):
    import paho.mqtt.client as mqtt

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id)
    client.tls_set(ca_certs=CA_FILE)
    client.username_pw_set("echo-team", password)
    try:
        client.connect(BROKER, 8883, 30)
    except OSError as error:
        print(f"mqtt: cannot connect ({error})")
        return None
    client.loop_start()
    return client


def bench_broker(password: str, count: int, timeout: float) -> list[float]:
    """Broker-only round trip: publish and receive the same message (internet path)."""
    received: list[float] = []
    pending: list[float] = []

    def on_message(_client, _userdata, _message) -> None:
        if pending:
            received.append((time.perf_counter() - pending.pop(0)) * 1000)

    client = mqtt_client(password, "echo-bench-loop")
    if client is None:
        return received
    client.on_message = on_message
    client.subscribe("echo/bench", qos=1)
    time.sleep(0.8)

    for _ in range(count):
        pending.append(time.perf_counter())
        client.publish("echo/bench", b"ping", qos=1)
        time.sleep(timeout)

    client.loop_stop()
    client.disconnect()
    return received


def bench_mqtt(password: str, count: int, timeout: float) -> tuple[list[float], list[float]]:
    received: list[float] = []
    device_age: list[float] = []
    pending: list[float] = []

    def on_message(_client, _userdata, message) -> None:
        if not pending:
            return  # heartbeat state, no command waiting
        received.append((time.perf_counter() - pending.pop(0)) * 1000)
        try:
            payload = json.loads(message.payload)
            device_age.append(float(payload.get("lastCmdAgeMs", 0)))
        except (ValueError, TypeError):
            pass

    client = mqtt_client(password, "echo-bench")
    if client is None:
        return received, device_age
    client.on_message = on_message
    client.subscribe(STATE, qos=0)
    time.sleep(1.0)

    for _ in range(count):
        pending.append(time.perf_counter())
        client.publish(CMD, json.dumps({"move": "stop", "speed": 60}), qos=1)
        time.sleep(timeout)

    client.loop_stop()
    client.disconnect()
    return received, device_age


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="echo.local", help="device hostname or IP")
    parser.add_argument("--count", type=int, default=20, help="samples per transport")
    parser.add_argument("--timeout", type=float, default=2.5, help="seconds to wait between MQTT publishes")
    parser.add_argument("--password", default=os.environ.get("ECHO_MQTT_PASSWORD"), help="MQTT password")
    parser.add_argument("--skip-http", action="store_true")
    parser.add_argument("--skip-mqtt", action="store_true")
    args = parser.parse_args()

    print(f"device: {args.host}")
    device_status = status(args.host)
    if device_status:
        print(
            f"  ip={device_status.get('ip')} rssi={device_status.get('rssi')}dBm "
            f"mqtt={'up' if device_status.get('mqtt') else 'down'} heap={device_status.get('heap')}B "
            f"loopHz={device_status.get('loopHz'):.0f} loopMaxGap={device_status.get('loopMaxGapMs'):.1f}ms"
        )

    if not args.skip_http:
        summarize("http /api/cmd", bench_http(args.host, args.count))

    if not args.skip_mqtt:
        if not args.password:
            print("mqtt: skipped, no --password or ECHO_MQTT_PASSWORD")
        else:
            summarize("mqtt broker-only rtt", bench_broker(args.password, args.count, min(args.timeout, 0.5)))
            rtt, device_age = bench_mqtt(args.password, args.count, args.timeout)
            summarize("mqtt cmd->state (end to end)", rtt)
            summarize("  device rx->state publish (from payload)", device_age)

    if device_status:
        after = status(args.host)
        if after:
            print(
                f"after: loopHz={after.get('loopHz'):.0f} loopMaxGap={after.get('loopMaxGapMs'):.1f}ms "
                f"heap={after.get('heap')}B assets={after.get('assets')} ({after.get('assetBytes')}B gzip)"
            )
    return 0


if __name__ == "__main__":
    sys.exit(main())
