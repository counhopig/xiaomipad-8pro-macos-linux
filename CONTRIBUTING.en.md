<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Contributing

[中文](CONTRIBUTING.md) · [Examples](docs/contributing-examples.en.md)

## Purpose and method

1. Identify affected users, steps and measurable loss. Record the tablet variant, panel, OS build and revision.
2. Compare the same tablet’s Ubuntu kernel and `sm8750-xiaomi-piano.dts`, live DT, matching HyperOS 4 firmware interface or the same stock macOS build on Mac17,11. Cite revision, file, line or DT node.
3. Use `boards/piano/board.toml`, `boards/piano/piano.dts` and `boards/piano/kc-modules.txt` to locate the first divergence and its owner. The maintenance reference is `yzddmr6/linux-sm8750@e87020348141086978e542fcd9661fbf4359e82a`. Show why shared IP references apply.
4. Separate physical limits, protocol and vendor policy. Check both BQ27Z561 gauges, SC8541 and MCA independently, or distinguish the WN8030 cover from NT36532 panel variants.

## Before writing code

1. Search README hardware status, code, patches, issues and PRs including drafts. Explain how to reuse existing interfaces.
2. Open a design issue and await agreement if evidence is missing, privilege or containment widens, non-test additions plus deletions exceed 300 lines, or more than two modules change. Count up to two parent path components per non-test file, excluding root files from module counts. Otherwise explain why on the design line.
3. Use four numbered H2s for the gap, reference and owner, mechanism and failure boundaries, and verification. Generate the plan packet with `tools/pr-check --plan PLAN.md`.

## Design rules

1. Fix the cause at the state owner and check sibling callers.
2. Source each constant, deadline, retry and threshold with units.
3. Keep one normal path. Give diagnostic, safety and recovery paths observed triggers, safe defaults and exit tests.
4. Reuse existing tools and explain lock order, IRQ teardown, DMA and SMMU lifetimes.
5. Specify supported layouts, upgrades and recovery. Migrate only recognized old state and preserve user edits.
6. Show a failing pre-fix and passing post-fix test. Give race triggers and stress counts. Compare performance before, after and against Ubuntu on the same hardware under matched conditions.

## What is not merged

Unsupported waits, weakened checks, duplicate paths, unlicensed inputs, unmeasured performance promises and unagreed scope expansions block merge.

## Self-review before opening a pull request

1. Run the base checks below. Resolve every FAIL and explain CHECK and skipped targets.
2. Use lightweight review only for one module with at most 100 changed effective non-test code lines and no new flag, timing, concurrency, IRQ, DMA, lock, power, lifecycle, ABI or security changes. Check constants, paths, memory safety, overlap and counterexamples. Otherwise obtain independent T1–T6 review in a fresh session.
3. Fill the template with evidence and gaps. Address full-review objections and claim acceptance only after ACCEPT.

## Process

Start one linear topic from current `dev`, the long-lived integration branch. Target `dev` for features (`feat/*`), fixes (`fix/*`), staged work and community PRs. Every PR needs independent review and a passing `pr-check`.

`main` remains the GitHub default branch and the stable trunk for verified releases. Never merge individual stages or unverified driver changes directly into `main`. Only emergency `hotfix/*` PRs may bypass `dev`. Backport them to `dev` promptly.

Set the base to match the PR target. For routine work use `origin/dev` in direct clones or `upstream/dev` in forks. Keep the body and packets outside the checkout.

```sh
export PYTHONDONTWRITEBYTECODE=1
base=origin/dev
git diff --check "$base"...HEAD
python3 tools/check-docs.py --release
git show "$base:tools/pr-check" | python3 - --base "$base" --pr-body "$BODY"
python3 tools/pr-check --base "$base" --review --pr-body "$BODY" > "$PACKET"
```

For both `main` and `dev`, PRs on opened, synchronize, reopened and edited check the PR head and body using the base checker with a head fallback. Pushes use the current script and previous SHA (fallback HEAD~1) without a body. Each commit selects relevant tests from its own manifest. Missing inputs yield NOTE. Review mode uses base rules and examples to assemble a packet with CHECK observations. It skips host tests and body validation. Obtain permission and redact before sharing. Run `tools/check-docs.py --release` separately. Automation cannot grant design agreement, independent acceptance, release clearance or permission to operate a device.

### Release documentation

Before promoting `dev` to `main` for release, pass integrated checks and validate on real `piano` hardware. In addition to running `tools/check-docs.py --release`, review all documentation. Fill gaps in facts, limitations and links, consolidate overlapping text while preserving inbound anchors, remove obsolete or superseded sections and keep Chinese and English aligned.

PianoStatus fetches raw `CHANGELOG.md` then `CHANGELOG.en.md` from `main` regardless of locale. Coordinate publication with asset availability. In the same release change, set numeric `VERSION` and add one visible, unique `## X.Y.Z` with a nonempty body in each language. Use a nonzero major, keep history and stay within 1 MiB and 512 indexed sections per file. Preserve `docs/INSTALL.md#升级` and `docs/INSTALL.en.md#upgrade`. Match the exact commit, canonical `vX.Y.Z` tag, manifests and artifacts. Rebuild if the commit changes. An RC label does not select a separate update channel.

Both files have at least ten stable headings with nonzero major versions, so the eight-entry branch in `userland/menubar/tests/changelog_test.c` is already skipped. Derive test versions from `VERSION` and use both real logs. Expect an update for the previous stable release and this version’s `-rc1`. Expect “current” for the release itself and “ahead” for the next patch. Make each translation missing or stale in turn and check selection of the newest available log with a partial warning. Record device, build, route and gaps separately from host tests.

### Naming

Preserve shipped ABI. Use Sm8750 or Adreno830 for SoC code and descriptive board-local names in existing directories. Avoid new `Piano`, `piano-` and `piano_` prefixes on files, directories, classes, namespaces and JSON definitions under non-imported `drivers/`, `userland/` and `firmware/`. External CLI names are separate.

### Hard rules

1. Preserve tests, warnings and policy. A local series above 40 effective non-test code lines needs a recognized test change. Keep `-Wframe-larger-than=2048` with `-Werror` across all kexts, including platform and camera. A frame check alone cannot establish safe call-chain depth.
2. No merges or fixup chains. Verify each commit separately. Use English ASCII `area: summary` with lowercase area, up to 80 characters and no final period. Explain why in the body. Above 20 non-test lines, trailers alone are insufficient.
3. Commit under your identity. Disclose permitted AI tools, models and scope in external PRs. Genuine `Co-Authored-By:` credit may follow upstream convention. Never forge Signed-off-by, Tested-by or Reviewed-by. Project policy under the terms below excludes Anthropic and Claude.

### Sources, data and storage

1. Preserve authors, source and rights. Put SPDX within five lines or use a .license sidecar, required for binaries. Reserve Origin for imports confined to ORIGIN.toml trees and allowed supporting paths. Separate local changes and check GPL and NOTICE gates.
2. Under [LICENSE](LICENSE), marked originals and otherwise unlicensed standalone originals by counhopig use `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1`. Combined releases must satisfy every applicable condition including noncommercial use and No Capture. Inherited file SPDX or sidecar terms take precedence.
3. Keep stock data local or on-device. Submit extraction methods and rights evidence. Owners may verify firmware and backup digests locally. Reproduce keyless. Never open, read, copy, paste, hash, collect, submit or upload a private MiPPS header. Keep keyed caches, objects, KCs, BOOT.BIN, full install bundles, Apple assets, device data, backups and full logs private. Share only [minimal redacted excerpts](SECURITY.en.md). Review provenance, rights, notices and source provision for each of the six [Option A](docs/BUILD.en.md#option-a-public-components) files and the separate installer image and manifest. Additional redistribution requires permission and maintainer review. Agents and reviewers must use isolated keyless inputs. Private owner builds may automatically read and hash local key material. Report only sanitized Goodix status. Never collect, upload or share the TA, init payloads, calibration files, fingerprint templates or databases, or raw diagnostics.
4. Nonpersistent builds disable store writes. Persistent NativeUfs writes only within the validated macos APFS range, even from RAM. Host inspect is read-only. Host `tools/install install` stops at preview for fresh installs and reinstalls. The tablet RAM installer lets the owner hold to confirm writes. Assistants must stop at preview and never confirm for the owner. Device authorization must name the target and operation. Host update can write the ESP, replace System/Preboot beside the existing system across builds, trial and rewrite boot_a as needed and mark the LUN4 slot. Legacy resume needs matching device, bundle, GPT, state and transfer prefix. Destructive restore requires separate approval and a backup. See [installation](docs/INSTALL.en.md).
