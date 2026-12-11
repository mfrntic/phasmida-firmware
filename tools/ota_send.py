#!/usr/bin/env python3
"""Send a `firmware-update` MQTT command and follow the update.

Lab tool for docs/spec-ota-firmware-update.md. The device must have the signing
public key compiled in (PHASMIDA_OTA_PUBKEY_PEM, see tools/ota_sign.py), and
--serve (plain http) needs a development build (PHASMIDA_OTA_DEV=1). The command
is signed with --key or $OTA_SIGNING_KEY.

Typical use, serving the freshly built image from this PC over the LAN:

    $env:PLATFORMIO_BUILD_FLAGS="-DPHASMIDA_OTA_DEV=1"
    pio run -e core_s3
    python tools/ota_send.py --slug aabbccddeeff --target core_s3 --serve --force \
        --key $env:USERPROFILE/.phasmida/ota_signing_key.pem

--serve starts an HTTP server on this machine for the image only, so the device
must reach this PC on --serve-port. Without --serve, pass --url where the image
is already hosted.

Size and SHA-256 are computed from --bin (default .pio/build/<target>/firmware.bin).
The version comes from that build's fw_build_info.h unless --version is given.
Same-version reinstalls (e.g. 1.0.0-dev -> 1.0.0-dev) need --force.

The tool ends on the device's ota-result event: "success" from the new image
once it has confirmed itself, "failed" before the reboot, or "rolled-back" from
the old image when the new one did not reach MQTT within 180 s.
"""

import argparse
import functools
import hashlib
import http.server
import json
import os
import re
import socket
import sys
import threading
import time
import uuid

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_sign  # noqa: E402

try:
    import paho.mqtt.client as mqtt
except ImportError:
    print("Missing dependency: paho-mqtt")
    print("Install with: pip install paho-mqtt")
    sys.exit(2)

PROJECT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Send firmware-update over MQTT")
    p.add_argument("--host", default="api.phasmida.eu", help="MQTT broker host")
    p.add_argument("--port", type=int, default=1883, help="MQTT broker port")
    p.add_argument("--slug", required=True, help="Device MAC slug, 12 lowercase hex chars")
    p.add_argument("--username", default="phasmida", help="MQTT username (backend user)")
    p.add_argument("--password", default=os.environ.get("MQTT_BACKEND_PASSWORD"),
                   help="MQTT password (default: $MQTT_BACKEND_PASSWORD)")
    p.add_argument("--target", required=True,
                   choices=["core_s3", "atoms3_lite", "atoms3_lite_portabc", "timer_camera_f"],
                   help="Firmware target (PlatformIO env) of the image")
    p.add_argument("--bin", default=None, help="Image path (default .pio/build/<target>/firmware.bin)")
    p.add_argument("--version", default=None, help="Image version (default: read from the build)")
    p.add_argument("--url", default=None, help="Where the device downloads the image")
    p.add_argument("--serve", action="store_true", help="Serve --bin from this PC over HTTP")
    p.add_argument("--serve-ip", default=None, help="LAN IP the device should use (default: auto)")
    p.add_argument("--serve-port", type=int, default=8070)
    p.add_argument("--force", action="store_true", help="Allow same or older version")
    p.add_argument("--key", default=None, help="Signing private key (default: $OTA_SIGNING_KEY)")
    p.add_argument("--ttl-ms", type=int, default=300000, help="Command delivery TTL")
    p.add_argument("--timeout", type=float, default=600.0, help="Seconds to follow the update")
    return p.parse_args()


def build_version(target: str):
    header = os.path.join(PROJECT_DIR, ".pio", "build", target, "fw_build_info", "fw_build_info.h")
    if not os.path.exists(header):
        return None
    text = open(header, encoding="utf-8").read()
    m = re.search(r'#define PHASMIDA_FW_VERSION "([^"]+)"', text)
    if m:
        return m.group(1)
    # Untagged build: fw_build.h uses the config header fallback + "-dev".
    cfg = "camera_config.h" if target == "timer_camera_f" else "app_config.h"
    text = open(os.path.join(PROJECT_DIR, "include", cfg), encoding="utf-8").read()
    m = re.search(r'#define PHASMIDA_FW_FALLBACK_VERSION "([^"]+)"', text)
    return m.group(1) + "-dev" if m else None


def lan_ip() -> str:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))  # no packet is sent for UDP connect
        return s.getsockname()[0]
    finally:
        s.close()


def start_server(path: str, port: int) -> str:
    directory, name = os.path.split(os.path.abspath(path))

    class Handler(http.server.SimpleHTTPRequestHandler):
        def do_GET(self):
            if self.path.split("?")[0] != "/" + name:
                self.send_error(404)
                return
            super().do_GET()

        def log_message(self, fmt, *args):
            print(f"[http] {self.address_string()} {fmt % args}")

    handler = functools.partial(Handler, directory=directory)
    server = http.server.ThreadingHTTPServer(("0.0.0.0", port), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return name


def main() -> int:
    args = parse_args()

    if not re.fullmatch(r"[0-9a-f]{12}", args.slug):
        print("Invalid --slug, expected 12 lowercase hex chars")
        return 2
    if not args.password:
        print("Need --password or MQTT_BACKEND_PASSWORD")
        return 2
    if bool(args.url) == bool(args.serve):
        print("Pass exactly one of --url or --serve")
        return 2

    bin_path = args.bin or os.path.join(PROJECT_DIR, ".pio", "build", args.target, "firmware.bin")
    if not os.path.exists(bin_path):
        print(f"Image not found: {bin_path}")
        return 2
    data = open(bin_path, "rb").read()
    sha256 = hashlib.sha256(data).hexdigest()

    version = args.version or build_version(args.target)
    if not version:
        print("Could not read the version from the build (untagged?). Pass --version, "
              "e.g. 1.0.0-dev, and --force for a reinstall.")
        return 2

    url = args.url
    if args.serve:
        name = start_server(bin_path, args.serve_port)
        url = f"http://{args.serve_ip or lan_ip()}:{args.serve_port}/{name}"

    params = {
        "fwTarget": args.target,
        "version": version,
        "url": url,
        "size": len(data),
        "sha256": sha256,
    }
    if args.force:
        params["force"] = True
    try:
        with ota_sign.KeyFile(args.key) as key:
            params["signature"] = ota_sign.sign_manifest(key, args.target, version, len(data), sha256)
    except RuntimeError as e:
        print(f"Signing failed: {e}")
        return 2

    cmd_id = str(uuid.uuid4())
    payload = {
        "cmdId": cmd_id,
        "type": "firmware-update",
        "issuedAt": int(time.time() * 1000),
        "ttlMs": args.ttl_ms,
        "params": params,
    }

    print(f"Image   {bin_path}")
    print(f"        {len(data)} B, sha256 {sha256}")
    print(f"Target  {args.target}  version {version}{'  (force)' if args.force else ''}")
    print(f"URL     {url}")
    print(f"cmdId   {cmd_id}")

    base = f"phasmida/{args.slug}"
    done = threading.Event()
    state = {"accepted": False, "rebooting": False, "exit": 1, "online_at": None}

    try:
        client = mqtt.Client(callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
                             client_id=f"phasmida-backend-ota-{uuid.uuid4().hex[:8]}",
                             protocol=mqtt.MQTTv311)
    except AttributeError:
        client = mqtt.Client(client_id=f"phasmida-backend-ota-{uuid.uuid4().hex[:8]}",
                             protocol=mqtt.MQTTv311)
    client.username_pw_set(args.username, args.password)

    def on_connect(c, _u, _f, rc, _p=None):
        if getattr(rc, "value", rc) != 0:
            print(f"MQTT connect failed: {rc}")
            done.set()
            return
        c.subscribe([(f"{base}/cmd/ack", 1), (f"{base}/events", 1), (f"{base}/status", 1)])
        c.publish(f"{base}/cmd", json.dumps(payload), qos=1)
        print("Command sent, waiting for the device...")

    def on_message(_c, _u, msg):
        try:
            body = json.loads(msg.payload.decode("utf-8"))
        except ValueError:
            return
        topic = msg.topic[len(base) + 1:]

        if topic == "cmd/ack" and body.get("cmdId") == cmd_id:
            if body.get("status") == "ok":
                state["accepted"] = True
                print(f"ACK ok: {json.dumps(body.get('result'))}")
            else:
                print(f"ACK {body.get('status')}: {json.dumps(body.get('error'))}")
                done.set()

        elif topic == "events" and body.get("type", "").startswith("ota-"):
            details = body.get("details", {})
            if details.get("cmdId") != cmd_id:
                return
            if body["type"] == "ota-progress":
                print(f"  {details.get('phase'):<12} {details.get('percent', 0):>3}%  "
                      f"{details.get('bytes', 0)}/{details.get('total', 0)} B")
                if details.get("phase") == "rebooting":
                    state["rebooting"] = True
            else:
                result = details.get("result")
                print(f"RESULT {result}: {json.dumps(details)}")
                state["exit"] = 0 if result == "success" else 1
                done.set()

        elif topic == "status" and state["rebooting"] and body.get("state") == "online":
            running = body.get("fwVersion")
            print(f"Device online: fwVersion={running} fwBuild={body.get('fwBuild')}")
            if running == version:
                # Images before phase 3 send no ota-result; fall back to the status.
                state["online_at"] = state["online_at"] or time.time()
            else:
                print("Old image is running: waiting for the rolled-back result...")

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(args.host, args.port, keepalive=30)
    client.loop_start()
    deadline = time.time() + args.timeout
    finished = False
    while time.time() < deadline:
        if done.wait(1.0):
            finished = True
            break
        if state["online_at"] and time.time() - state["online_at"] > 30:
            print("No ota-result within 30 s, but the new version is online: success")
            state["exit"] = 0
            finished = True
            break
    client.loop_stop()
    client.disconnect()
    if not finished:
        print("Timed out")
    return state["exit"]


if __name__ == "__main__":
    sys.exit(main())
