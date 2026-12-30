#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
out=${1:?provide an output directory}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
sdk=${SDKROOT:-$(xcrun --sdk macosx --show-sdk-path)}
cc=("${CC:-clang}" -target arm64e-apple-macos26.0 -isysroot "$sdk" -std=c17 -O2 -Wall -Wextra -Werror)
if [[ $(uname) != Darwin ]]; then cc+=(--ld-path=/opt/apple-toolchain/bin/aarch64-apple-darwin-ld); fi
ipc=(piano_ipc.c piano_ipc_policy.c)
"${cc[@]}" piano_fpd.c piano_fp_client.c piano_gfpia.c piano_fp_db.c "${ipc[@]}" \
    -lbsm -framework OpenDirectory -framework Security -framework IOKit -framework CoreFoundation -framework SystemConfiguration -o "$out/piano_fpd"
"${cc[@]}" piano_fp_cli.c "${ipc[@]}" -o "$out/piano-fp-cli"
"${cc[@]}" piano_lock_agent.c "${ipc[@]}" -framework IOKit -framework CoreFoundation \
    -framework CoreGraphics -o "$out/piano_lock_agent"
"${cc[@]}" -bundle pam_piano_fp.c "${ipc[@]}" -lpam -o "$out/pam_piano_fp.so"
if [[ $(uname) == Darwin ]]; then
    for name in piano_fpd piano-fp-cli piano_lock_agent pam_piano_fp.so; do
        codesign --force --sign "${SIGN_IDENTITY:--}" "$out/$name"
    done
fi
