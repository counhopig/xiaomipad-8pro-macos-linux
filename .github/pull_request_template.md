<!-- Fill every section with evidence. 不适用时说明原因。 -->

设计 issue / Design issue: <!-- 先达成设计共识，缺证据、扩大权限或隔离边界、非测试增删超过 300 行或超过两个模块时须关联设计议题。 Link the agreed RFC for missing evidence, wider privilege or containment, over 300 non-test changed lines or more than two modules. Otherwise explain why. -->

## 现象与根因 / Symptom and root cause

<!-- 给出同机实证、版本和首次偏离处。 Cite same-device evidence, pinned piano DT or HyperOS interface and first divergence, e.g. WN8030, dual BQ27Z561 or stock Mac17,11 on the same build. -->

## 改动 / Change

<!-- 说明状态归属、单一路径、锁序、DMA 寿命和常数出处。 Explain ownership, path, lock order, DMA lifetime and constants. -->

## 自审 / Self-review

<!-- 仅单模块低风险且有效非测试改动不超过 100 行，且无新开关、定时、并发、IRQ、DMA、锁、电源、生命周期、ABI 或安全改动时可简审。其余独立复核 T1–T6 并给出实际结论。 Lightweight review requires one low-risk module, at most 100 effective changed non-test code lines and no flags, timing, concurrency, IRQ, DMA, locks, power, lifecycle, ABI or security changes. Otherwise include independent T1–T6 findings and actual verdict. -->

## 验证 / Validation

<!-- 单列基线检查与发布文档检查。给出主机和真机各自的前后证据、版本、路径、缺口与跳过项。自动检查不能替代人工评审或具体设备操作授权。 List base checks and release docs separately. Give pre/post evidence, build, route, gaps and skips separately for host and device. Checks cannot grant review acceptance or authorize a specific device operation. -->

## AI 协助 / AI assistance

<!-- 披露获准工具、模型及范围，署名须真实。 Disclose permitted tools, models and scope or None. Genuine Co-Authored-By credit is optional. Never forge Signed-off-by, Tested-by or Reviewed-by. Anthropic and Claude are excluded. -->

## 来源与许可 / Sources and licensing

<!-- 列出来源、作者、版本、许可与授权，逐文件核对 SPDX、配套声明及分发条件。仅提供脱敏摘录，不提交固件、Apple 载荷、备份、私有头文件或含密钥产物。 Cite authors, revisions and permission. PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1 applies to covered originals. Combined distributions must meet all applicable terms. File SPDX and sidecars take precedence. Use only redacted excerpts. Never supply firmware, Apple assets, device backups, secret headers or keyed outputs. -->
