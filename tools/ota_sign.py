#!/usr/bin/env python3
"""Signing keys and signatures for firmware-update (docs/spec-ota-firmware-update.md §7).

Uses the `openssl` command line tool (shipped with Git for Windows and every CI
image), so no Python packages are needed.

What is signed is the update manifest, not just the image:

    phasmida-ota-v1|<fwTarget>|<version>|<size>|<sha256 hex>

with ECDSA P-256 / SHA-256, DER-encoded and base64'd into params.signature. The
device checks the signature against the command's own fields before it downloads
anything, so target and version cannot be swapped for another signed image.

Commands:

  keygen   Create a private key (keep it OUT of the repo) and print the
           PHASMIDA_OTA_PUBKEY_PEM line for include/secrets.local.h.
               python tools/ota_sign.py keygen --key %USERPROFILE%/.phasmida/ota_signing_key.pem

  pubkey   Print the secrets.local.h line for an existing key.
               python tools/ota_sign.py pubkey --key ...

  sign     Sign an image; prints the base64 signature (or the full params with --json).
               python tools/ota_sign.py sign --key ... --target core_s3 --version 1.1.0 \\
                   --bin .pio/build/core_s3/firmware.bin --json

In CI the private key comes from a secret, e.g. written to a temp file and passed
with --key, or given as PEM text in the OTA_SIGNING_KEY environment variable.
"""

import argparse
import base64
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

MANIFEST_PREFIX = "phasmida-ota-v1"


def manifest(target: str, version: str, size: int, sha256_hex: str) -> bytes:
    return f"{MANIFEST_PREFIX}|{target}|{version}|{size}|{sha256_hex}".encode("ascii")


def openssl(*args, data: bytes = None) -> bytes:
    exe = shutil.which("openssl")
    if not exe:
        raise RuntimeError("openssl not found on PATH (it ships with Git for Windows)")
    res = subprocess.run([exe, *args], input=data, capture_output=True)
    if res.returncode != 0:
        raise RuntimeError(f"openssl {' '.join(args)} failed: {res.stderr.decode(errors='replace')}")
    return res.stdout


class KeyFile:
    """--key path, or PEM text from $OTA_SIGNING_KEY in a private temp file."""

    def __init__(self, path):
        self.path = path
        self._tmp = None

    def __enter__(self):
        if self.path:
            if not os.path.exists(self.path):
                raise RuntimeError(f"Key not found: {self.path}")
            return self.path
        pem = os.environ.get("OTA_SIGNING_KEY")
        if not pem:
            raise RuntimeError("Pass --key or set OTA_SIGNING_KEY")
        fd, self._tmp = tempfile.mkstemp(suffix=".pem")
        with os.fdopen(fd, "w") as f:
            f.write(pem)
        return self._tmp

    def __exit__(self, *exc):
        if self._tmp:
            os.remove(self._tmp)


def public_pem(key_path: str) -> str:
    return openssl("ec", "-in", key_path, "-pubout").decode("ascii")


def secrets_line(pub_pem: str) -> str:
    body = "".join(line + "\\n" for line in pub_pem.strip().splitlines())
    return f'#define PHASMIDA_OTA_PUBKEY_PEM "{body}"'


def sign_manifest(key_path: str, target: str, version: str, size: int, sha256_hex: str) -> str:
    sig = openssl("dgst", "-sha256", "-sign", key_path,
                  data=manifest(target, version, size, sha256_hex))
    return base64.b64encode(sig).decode("ascii")


def verify_manifest(key_path: str, target, version, size, sha256_hex, sig_b64) -> bool:
    with tempfile.TemporaryDirectory() as d:
        pub = os.path.join(d, "pub.pem")
        sig = os.path.join(d, "sig.der")
        with open(pub, "w") as f:
            f.write(public_pem(key_path))
        with open(sig, "wb") as f:
            f.write(base64.b64decode(sig_b64))
        try:
            openssl("dgst", "-sha256", "-verify", pub, "-signature", sig,
                    data=manifest(target, version, size, sha256_hex))
            return True
        except RuntimeError:
            return False


def cmd_keygen(args) -> int:
    if os.path.exists(args.key):
        print(f"Refusing to overwrite {args.key}")
        return 2
    os.makedirs(os.path.dirname(os.path.abspath(args.key)), exist_ok=True)
    pem = openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout")
    fd = os.open(args.key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(pem)
    print(f"Private key written to {args.key}")
    print("Keep it out of the repository; back it up. Anyone holding it can update devices.\n")
    print("Add this line to include/secrets.local.h (public key, safe to share):\n")
    print(secrets_line(public_pem(args.key)))
    return 0


def cmd_pubkey(args) -> int:
    with KeyFile(args.key) as key:
        print(secrets_line(public_pem(key)))
    return 0


def cmd_sign(args) -> int:
    data = open(args.bin, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    with KeyFile(args.key) as key:
        sig = sign_manifest(key, args.target, args.version, len(data), sha)
        if not verify_manifest(key, args.target, args.version, len(data), sha, sig):
            print("Self-check of the signature failed")
            return 1
    if args.json:
        print(json.dumps({"fwTarget": args.target, "version": args.version,
                          "size": len(data), "sha256": sha, "signature": sig}, indent=2))
    else:
        print(sig)
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    k = sub.add_parser("keygen", help="create a signing key")
    k.add_argument("--key", required=True, help="where to write the private key")
    k.set_defaults(func=cmd_keygen)

    u = sub.add_parser("pubkey", help="print the secrets.local.h line")
    u.add_argument("--key", default=None)
    u.set_defaults(func=cmd_pubkey)

    s = sub.add_parser("sign", help="sign an image")
    s.add_argument("--key", default=None, help="private key (default: $OTA_SIGNING_KEY)")
    s.add_argument("--target", required=True)
    s.add_argument("--version", required=True)
    s.add_argument("--bin", required=True)
    s.add_argument("--json", action="store_true", help="print the command params")
    s.set_defaults(func=cmd_sign)

    args = p.parse_args()
    try:
        return args.func(args)
    except RuntimeError as e:
        print(e)
        return 2


if __name__ == "__main__":
    sys.exit(main())
