# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile actual loader control flow, replacing the platform work between stages."""
import re
from pathlib import Path

source = Path("boot/darwin/DarwinLoader.c").read_text()


def section(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


print(section("STATIC BOOLEAN DarwinTrialIdle", "STATIC\nEFI_STATUS\nEFIAPI\nDarwinLoaderBoot"))
print("static EFI_STATUS boot(const RequestInfo *Request, const struct boot_trial_io *simulation) {")
setup = section("    const struct boot_bundle *input =", "    KERNEL kernel;")
# Exercise the literal production default before injecting the in-memory selector.
assert setup.count("const struct boot_trial_io *trial = NULL;") == 1
assert re.findall(r"\btrial\s*=(?!=)\s*([^;]+);", source) == ["NULL"], "live trial provider enabled"
print(setup.replace("trial = NULL;", "trial = NULL;\n    if (simulation) trial = simulation;"))
print("    status = attempt(input, &ota, &prevEvidence);")
print("    if (EFI_ERROR(status)) goto FailBeforeExit;")
print(section("    if (allocated != NULL)", "    // XNU takes the watchdog"))
print("    return EFI_SUCCESS;")
print(section("FailBeforeExit:", "STATIC UNIXNU_LOADER_PROTOCOL"))
