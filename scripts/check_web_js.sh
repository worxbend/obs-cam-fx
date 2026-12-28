#!/usr/bin/env bash
# Syntax-check the JavaScript embedded inside src/server/web/*.hpp.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "${TMP_DIR}"' EXIT

EXPECTED_PAGES="camera_page.hpp help_page.hpp"
FOUND_PAGES="$(find src/server/web -maxdepth 1 -name '*.hpp' -printf '%f\n' | LC_ALL=C sort | paste -sd ' ')"
if [[ "${FOUND_PAGES}" != "${EXPECTED_PAGES}" ]]; then
    echo "ERROR: expected src/server/web headers '${EXPECTED_PAGES}', found '${FOUND_PAGES}'" >&2
    exit 1
fi

for name in ${EXPECTED_PAGES}; do
    src="src/server/web/${name}"
    js="${TMP_DIR}/${name}.js"
    # Keep only <script> bodies, preserving line numbers for clear diagnostics.
    awk '
        /<\/script>/ { inside = 0 }
        { print inside ? $0 : "" }
        /<script[^>]*>/ { inside = 1 }
    ' "${src}" > "${js}"
    if ! grep -q '[^[:space:]]' "${js}"; then
        echo "ERROR: no <script> block found in ${src}" >&2
        exit 1
    fi
    node --check "${js}"
    echo "ok ${src}"
done
