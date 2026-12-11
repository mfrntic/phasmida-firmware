#pragma once

// Firmware identity: target, version, build id.
//
// Values come from fw_build_info.h, generated per build by tools/fw_version.py
// from the PlatformIO environment and git tags. Define
// PHASMIDA_FW_FALLBACK_VERSION before including this header; it is used (with a
// "-dev" suffix) when no release tag is available.
//
//   PHASMIDA_FW_TARGET   PlatformIO env, e.g. "atoms3_lite_portabc"
//   PHASMIDA_FW_VERSION  "1.1.0" for a release build, "1.1.0-dev" otherwise
//   PHASMIDA_FW_BUILD    version + git hash, e.g. "1.1.0-dev+g92f958c.dirty"

#if __has_include("fw_build_info.h")
#include "fw_build_info.h"
#endif

#ifndef PHASMIDA_FW_FALLBACK_VERSION
#error "Define PHASMIDA_FW_FALLBACK_VERSION before including fw_build.h"
#endif

#ifndef PHASMIDA_FW_TARGET
#define PHASMIDA_FW_TARGET "unknown"
#endif

#ifndef PHASMIDA_FW_VERSION
#define PHASMIDA_FW_VERSION PHASMIDA_FW_FALLBACK_VERSION "-dev"
#endif

#ifndef PHASMIDA_FW_BUILD
#ifndef PHASMIDA_FW_BUILD_SUFFIX
#define PHASMIDA_FW_BUILD_SUFFIX ""
#endif
#define PHASMIDA_FW_BUILD PHASMIDA_FW_VERSION PHASMIDA_FW_BUILD_SUFFIX
#endif
