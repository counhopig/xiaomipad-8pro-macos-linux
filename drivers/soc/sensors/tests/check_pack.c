// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "SensorsLoad.h"
#include <stdio.h>

int main(void)
{
    static uint8_t blob[SL_MAX_BYTES + 1];
    SspPack pack;
    size_t n = fread(blob, 1, sizeof blob, stdin);
    if (ferror(stdin) || sl_check(blob, (uint32_t)n, &pack) != SL_OK) return 1;
    return sl_contents(&pack) != (SL_HAS_REG_CONFIG | SL_HAS_JSON_LIST | SL_HAS_REGISTRY | SL_HAS_SOC0);
}
