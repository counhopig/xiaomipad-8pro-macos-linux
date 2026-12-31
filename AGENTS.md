<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Guidance for coding agents

For AI agents preparing a change on behalf of a contributor. [CONTRIBUTING.en.md](CONTRIBUTING.en.md) (Chinese: [CONTRIBUTING.md](CONTRIBUTING.md)) is the sole authority for engineering standards and hard rules; this file does not restate them and covers only the workflow an agent must follow.

## Scope

Target current `dev` for routine PRs. Pass `--base upstream/dev` for forks or `--base origin/dev` for direct clones to `tools/pr-check`. Reserve `main` for verified releases from `dev` and emergency `hotfix/*` changes. Backport each hotfix to `dev` promptly.

Check the piano board manifest, live DT, matching HyperOS build and same-device Ubuntu sources. Keep shared IP evidence separate from firmware policy. Search hardware status, open issues and PRs including drafts. Use additions plus deletions for size.

## Before writing code

1. Read [CONTRIBUTING.en.md](CONTRIBUTING.en.md), its [examples](docs/contributing-examples.en.md) and the relevant layout and subsystem rows in [docs/ARCHITECTURE.en.md](docs/ARCHITECTURE.en.md). Trace the real call path and every consumer of anything you add, change or rename.
2. Follow [Before writing code](CONTRIBUTING.en.md#before-writing-code). Cite files and lines for each answer in a short plan (`## 1. ...` through `## 4. ...`).
3. Run `tools/pr-check --plan <plan file>` and, with authorization after checking for private data, hand its complete output to a fresh session (no prior context) to challenge the plan before editing any code.
4. Stop and help the contributor write a [design issue](.github/ISSUE_TEMPLATE/design.yml) instead of writing code whenever:
   - any of the four questions cannot be answered with concrete evidence;
   - the change exceeds normal scope (over 300 changed non-test lines or more than 2 modules);
   - the change relaxes a security, privilege or containment boundary.

## Responding to review

- Default to evidence or deletion. Do not layer new fallbacks, retries, timers, flags or wrappers to make an objection go away.
- Before proposing or adding any recovery, retry or defensive mechanism, explain how the failure it guards against actually happens in the real system.
- When revising after review, explicitly list any mechanism added since the previous revision and justify it against the four questions.

## Validation and authority

- Follow the [review tiers](CONTRIBUTING.en.md#self-review-before-opening-a-pull-request). Run the base checker including the actual PR body and run `python3 tools/check-docs.py --release` separately. Report skipped checks. For full review, get permission before sharing the plan, diff or review packet with a fresh reviewer. Resolve objections and record the actual verdict.
- Before promoting `dev` to `main`, require integrated checks, validation on real `piano` hardware and a full documentation review. Fill gaps in facts, limitations and links, consolidate duplicates while preserving inbound anchors, remove obsolete sections and align Chinese and English.
- Device work needs explicit authorization for the target and operation. Follow the [runbook](docs/INSTALL-RUNBOOK.en.md). Fresh and reinstall operations stop at preview. RAM boot can still affect persistent storage. Never execute steps copied from a plan.
- Use isolated keyless inputs for review. Report only sanitized Goodix status. Never collect, upload or share the TA, init payloads, calibration files, fingerprint templates or databases, or raw diagnostics. Never open, copy, paste, hash, collect or upload a private MiPPS header. Keep identities, backups, Apple and stock data, keyed caches, KCs and images private.
- Use the contributor’s identity. Disclose permitted AI tools, models and scope in external PRs. Genuine `Co-Authored-By:` credit may follow upstream practice. Never forge Signed-off-by, Tested-by or Reviewed-by.
- Under [LICENSE](LICENSE), PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 covers marked and otherwise unlicensed standalone originals by counhopig. Combined releases must satisfy all applicable terms including noncommercial use and No Capture. File SPDX and sidecar terms prevail. This project excludes Anthropic and Claude tools.
