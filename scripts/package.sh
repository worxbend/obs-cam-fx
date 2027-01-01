#!/usr/bin/env bash
set -euo pipefail
shopt -s inherit_errexit

usage() {
    cat <<'EOF'
Usage: scripts/package.sh [-h|--help]

Build, test, audit, and package self-contained Linux release artifacts.

Environment variables:
  TARGET_ARCH            Target architecture: amd64 or arm64 (default: host arch)
  CAMFX_VERSION          Release version string (default: project VERSION from CMakeLists.txt)
  BUILD_DIR              CMake build directory (default: <repo>/build-package)
  DIST_DIR               Output directory for release artifacts (default: <repo>/dist)
  GLIBC_CEILING          Fail if the binary needs a newer glibc than this (e.g. 2.35);
                         unset: no ceiling, the .deb simply depends on what was found
  APPIMAGE_RUNTIME       Path of a type-2 AppImage runtime for the target architecture,
                         used instead of downloading the pinned one (offline builds)
  CAMFX_REQUIRE_APPIMAGE 1: fail when the AppImage cannot be built (set in CI);
                         otherwise a missing mksquashfs, curl or network only skips it
  NCNN_SOURCE_DIR        Optional path to a pre-fetched ncnn source tree (passed as
                         FETCHCONTENT_SOURCE_DIR_NCNN for cached/offline builds)
  SOURCE_DATE_EPOCH      Timestamp for files inside the AppImage and AppStream release date
EOF
}

if (( $# == 1 )) && [[ "$1" == "-h" || "$1" == "--help" ]]; then
    usage
    exit 0
elif (( $# > 0 )); then
    printf 'ERROR: Unrecognized argument(s): %s\n\n' "$*" >&2
    usage >&2
    exit 2
fi

CALLER_PWD="${PWD}"
ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR-${ROOT_DIR}/build-package}"
DIST_DIR="${DIST_DIR-${ROOT_DIR}/dist}"

canonicalize_dir_var() {
    local var_name="$1"
    local var_value="$2"
    if [[ -z "${var_value}" || "${var_value}" == *$'\n'* ]]; then
        echo "ERROR: ${var_name} must be non-empty and contain no newlines" >&2
        return 1
    fi
    if [[ "${var_value}" != /* ]]; then
        var_value="${CALLER_PWD}/${var_value}"
    fi
    if command -v realpath >/dev/null 2>&1; then
        var_value="$(realpath -m -- "${var_value}")"
    fi
    while [[ "${var_value}" == */ && "${var_value}" != "/" ]]; do
        var_value="${var_value%/}"
    done
    if [[ -z "${var_value}" || "${var_value}" == "/" ]]; then
        echo "ERROR: ${var_name} must not resolve to '/'" >&2
        return 1
    fi
    printf '%s\n' "${var_value}"
}
BUILD_DIR="$(canonicalize_dir_var "BUILD_DIR" "${BUILD_DIR}")"
DIST_DIR="$(canonicalize_dir_var "DIST_DIR" "${DIST_DIR}")"

detect_arch() {
    local machine
    machine="$(uname -m)"
    case "${machine}" in
        x86_64|amd64)  echo "amd64" ;;
        aarch64|arm64) echo "arm64" ;;
        *)
            echo "Unsupported architecture: ${machine}" >&2
            exit 1
            ;;
    esac
}

if [[ -n "${TARGET_ARCH:-}" ]]; then
    ARCH="${TARGET_ARCH}"
else
    ARCH="$(detect_arch)"
fi
case "${ARCH}" in
    amd64)
        EXPECTED_ELF_MACHINE="Advanced Micro Devices X86-64"
        EXPECTED_DYNAMIC_LOADER="ld-linux-x86-64.so.2"
        APPIMAGE_ARCH="x86_64"
        APPIMAGE_RUNTIME_SHA256="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"
        ;;
    arm64)
        EXPECTED_ELF_MACHINE="AArch64"
        EXPECTED_DYNAMIC_LOADER="ld-linux-aarch64.so.1"
        APPIMAGE_ARCH="aarch64"
        APPIMAGE_RUNTIME_SHA256="00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444"
        ;;
    *)
        echo "ERROR: Unsupported architecture '${ARCH}' (expected amd64 or arm64)" >&2
        exit 1
        ;;
esac

# Static type-2 runtime (no libfuse needed on the target), pinned to a versioned
# release of https://github.com/AppImage/type2-runtime by SHA-256.
APPIMAGE_RUNTIME_RELEASE="20251108"
APPIMAGE_RUNTIME_URL="https://github.com/AppImage/type2-runtime/releases/download/${APPIMAGE_RUNTIME_RELEASE}/runtime-${APPIMAGE_ARCH}"

if [[ -n "${CAMFX_VERSION:-}" ]]; then
    VERSION="${CAMFX_VERSION}"
else
    VERSION="$(awk -F'VERSION ' '/project\(obs-cam-fx VERSION/ { split($2, a, " "); print a[1]; exit }' "${ROOT_DIR}/CMakeLists.txt")"
fi
VERSION="${VERSION#[vV]}"
VERSION_REGEX='^[0-9]+(\.[0-9]+)*(-[0-9A-Za-z]+(\.[0-9A-Za-z]+)*)?$'
if [[ ! "${VERSION}" =~ ${VERSION_REGEX} ]]; then
    echo "ERROR: Invalid version '${VERSION}' (must match ${VERSION_REGEX})" >&2
    exit 1
fi

PKG_BASE="obs-cam-fx-linux-${ARCH}"
STANDALONE_BIN="${DIST_DIR}/${PKG_BASE}"
STAGE_DIR=""
DEB_ROOT=""
ARCHIVE="${DIST_DIR}/${PKG_BASE}.tar.gz"
APPIMAGE_FILE="${DIST_DIR}/${PKG_BASE}.AppImage"
DEB_PKG="${DIST_DIR}/obs-cam-fx_${VERSION}_${ARCH}.deb"
CHECKSUMS_FILE="${DIST_DIR}/SHA256SUMS-${ARCH}.txt"

cleanup() {
    if [[ -n "${STAGE_DIR:-}" ]]; then
        rm -rf -- "${STAGE_DIR}"
        STAGE_DIR=""
    fi
    if [[ -n "${DEB_ROOT:-}" ]]; then
        rm -rf -- "${DEB_ROOT}"
        DEB_ROOT=""
    fi
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

cd -- "${ROOT_DIR}"

echo "==> Building obs-cam-fx v${VERSION} (${ARCH}, self-contained)"
CMAKE_EXTRA_ARGS=()
if [[ -n "${NCNN_SOURCE_DIR:-}" ]]; then
    if [[ ! -f "${NCNN_SOURCE_DIR}/CMakeLists.txt" ]]; then
        echo "ERROR: NCNN_SOURCE_DIR='${NCNN_SOURCE_DIR}' does not contain CMakeLists.txt" >&2
        exit 1
    fi
    CMAKE_EXTRA_ARGS+=("-DFETCHCONTENT_SOURCE_DIR_NCNN=${NCNN_SOURCE_DIR}")
fi
cmake -S . -B "${BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCAMFX_VERSION="${VERSION}" \
    -DCAMFX_STATIC_TURBOJPEG=ON \
    -DCAMFX_REQUIRE_STATIC_TURBOJPEG=ON \
    -DCAMFX_SANITIZERS=OFF \
    -DCAMFX_TSAN=OFF \
    "${CMAKE_EXTRA_ARGS[@]}"

JOBS="$(nproc)"
cmake --build "${BUILD_DIR}" -j"${JOBS}"
ctest --test-dir "${BUILD_DIR}" --output-on-failure --no-tests=error

mkdir -p -- "${DIST_DIR}"
rm -rf -- "${STANDALONE_BIN}" "${ARCHIVE}" "${APPIMAGE_FILE}" "${CHECKSUMS_FILE}"
shopt -s nullglob
OLD_DEBS=("${DIST_DIR}/obs-cam-fx_"*"_${ARCH}.deb")
shopt -u nullglob
if (( ${#OLD_DEBS[@]} > 0 )); then
    rm -rf -- "${OLD_DEBS[@]}"
fi

# 1. Stage and strip single-file binary before auditing or publishing to dist
STAGE_DIR="$(mktemp -d -- "${DIST_DIR}/${PKG_BASE}-stage.XXXXXX")"
mkdir -p -- "${STAGE_DIR}/${PKG_BASE}"
chmod 0755 -- "${STAGE_DIR}/${PKG_BASE}"
STAGED_BIN="${STAGE_DIR}/${PKG_BASE}/obs-cam-fx"
cp -- "${BUILD_DIR}/obs-cam-fx" "${STAGED_BIN}"
strip --strip-unneeded -- "${STAGED_BIN}"
chmod 0755 -- "${STAGED_BIN}"

# 2. Strict ELF architecture, DT_NEEDED, GLIBC symbol-version, hardening, and version audits
echo "==> Auditing ELF Machine header (${STAGED_BIN})"
READELF_HEADER="$(LC_ALL=C readelf -h -- "${STAGED_BIN}")"
ELF_MACHINE="$(awk '/^[[:space:]]*Machine:/ { sub(/^[[:space:]]*Machine:[[:space:]]*/, ""); sub(/[[:space:]]+$/, ""); print; exit }' <<< "${READELF_HEADER}")"
echo "${ELF_MACHINE}"
if [[ "${ELF_MACHINE}" != "${EXPECTED_ELF_MACHINE}" ]]; then
    echo "ERROR: Expected ELF Machine '${EXPECTED_ELF_MACHINE}' for ARCH=${ARCH}, got '${ELF_MACHINE}'" >&2
    exit 1
fi

echo "==> Auditing ELF DT_NEEDED dependencies (${STAGED_BIN})"
READELF_DYNAMIC="$(LC_ALL=C readelf -W -d -- "${STAGED_BIN}")"
NEEDED="$(awk '$2 == "(NEEDED)" { gsub(/[][]/, "", $NF); print $NF }' <<< "${READELF_DYNAMIC}")"
if [[ -z "${NEEDED}" ]]; then
    echo "ERROR: Failed to parse any DT_NEEDED entries from ${STAGED_BIN}" >&2
    exit 1
fi
echo "${NEEDED}"
BAD_DEPS=()
while IFS= read -r lib; do
    [[ -z "${lib}" ]] && continue
    case "${lib}" in
        libc.so.6|libm.so.6|libmvec.so.1|libdl.so.2|libpthread.so.0|librt.so.1|"${EXPECTED_DYNAMIC_LOADER}")
            ;;
        *)
            BAD_DEPS+=("${lib}")
            ;;
    esac
done <<< "${NEEDED}"

if (( ${#BAD_DEPS[@]} > 0 )); then
    echo "ERROR: Non-base shared library dependencies found in self-contained binary:" >&2
    printf '  - %s\n' "${BAD_DEPS[@]}" >&2
    exit 1
fi
echo "==> Dependency audit passed: 100% self-contained (glibc base only)"

echo "==> Auditing ELF GLIBC symbol versions (${STAGED_BIN})"
READELF_VERINFO="$(LC_ALL=C readelf --version-info -- "${STAGED_BIN}")"
if [[ "${READELF_VERINFO}" == *GLIBC_PRIVATE* ]]; then
    echo "ERROR: Binary ${STAGED_BIN} references unsupported GLIBC_PRIVATE symbol version(s)" >&2
    exit 1
fi
GLIBC_VERSIONS="$(awk '
    {
        line = $0
        while (match(line, /GLIBC_[0-9]+(\.[0-9]+)+/)) {
            print substr(line, RSTART + 6, RLENGTH - 6)
            line = substr(line, RSTART + RLENGTH)
        }
    }
' <<< "${READELF_VERINFO}")"
if [[ -z "${GLIBC_VERSIONS}" ]]; then
    echo "ERROR: Failed to parse any GLIBC symbol versions from ${STAGED_BIN}" >&2
    exit 1
fi
GLIBC_SORTED="$(printf '%s\n' "${GLIBC_VERSIONS}" | awk '/^[0-9]+(\.[0-9]+)+$/' | sort -Vu)"
MAX_GLIBC_FOUND="$(tail -n 1 <<< "${GLIBC_SORTED}")"
if [[ -n "${GLIBC_CEILING:-}" ]]; then
    if [[ ! "${GLIBC_CEILING}" =~ ^[0-9]+(\.[0-9]+)+$ ]]; then
        echo "ERROR: Invalid GLIBC_CEILING '${GLIBC_CEILING}' (expected e.g. 2.35)" >&2
        exit 1
    fi
    HIGHEST="$(printf '%s\n%s\n' "${GLIBC_CEILING}" "${MAX_GLIBC_FOUND}" | sort -V | tail -n 1)"
    if [[ "${HIGHEST}" != "${GLIBC_CEILING}" ]]; then
        echo "ERROR: Binary needs GLIBC_${MAX_GLIBC_FOUND}, above GLIBC_CEILING=${GLIBC_CEILING}; build on an older distribution" >&2
        exit 1
    fi
fi
MIN_GLIBC="$(printf '2.35\n%s\n' "${MAX_GLIBC_FOUND}" | sort -V | tail -n 1)"
echo "==> GLIBC symbol version audit passed: no GLIBC_PRIVATE, newest symbol GLIBC_${MAX_GLIBC_FOUND} (min libc6 >= ${MIN_GLIBC})"

echo "==> Auditing ELF hardening (GNU_STACK, PIE, Full RELRO, no RPATH/RUNPATH) (${STAGED_BIN})"
READELF_SEGMENTS="$(LC_ALL=C readelf -W -l -- "${STAGED_BIN}")"
STACK_FLAGS="$(awk '$1 == "GNU_STACK" { print $7 }' <<< "${READELF_SEGMENTS}")"
if [[ "${STACK_FLAGS}" != "RW" ]]; then
    echo "ERROR: Expected non-executable GNU_STACK flags 'RW', got '${STACK_FLAGS}'" >&2
    exit 1
fi

ELF_TYPE="$(awk '/^[[:space:]]*Type:/ { print $2; exit }' <<< "${READELF_HEADER}")"
HAS_PIE_FLAG="$(awk '
    $2 == "(FLAGS_1)" {
        for (i = 3; i <= NF; i++) {
            if ($i == "PIE") {
                print "1"
                exit
            }
        }
    }
' <<< "${READELF_DYNAMIC}")"
if [[ "${ELF_TYPE}" != "DYN" || "${HAS_PIE_FLAG}" != "1" ]]; then
    echo "ERROR: Expected PIE binary (ELF Type 'DYN' and FLAGS_1 'PIE'), got Type='${ELF_TYPE}' FLAGS_1_PIE='${HAS_PIE_FLAG:-0}'" >&2
    exit 1
fi

HAS_GNU_RELRO="$(awk '$1 == "GNU_RELRO" { print "1"; exit }' <<< "${READELF_SEGMENTS}")"
HAS_BIND_NOW="$(awk '
    $2 == "(BIND_NOW)" { print "1"; exit }
    $2 == "(FLAGS)" {
        for (i = 3; i <= NF; i++) {
            if ($i == "BIND_NOW") {
                print "1"
                exit
            }
        }
    }
    $2 == "(FLAGS_1)" {
        for (i = 3; i <= NF; i++) {
            if ($i == "NOW") {
                print "1"
                exit
            }
        }
    }
' <<< "${READELF_DYNAMIC}")"
if [[ "${HAS_GNU_RELRO}" != "1" || "${HAS_BIND_NOW}" != "1" ]]; then
    echo "ERROR: Expected Full RELRO (GNU_RELRO segment and BIND_NOW/NOW dynamic flag), got GNU_RELRO='${HAS_GNU_RELRO:-0}' BIND_NOW='${HAS_BIND_NOW:-0}'" >&2
    exit 1
fi

RPATH_ENTRIES="$(awk '$2 == "(RPATH)" || $2 == "(RUNPATH)" { print }' <<< "${READELF_DYNAMIC}")"
if [[ -n "${RPATH_ENTRIES}" ]]; then
    echo "ERROR: Unexpected RPATH/RUNPATH dynamic entries found in self-contained binary:" >&2
    printf '%s\n' "${RPATH_ENTRIES}" >&2
    exit 1
fi
echo "==> Hardening audit passed: NX GNU_STACK (RW), PIE, Full RELRO, no RPATH/RUNPATH"

echo "==> Auditing version & embedded shader metadata (${STAGED_BIN})"
VER_OUT="$("${STAGED_BIN}" --version)"
echo "${VER_OUT}"
SHADER_COUNT="$(awk '
    /set\(CAMFX_SHADER_NAMES/ { list = 1; next }
    list && /\)/ { exit }
    list {
        sub(/#.*/, "")
        n += NF
    }
    END { print n + 0 }
' "${ROOT_DIR}/cmake/compile_shaders.cmake")"
EXPECTED_VER_OUT="obs-cam-fx ${VERSION} (21 effects, ${SHADER_COUNT} embedded SPIR-V shaders)"
if [[ "${VER_OUT}" != "${EXPECTED_VER_OUT}" ]]; then
    echo "ERROR: Expected '${EXPECTED_VER_OUT}' in --version output, got: ${VER_OUT}" >&2
    exit 1
fi

EFFECTS_OUT="$("${STAGED_BIN}" --list-effects)"
EXPECTED_EFFECTS=(
    pixelize halftone ascii
    kuwahara watercolor charcoal woodcut
    crt gameboy risograph dither
    glitch neon_edges relief_sculpture motion_echo
    redacted_bar
    water_ripple fluid_ink steam_glass motion_fire ferrofluid
)
for fx in "${EXPECTED_EFFECTS[@]}"; do
    if ! grep -Eq "^  ${fx} " <<< "${EFFECTS_OUT}"; then
        echo "ERROR: --list-effects does not list effect '${fx}'" >&2
        exit 1
    fi
done
if ! grep -Eq '^  pixelize .*\(default\)$' <<< "${EFFECTS_OUT}"; then
    echo "ERROR: --list-effects does not mark pixelize as the default effect" >&2
    exit 1
fi
echo "==> Effect audit passed: all ${#EXPECTED_EFFECTS[@]} effects listed, ${SHADER_COUNT} embedded SPIR-V shaders"

# 3. Publish audited standalone single-file binary
cp -- "${STAGED_BIN}" "${STANDALONE_BIN}"
chmod 0755 -- "${STANDALONE_BIN}"

# 4. Portable tarball (binary + docs + license + third-party notices)
if [[ -f "${ROOT_DIR}/LICENSE" ]]; then
    cp -- "${ROOT_DIR}/LICENSE" "${STAGE_DIR}/${PKG_BASE}/LICENSE"
    chmod 0644 -- "${STAGE_DIR}/${PKG_BASE}/LICENSE"
fi

write_third_party_notices() {
    local out="$1" name
    local -a texts=(libjpeg-turbo-LICENSE.md libjpeg-turbo-README.ijg)
    if [[ ! -s "${ROOT_DIR}/THIRD_PARTY_NOTICES.md" ]]; then
        echo "ERROR: THIRD_PARTY_NOTICES.md is missing; refusing to package without third-party notices" >&2
        exit 1
    fi
    for name in "${texts[@]}"; do
        if [[ ! -s "${ROOT_DIR}/licenses/${name}" ]]; then
            echo "ERROR: licenses/${name} is missing; refusing to package without third-party notices" >&2
            exit 1
        fi
    done
    {
        cat -- "${ROOT_DIR}/THIRD_PARTY_NOTICES.md"
        printf '\n%s\n' "The files named licenses/<name> above follow, each under its file name."
        for name in "${texts[@]}"; do
            printf '\n\n%s\n%s\n%s\n\n' \
                "================================================================================" \
                "${name}" \
                "================================================================================"
            cat -- "${ROOT_DIR}/licenses/${name}"
        done
    } > "${out}"
    chmod 0644 -- "${out}"
}
write_third_party_notices "${STAGE_DIR}/${PKG_BASE}/THIRD-PARTY-NOTICES.txt"

cat > "${STAGE_DIR}/${PKG_BASE}/README.txt" <<EOF
obs-cam-fx v${VERSION} (Linux ${ARCH} self-contained single binary)
==================================================================
This single executable embeds all ${SHADER_COUNT} SPIR-V Vulkan Compute shaders (21 visual
effects including motion-reactive liquid/physics shaders, [REDACTED] eye bar,
and blink/wink reality-glitch overlay), Apache-2.0 MediaPipe eye-tracking models, the 8x8 bitmap glyph atlas, static
libturbojpeg, static CPU-only ncnn, and a multi-threaded C++20 CPU fallback.
libvulkan.so.1 is loaded dynamically at run time when a Vulkan GPU/driver is
available. Copy ./obs-cam-fx anywhere (e.g. ~/.local/bin) and run.

Quick Start:
  1) List available effects and cameras:
       ./obs-cam-fx --list-effects
       ./obs-cam-fx --list-devices

  2) Launch live on camera 0:
       ./obs-cam-fx --device 0 --effect halftone

  3) Add in OBS Studio:
       Sources -> '+' -> Browser
       URL: http://127.0.0.1:8789/camera/<effect>
       Studio dashboard & gallery: http://127.0.0.1:8789/help

  4) Optional v4l2loopback virtual camera:
       ./obs-cam-fx --device 0 --loopback /dev/video10

  5) One-shot JPEG processing (GPU or --cpu):
       ./obs-cam-fx --image photo.jpg --effect halftone --out out.jpg

  Full option list:
       ./obs-cam-fx --help

Licences:
  obs-cam-fx source code and shaders are MIT (see LICENSE).
  THIRD-PARTY-NOTICES.txt holds the notices and licence texts for statically
  linked runtime libraries (libjpeg-turbo, ncnn) and embedded Apache-2.0
  MediaPipe eye-tracking models.
EOF
chmod 0644 -- "${STAGE_DIR}/${PKG_BASE}/README.txt"

tar --owner=0 --group=0 --numeric-owner --force-local -C "${STAGE_DIR}" -czf "${ARCHIVE}" -- "${PKG_BASE}"

# 5. AppImage (type 2): squashfs of AppDir appended to the static runtime
appimage_unavailable() {
    if [[ "${CAMFX_REQUIRE_APPIMAGE:-}" == "1" ]]; then
        echo "ERROR: $1 (CAMFX_REQUIRE_APPIMAGE=1)" >&2
        exit 1
    fi
    echo "WARNING: $1; skipping the AppImage" >&2
}

fetch_appimage_runtime() {
    local out="$1"
    command -v curl >/dev/null 2>&1 || return 1
    curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --connect-timeout 20 --max-time 300 \
        -o "${out}" -- "${APPIMAGE_RUNTIME_URL}" || return 1
}

build_appimage() {
    local runtime="${STAGE_DIR}/runtime-${APPIMAGE_ARCH}"
    local appdir="${STAGE_DIR}/AppDir"
    local squashfs="${STAGE_DIR}/${PKG_BASE}.squashfs"
    local name runtime_sum runtime_header runtime_machine runtime_magic runtime_size
    local mksquashfs_help comp release_date offset appimage_ver
    local -a comp_args

    for name in obs-cam-fx.desktop obs-cam-fx.png obs-cam-fx.svg obs-cam-fx.appdata.xml.in; do
        if [[ ! -s "${ROOT_DIR}/packaging/${name}" ]]; then
            echo "ERROR: packaging/${name} is missing; cannot build the AppImage" >&2
            exit 1
        fi
    done
    if [[ -n "${SOURCE_DATE_EPOCH:-}" && ! "${SOURCE_DATE_EPOCH}" =~ ^[0-9]+$ ]]; then
        echo "ERROR: Invalid SOURCE_DATE_EPOCH '${SOURCE_DATE_EPOCH}' (expected seconds since the epoch)" >&2
        exit 1
    fi
    if ! command -v mksquashfs >/dev/null 2>&1; then
        appimage_unavailable "mksquashfs (squashfs-tools) is not installed"
        return 0
    fi

    echo "==> Building AppImage (${APPIMAGE_ARCH})"
    if [[ -n "${APPIMAGE_RUNTIME:-}" ]]; then
        if [[ ! -f "${APPIMAGE_RUNTIME}" ]]; then
            echo "ERROR: APPIMAGE_RUNTIME='${APPIMAGE_RUNTIME}' is not a file" >&2
            exit 1
        fi
        cp -- "${APPIMAGE_RUNTIME}" "${runtime}"
        runtime_sum="$(sha256sum -- "${runtime}")"
        runtime_sum="${runtime_sum%% *}"
        echo "AppImage runtime: ${APPIMAGE_RUNTIME} (APPIMAGE_RUNTIME), sha256 ${runtime_sum}"
    else
        if ! fetch_appimage_runtime "${runtime}"; then
            appimage_unavailable "could not download ${APPIMAGE_RUNTIME_URL}"
            return 0
        fi
        runtime_sum="$(sha256sum -- "${runtime}")"
        runtime_sum="${runtime_sum%% *}"
        echo "AppImage runtime: ${APPIMAGE_RUNTIME_URL}, sha256 ${runtime_sum}"
        if [[ "${runtime_sum}" != "${APPIMAGE_RUNTIME_SHA256}" ]]; then
            echo "ERROR: Downloaded AppImage runtime does not match the pinned sha256 ${APPIMAGE_RUNTIME_SHA256}" >&2
            exit 1
        fi
    fi
    runtime_header="$(LC_ALL=C readelf -h -- "${runtime}")"
    runtime_machine="$(awk '/^[[:space:]]*Machine:/ { sub(/^[[:space:]]*Machine:[[:space:]]*/, ""); sub(/[[:space:]]+$/, ""); print; exit }' <<< "${runtime_header}")"
    if [[ "${runtime_machine}" != "${EXPECTED_ELF_MACHINE}" ]]; then
        echo "ERROR: AppImage runtime is for '${runtime_machine}', expected '${EXPECTED_ELF_MACHINE}' for ARCH=${ARCH}" >&2
        exit 1
    fi
    runtime_magic="$(od -An -tx1 -j8 -N3 -- "${runtime}")"
    if [[ "${runtime_magic//[[:space:]]/}" != "414902" ]]; then
        echo "ERROR: AppImage runtime lacks the type-2 magic bytes (got '${runtime_magic}')" >&2
        exit 1
    fi

    install -d -m 0755 -- \
        "${appdir}" \
        "${appdir}/usr" \
        "${appdir}/usr/bin" \
        "${appdir}/usr/share" \
        "${appdir}/usr/share/applications" \
        "${appdir}/usr/share/doc" \
        "${appdir}/usr/share/doc/obs-cam-fx" \
        "${appdir}/usr/share/icons" \
        "${appdir}/usr/share/icons/hicolor" \
        "${appdir}/usr/share/icons/hicolor/256x256" \
        "${appdir}/usr/share/icons/hicolor/256x256/apps" \
        "${appdir}/usr/share/icons/hicolor/scalable" \
        "${appdir}/usr/share/icons/hicolor/scalable/apps" \
        "${appdir}/usr/share/metainfo"
    install -m 0755 -- "${STANDALONE_BIN}" "${appdir}/usr/bin/obs-cam-fx"
    ln -s -- usr/bin/obs-cam-fx "${appdir}/AppRun"

    install -m 0644 -- "${ROOT_DIR}/packaging/obs-cam-fx.desktop" "${appdir}/obs-cam-fx.desktop"
    printf 'X-AppImage-Version=%s\n' "${VERSION}" >> "${appdir}/obs-cam-fx.desktop"
    install -m 0644 -- "${appdir}/obs-cam-fx.desktop" "${appdir}/usr/share/applications/obs-cam-fx.desktop"

    install -m 0644 -- "${ROOT_DIR}/packaging/obs-cam-fx.png" "${appdir}/obs-cam-fx.png"
    ln -s -- obs-cam-fx.png "${appdir}/.DirIcon"
    install -m 0644 -- "${ROOT_DIR}/packaging/obs-cam-fx.png" "${appdir}/usr/share/icons/hicolor/256x256/apps/obs-cam-fx.png"
    install -m 0644 -- "${ROOT_DIR}/packaging/obs-cam-fx.svg" "${appdir}/usr/share/icons/hicolor/scalable/apps/obs-cam-fx.svg"

    if [[ -n "${SOURCE_DATE_EPOCH:-}" ]]; then
        release_date="$(date -u -d "@${SOURCE_DATE_EPOCH}" +%Y-%m-%d)"
    else
        release_date="$(date -u +%Y-%m-%d)"
    fi
    sed -e "s/@VERSION@/${VERSION}/g" -e "s/@DATE@/${release_date}/g" \
        -- "${ROOT_DIR}/packaging/obs-cam-fx.appdata.xml.in" \
        > "${appdir}/usr/share/metainfo/io.github.worxbend.obscamfx.appdata.xml"
    chmod 0644 -- "${appdir}/usr/share/metainfo/io.github.worxbend.obscamfx.appdata.xml"

    if [[ -f "${STAGE_DIR}/${PKG_BASE}/LICENSE" ]]; then
        install -m 0644 -- "${STAGE_DIR}/${PKG_BASE}/LICENSE" "${appdir}/usr/share/doc/obs-cam-fx/LICENSE"
    fi
    install -m 0644 -- "${STAGE_DIR}/${PKG_BASE}/THIRD-PARTY-NOTICES.txt" "${appdir}/usr/share/doc/obs-cam-fx/THIRD-PARTY-NOTICES.txt"

    mksquashfs_help="$(mksquashfs -help 2>&1 || true)"
    if grep -Eq '^[[:space:]]*zstd' <<< "${mksquashfs_help}"; then
        comp="zstd"
        comp_args=(-comp zstd -Xcompression-level 19)
    else
        comp="gzip"
        comp_args=(-comp gzip)
    fi
    mksquashfs "${appdir}" "${squashfs}" -noappend -all-root -no-xattrs -no-progress \
        "${comp_args[@]}" > /dev/null

    cat -- "${runtime}" "${squashfs}" > "${APPIMAGE_FILE}"
    chmod 0755 -- "${APPIMAGE_FILE}"
    rm -f -- "${squashfs}"

    runtime_size="$(stat -c %s -- "${runtime}")"
    offset="$("${APPIMAGE_FILE}" --appimage-offset)"
    if [[ "${offset}" != "${runtime_size}" ]]; then
        echo "ERROR: AppImage reports its image at offset '${offset}', expected ${runtime_size}" >&2
        exit 1
    fi
    appimage_ver="$(TMPDIR="${STAGE_DIR}" "${APPIMAGE_FILE}" --appimage-extract-and-run --version)"
    if [[ "${appimage_ver}" != "${VER_OUT}" ]]; then
        echo "ERROR: AppImage --version printed '${appimage_ver}', expected '${VER_OUT}'" >&2
        exit 1
    fi
    echo "==> AppImage built and verified: ${APPIMAGE_FILE} (squashfs ${comp}, runtime ${runtime_sum})"
}
build_appimage
rm -rf -- "${STAGE_DIR}"
STAGE_DIR=""

# 6. Debian / Ubuntu .deb package (when dpkg-deb is available)
if command -v dpkg-deb >/dev/null 2>&1; then
    DEB_ROOT="$(mktemp -d -- "${DIST_DIR}/deb-stage-${ARCH}.XXXXXX")"
    DEB_PKG_ROOT="${DEB_ROOT}/pkg"
    install -d -m 0755 -- \
        "${DEB_PKG_ROOT}" \
        "${DEB_PKG_ROOT}/DEBIAN" \
        "${DEB_PKG_ROOT}/usr" \
        "${DEB_PKG_ROOT}/usr/bin" \
        "${DEB_PKG_ROOT}/usr/share" \
        "${DEB_PKG_ROOT}/usr/share/doc" \
        "${DEB_PKG_ROOT}/usr/share/doc/obs-cam-fx"

    cp -- "${STANDALONE_BIN}" "${DEB_PKG_ROOT}/usr/bin/obs-cam-fx"
    chmod 0755 -- "${DEB_PKG_ROOT}/usr/bin/obs-cam-fx"
    if [[ -f "${ROOT_DIR}/LICENSE" ]]; then
        cp -- "${ROOT_DIR}/LICENSE" "${DEB_PKG_ROOT}/usr/share/doc/obs-cam-fx/copyright"
        printf '\n' >> "${DEB_PKG_ROOT}/usr/share/doc/obs-cam-fx/copyright"
        write_third_party_notices "${DEB_ROOT}/THIRD-PARTY-NOTICES.txt"
        cat -- "${DEB_ROOT}/THIRD-PARTY-NOTICES.txt" >> "${DEB_PKG_ROOT}/usr/share/doc/obs-cam-fx/copyright"
        chmod 0644 -- "${DEB_PKG_ROOT}/usr/share/doc/obs-cam-fx/copyright"
    fi

    DU_OUT="$(du -sk -- "${DEB_PKG_ROOT}/usr")"
    INSTALLED_KB="$(awk '{ print $1 }' <<< "${DU_OUT}")"
    # Debian treats '-' as a revision separator (0.1.0-rc1 > 0.1.0);
    # '~' sorts strictly before the final release (0.1.0~rc1 < 0.1.0).
    DEB_VERSION="${VERSION/-/\~}"

    cat > "${DEB_PKG_ROOT}/DEBIAN/control" <<EOF
Package: obs-cam-fx
Version: ${DEB_VERSION}
Section: video
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Depends: libc6 (>= ${MIN_GLIBC})
Maintainer: worxbend <https://github.com/worxbend/obs-cam-fx>
Homepage: https://github.com/worxbend/obs-cam-fx
Description: Real-time Vulkan GPU visual effects studio for OBS Studio
 Single self-contained C++20 binary that opens a V4L2 webcam once, runs
 21 real-time visual effects through ${SHADER_COUNT} embedded SPIR-V Vulkan Compute shaders
 (with automatic multi-threaded CPU fallback) plus eye-tracking blink/wink
 triggers, and serves the result as an OBS Browser Source, an MJPEG stream,
 or a v4l2loopback virtual camera.
EOF
    chmod 0644 -- "${DEB_PKG_ROOT}/DEBIAN/control"

    dpkg-deb --build --root-owner-group "${DEB_PKG_ROOT}" "${DEB_PKG}"
    rm -rf -- "${DEB_ROOT}"
    DEB_ROOT=""
fi

# 7. Per-architecture SHA-256 checksums
(
    cd -- "${DIST_DIR}"
    FILES=("${PKG_BASE}" "${PKG_BASE}.tar.gz")
    if [[ -f "${PKG_BASE}.AppImage" ]]; then
        FILES+=("${PKG_BASE}.AppImage")
    fi
    DEB_BASENAME="$(basename -- "${DEB_PKG}")"
    if [[ -f "${DEB_BASENAME}" ]]; then
        FILES+=("${DEB_BASENAME}")
    fi
    sha256sum -- "${FILES[@]}" > "SHA256SUMS-${ARCH}.txt"
)

echo "==> Built release artifacts in ${DIST_DIR}:"
ls -lh -- "${DIST_DIR}"
cat -- "${DIST_DIR}/SHA256SUMS-${ARCH}.txt"
