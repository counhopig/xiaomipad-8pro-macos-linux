#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
flags=(-I. -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all)
for unit in gfpia ipc_policy fp_db; do
    clang -std=gnu17 "${flags[@]}" -c "piano_$unit.c" -o "$out/$unit.o"
done
for name in gfpia_protocol ipc_policy fp_db; do
    clang++ -std=c++17 "${flags[@]}" "tests/test_$name.cpp" "$out"/*.o -o "$out/test_$name"
    "$out/test_$name"
done
clang -std=gnu17 "${flags[@]}" tests/test_pam_policy.c -o "$out/test_pam_policy"
"$out/test_pam_policy"
bash tests/test_agent_package.sh
python3 -B tests/test_install.py
sed -n '/^static FpCode send_fingers(/,/^}/p; /^static FpCode perform(/,/^}/p' piano_fpd.c > "$out/dispatcher.inc"
clang -std=gnu17 "${flags[@]}" -I"$out" tests/test_management.c "$out"/*.o -o "$out/test_management"
"$out/test_management"
python3 -B tests/test_assemble_mdt.py
sed '/^int fp_connect(void) {/,/^}/d' piano_ipc.c > "$out/ipc.inc"
clang -std=gnu17 "${flags[@]}" -I"$out" -DFP_PAM_MODULE='"pam_piano_fp.so"' \
    tests/test_doctor.c piano_fp_cli.c "$out/ipc_policy.o" -o "$out/doctor"
python3 -B tests/test_doctor.py "$out/doctor"
