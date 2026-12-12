"""PlatformIO post-build script: sign release images for OTA automatically.

After `pio run -e <env>` builds firmware.bin, this writes firmware.ota.json next
to it, with what the portal needs (Firmware -> Add release -> Upload .bin):

    {"fwTarget", "version", "size", "sha256", "signature"}

It signs only real release builds and otherwise just says why it did not:

  - the version is a clean release (tools/fw_version.py: checkout of a tag
    like v1.1.0 / camera-v1.1.0, no "-dev", no local changes),
  - PHASMIDA_OTA_DEV is not defined (lab builds accept http and must not ship),
  - no device API key from include/secrets.local.h is inside the image
    (a published image would leak that device's key),
  - a private key is available:
        OTA_SIGNING_KEY_FILE   path to the PEM key, or
        OTA_SIGNING_KEY        PEM text (CI secret), or
        %USERPROFILE%/.phasmida/ota_signing_key.pem   (default location).

The private key is only read by openssl on this machine; nothing is uploaded.
Signing logic is tools/ota_sign.py (manifest "phasmida-ota-v1|target|version|
size|sha256", ECDSA P-256), so the device and the API verify the same thing.
"""

import hashlib
import json
import os
import re
import sys

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

PROJECT_DIR = env.subst("$PROJECT_DIR")  # noqa: F821
sys.path.insert(0, os.path.join(PROJECT_DIR, "tools"))
import ota_sign  # noqa: E402

DEFAULT_KEY = os.path.join(os.path.expanduser("~"), ".phasmida", "ota_signing_key.pem")
VERSION_RE = re.compile(r'#define PHASMIDA_FW_VERSION "([^"]+)"')
API_KEY_RE = re.compile(r'#define\s+PHASMIDA_\w*API_KEY\s+"([^"]+)"')


def log(msg):
    print("OTA release: " + msg)


def release_version():
    header = os.path.join(env.subst("$BUILD_DIR"), "fw_build_info", "fw_build_info.h")  # noqa: F821
    try:
        with open(header, encoding="utf-8") as f:
            m = VERSION_RE.search(f.read())
    except OSError:
        return None, "no fw_build_info.h"
    if not m:
        return None, "no release tag (version comes from the config fallback)"
    version = m.group(1)
    if version.endswith("-dev"):
        return None, "version %s is not a clean checkout of a release tag" % version
    return version, None


def ota_dev_build():
    for d in env.get("CPPDEFINES", []):  # noqa: F821
        name = d[0] if isinstance(d, (list, tuple)) else d
        if str(name) == "PHASMIDA_OTA_DEV":
            return True
    return False


def embedded_api_keys(image):
    path = os.path.join(PROJECT_DIR, "include", "secrets.local.h")
    try:
        with open(path, encoding="utf-8") as f:
            keys = set(API_KEY_RE.findall(f.read()))
    except OSError:
        return 0
    return sum(1 for k in keys if len(k) >= 8 and k.encode() in image)


def key_source():
    path = os.environ.get("OTA_SIGNING_KEY_FILE")
    if path:
        return path, "OTA_SIGNING_KEY_FILE"
    if os.environ.get("OTA_SIGNING_KEY"):
        return None, "OTA_SIGNING_KEY"
    if os.path.exists(DEFAULT_KEY):
        return DEFAULT_KEY, DEFAULT_KEY
    return None, None


def sign_release(target, source, env):  # noqa: ARG001  (SCons action signature)
    bin_path = str(target[0])
    out_path = os.path.splitext(bin_path)[0] + ".ota.json"
    if os.path.exists(out_path):
        os.remove(out_path)  # never leave a JSON that describes an older image

    fw_target = env["PIOENV"]
    version, why = release_version()
    if not version:
        log("not signed: " + why)
        return 0
    if ota_dev_build():
        log("not signed: PHASMIDA_OTA_DEV build (lab only)")
        return 0

    with open(bin_path, "rb") as f:
        image = f.read()
    leaked = embedded_api_keys(image)
    if leaked:
        log("not signed: the image contains %d device API key(s) from include/secrets.local.h; "
            "empty them for release builds" % leaked)
        return 0

    key_path, key_name = key_source()
    if key_name is None:
        log("not signed: no private key (set OTA_SIGNING_KEY_FILE or put it at %s)" % DEFAULT_KEY)
        return 0

    sha = hashlib.sha256(image).hexdigest()
    try:
        with ota_sign.KeyFile(key_path) as key:
            sig = ota_sign.sign_manifest(key, fw_target, version, len(image), sha)
            if not ota_sign.verify_manifest(key, fw_target, version, len(image), sha, sig):
                log("ERROR: signature self-check failed")
                return 1
    except RuntimeError as e:
        log("ERROR: %s" % e)
        return 1

    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump({"fwTarget": fw_target, "version": version, "size": len(image),
                   "sha256": sha, "signature": sig}, f, indent=2)
        f.write("\n")
    log("signed %s %s (%d bytes) with %s -> %s" % (fw_target, version, len(image), key_name, out_path))
    return 0


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", sign_release)  # noqa: F821
