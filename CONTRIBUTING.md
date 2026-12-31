<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 参与贡献

[English](CONTRIBUTING.en.md) · [示例](docs/contributing-examples.md)

## 目的与方法

1. 说明受影响的用户、复现步骤和可测损失，注明平板版本、面板、系统与源码提交。
2. 对照同机 Ubuntu 的内核和 `sm8750-xiaomi-piano.dts`、实机 DT、对应 HyperOS 4 固件接口或同版本原厂 Mac17,11 行为。给出提交、文件、行号或 DT 节点。
3. 从 `boards/piano/board.toml`、`boards/piano/piano.dts` 和 `boards/piano/kc-modules.txt` 找到第一次偏离与负责模块。`yzddmr6/linux-sm8750@e87020348141086978e542fcd9661fbf4359e82a` 是维护系统参照。通用 IP 资料须证明适用。
4. 区分物理限制、协议和厂商策略。例如分别验证双 BQ27Z561、SC8541 与 MCA，或 WN8030 键盘和 NT36532 面板变体。

## 动手之前

1. 搜索 README 硬件状态、代码、补丁、议题与全部 PR，含草稿。说明如何复用已有接口。
2. 缺少证据、扩大权限或隔离边界、非测试增删合计超过 300 行或涉及超过两个模块时，先开设计议题并等达成一致。模块按非测试文件前两级父路径计算，根文件不单计。其余情况在设计行写明理由。
3. 用四个编号二级标题写清缺口、参照和归属、机制和失败边界、验证。用 `tools/pr-check --plan PLAN.md` 生成评审材料。

## 设计规则

1. 在拥有状态的模块修复根因，检查同类调用。
2. 每个常数、时限、重试和阈值都要有精确出处和单位。
3. 保持单一正常路径。诊断、安全和恢复路径要有实测触发条件、安全默认值和退出测试。
4. 复用已有工具，解释锁序、中断退出、DMA 和 SMMU 映射寿命。
5. 清楚列出支持的布局、升级与恢复边界。只迁移可识别的旧状态，保护用户修改。
6. 用修复前失败、修复后通过的测试证明行为。竞态要有确定性触发与压力轮数，性能对比需同条件的前后及同机 Ubuntu 数据。

## 不合并的情形

不接受无依据延时、绕过验证、复制已有路径、无授权数据、无证据的性能承诺或未获同意的范围扩张。

## 提交前自审

1. 执行下方基线检查，处理所有 FAIL 并解释每条 CHECK 和跳过项。
2. 仅单模块、非测试有效代码增删至多 100 行且不涉及新开关、定时、并发、中断、DMA、锁、电源、生命周期、ABI 或安全时可简审，核对常数、路径、内存安全、重叠与反例。其余须用独立新会话复核 T1–T6。
3. 按模板填实证和未测项。完整评审列出异议与处理，未得 ACCEPT 前不得声称通过。

## 流程

从最新的长期集成分支 `dev` 开单主题线性分支。功能（`feat/*`）、修复（`fix/*`）、分阶段开发和社区贡献的 PR 都指向 `dev`。所有 PR 均须通过独立评审和 `pr-check`。

`main` 仍是 GitHub 默认展示分支，也是只发布已验证版本的稳定主干。禁止将零散的阶段性改动或未经验证的驱动改动直接合入 `main`。仅紧急修复 `hotfix/*` 可直接向 `main` 提 PR，合入后须尽快回移到 `dev`。

基线须与 PR 目标一致。日常开发直接检出用 `origin/dev`，派生仓库用 `upstream/dev`。正文与材料放在工作区外。

```sh
export PYTHONDONTWRITEBYTECODE=1
base=origin/dev
git diff --check "$base"...HEAD
python3 tools/check-docs.py --release
git show "$base:tools/pr-check" | python3 - --base "$base" --pr-body "$BODY"
python3 tools/pr-check --base "$base" --review --pr-body "$BODY" > "$PACKET"
```

针对 `main` 和 `dev` 的 PR 在 opened、synchronize、reopened、edited 时检查 PR 头与正文，优先基线检查器，取不到才回退。推送用当前脚本与推送前 SHA（回退 HEAD~1），不带正文。每个提交按自己的清单运行相关测试，缺输入记 NOTE。评审模式读取基线规则和示例，只生成含 CHECK 的材料，不验证正文也不跑宿主测试。分享前获授权并脱敏。发布文档另跑 `tools/check-docs.py --release`。自动检查不能替代设计共识、独立评审、发布复核或设备操作授权。

### 发布文档

发布前，`dev` 合入 `main` 须通过集成检查和 `piano` 实机验证。除运行 `tools/check-docs.py --release` 外，还须全面审阅文档。补齐事实、适用边界和链接，合并重复内容并保留已有链接指向的锚点，删除过时或已被取代的章节，保持中英文一致。

无论界面语言，PianoStatus 都从 `main` 依次读取原始 `CHANGELOG.md` 和 `CHANGELOG.en.md`。等发布资产就绪再同步公开版本。在同一发布变更中设置数字版 `VERSION`，两份日志各加唯一可见的 `## X.Y.Z` 和非空正文。主版本不能为零，保留历史，每份不超过 1 MiB、512 个索引章节。保留 `docs/INSTALL.md#升级` 和 `docs/INSTALL.en.md#upgrade`。精确提交、规范标签 `vX.Y.Z`、清单和产物须一致。提交改变后重新构建。RC 标签不会切换到单独的更新通道。

两份日志已有至少十个主版本非零的正式标题，`userland/menubar/tests/changelog_test.c` 的八条目分支已跳过。用真实双语日志，以 `VERSION` 为基准生成测试版本。上一正式版和本版 `-rc1` 应提示更新，本版应显示当前，下一补丁版应显示超前。轮流模拟每种译文缺失或单侧陈旧，确认选中最新可用日志并提示不完整。设备、构建、路径和缺口与主机测试分开记录。

### 分层命名规范

保留已发布 ABI。SoC 层用 Sm8750 或 Adreno830，板级文件在已有目录使用描述性名称。非导入的 `drivers/`、`userland/`、`firmware/` 下新增文件、目录、类、命名空间及 JSON 定义避免 `Piano`、`piano-`、`piano_` 前缀。外部命令名另计。

### 硬性规则

1. 不削弱测试、警告或策略。超过 40 行非测试有效代码的本地系列需被识别的测试变更。全部 kext（含平台、相机）保留 `-Wframe-larger-than=2048` 与 `-Werror`。逐函数栈帧检查不能证明整个调用链的栈深安全。
2. 不合并分支、不堆修补提交。每个提交独立可验证。英文 ASCII 标题 `area: summary`，小写领域，至多 80 字符，末尾无句点。正文说明原因，超过 20 行非测试改动时不能仅有尾注。
3. 用本人身份。外部 PR 披露获准 AI 工具、模型与范围，可按上游惯例保留真实 `Co-Authored-By:`。严禁伪造 Signed-off-by、Tested-by、Reviewed-by。依下述许可的项目规则，排除 Anthropic 和 Claude。

### 来源、数据与存储

1. 保留来源、作者和许可。新文件前五行写 SPDX 或配套 .license，二进制用后者。Origin 仅用于 ORIGIN.toml 树及获准配套路径的纯导入，另列本地修改。核对 GPL 与 NOTICE 门禁。
2. 依 [LICENSE](LICENSE)，指定原创与无其他许可的独立原创采用 `PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1`。组合发布须同时满足全部适用条件，包括非商业和禁止捕获。上游逐文件 SPDX 或配套声明优先。
3. 原厂数据留在本机或设备，提交提取方法和授权来源。机主可在本机核验固件及备份摘要。公开复现不带密钥，禁止打开、读取、复制、粘贴、散列、收集、提交或上传 MiPPS 私有头文件。含密钥缓存、对象、KC、BOOT.BIN、完整安装包、Apple 载荷、单机数据、备份和完整日志均保密。只分享[最小脱敏摘录](SECURITY.md)。[Option A](docs/BUILD.md#option-a-公开组件) 的六个文件与独立安装镜像和清单须逐项复核来源、许可、声明和源码提供。新增分发需明确许可和维护者复核。代理和评审仅用隔离的无密钥输入。机主私有构建可能自动读取本地密钥并计算摘要。Goodix 仅报脱敏状态。禁止收集、上传或分享 TA、初始化载荷、校准文件、指纹模板或数据库及原始诊断。
4. 非持久构建禁写，持久 NativeUfs 只写已核实的 macos APFS 范围，RAM 启动也可能写入。主机 inspect 只读，`tools/install install` 新装与重装只预览。平板 RAM 安装器允许机主长按确认后写盘。助手须在预览处停止，不得代为确认。设备授权须明确目标和具体操作。主机 update 可写 ESP、并排替换跨构建的 System/Preboot、按需试启动并重写 boot_a 和更新 LUN4 槽位。旧 resume 须验证同设备、包、GPT、状态和传输前缀。restore-android 擦除需独立授权与备份。详见[安装](docs/INSTALL.md)。
