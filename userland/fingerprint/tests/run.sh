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
sed -n '/^static int32_t call(/,/^}/p' piano_fp_client.c > "$out/client.inc"
clang -std=gnu17 "${flags[@]}" -I"$out" tests/test_client.c -o "$out/test_client"
"$out/test_client"
clang -std=gnu17 "${flags[@]}" tests/test_pam_policy.c -o "$out/test_pam_policy"
"$out/test_pam_policy"
bash tests/test_agent_package.sh
python3 -B tests/test_install.py
sed -n '/^static uint64_t metadata_generation/,/^}/p' piano_fpd.c > "$out/commit.inc"
sed -n '/^static bool is_delete(/,/^}/p; /^static FpCode send_fingers(/,/^}/p; /^static FpCode perform(/,/^}/p' piano_fpd.c > "$out/dispatcher.inc"
sed -n '/^static pthread_cond_t released/,/^static pthread_mutex_t operation/p;
    /^static uint64_t last_used/p; /^typedef struct {$/,/^static bool deleting/p' piano_fpd.c > "$out/ownership.inc"
sed -n '/^static bool preempt_verify(/,/^}/p; /^static FpCode dispatch_request(/,/^}/p' piano_fpd.c >> "$out/dispatcher.inc"
sed -n '/^void piano_fp_wipe_bio_request(/,/^}/p' piano_fp_client.c > "$out/wipe.inc"
sed -n '/^kern_return_t piano_fp_arm_bio_unlock(/,/^}/p' piano_fp_client.c > "$out/arm.inc"
sed -n '/^static FpCode report_gf(/,/^}/p; /^static FpCode verify(/,/^}/p;
    /^static FpCode cancel_active(/,/^}/p; /^static FpCode verify_lock(/,/^}/p' piano_fpd.c > "$out/verify.inc"
clang -std=gnu17 "${flags[@]}" -pthread -I"$out" tests/test_bio_unlock.c "$out"/*.o -o "$out/test_bio_unlock"
"$out/test_bio_unlock"
sed -n '/^static GfTransport transport/,/^}/p; /^static GfResult prepare_sensor(/,/^}/p; /^static FpCode enumerate(/,/^}/p;
    /^static bool rollback_owner(/,/^}/p; /^static GfResult recover_enrollment(/,/^}/p; /^static FpCode enroll(/,/^}/p; /^static FpCode remove_owned(/,/^}/p' piano_fpd.c > "$out/sensor.inc"
sed -n '/^static uint32_t get32(/,/^}/p; /^static void put32(/,/^}/p;
    /^static GfResult rpc(/,/^}/p; /^static bool qtee_ok(/,/^}/p;
    /^static GfResult send(/,/^static bool current(/{ /^static bool current(/!p; }
    /^GfResult gf_list(/,/^GfResult gf_cancel(/{ /^GfResult gf_cancel(/!p; }
    /^GfResult gf_cancel(/,/^}/p; /^static GfResult finish_operation(/,/^}/p;
    /^GfResult gf_enroll(/,/^}/p' piano_gfpia.c > "$out/enrollment.inc"
clang -std=gnu17 "${flags[@]}" -pthread -I"$out" tests/test_management.c "$out"/*.o -o "$out/test_management"
"$out/test_management"
clang -std=gnu17 "${flags[@]}" -pthread -I"$out" tests/test_preempt.c "$out/ipc_policy.o" -o "$out/test_preempt"
"$out/test_preempt"
python3 -B tests/test_assemble_mdt.py
sed '/^int fp_connect(void) {/,/^}/d' piano_ipc.c > "$out/ipc.inc"
clang -std=gnu17 "${flags[@]}" -I"$out" -DFP_PAM_MODULE='"pam_piano_fp.so"' \
    tests/test_doctor.c piano_fp_cli.c "$out/ipc_policy.o" -o "$out/doctor"
python3 -B tests/test_doctor.py "$out/doctor"
