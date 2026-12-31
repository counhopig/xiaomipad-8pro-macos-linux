<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 小米平板 8 Pro（piano）恢复原厂 HyperOS

[English](RESTORE-ANDROID.en.md)

**两种恢复方式都会清空数据。** 把所有系统的个人文件、原厂 GPT 和启动镜像另存到平板之外。GPT 备份无法恢复文件。引导程序须保持解锁。以下流程尚未经过真机验证。

## 优先使用安装器

先按[准备](INSTALL.md#准备)核对本机机外原厂备份、增量版本完全一致、OTA 已完全合并和 A 槽健康。任一不明即停，不得强切 A 或回锁。优先用平板恢复或主机只读预览，逐项复核 GPT 和镜像后单独授权擦除。每次模式变化都要重新确认设备、序列号和槽位。两条路径都须完成文末启动核验。

## 手动恢复已知的自定义布局

仅限机主操作，例如安装器备份目录不可用，但另存的原厂记录和镜像仍然完整。先查清并解决安装器拒绝恢复的原因。动手前核对 piano 的区域、准确版本、原厂 `init_boot_a`、`vendor_boot_a` 和各槽对应的原厂启动镜像。缺少依据时请联系小米售后。修改 GPT 前须确认已有经该设备验证的完整恢复及擦除流程，否则停下。

### 确认并备份 LUN0

在**平板上**用可信的 RAM Linux 或 Recovery，以 root 身份操作，先卸载相关文件系统并关闭交换空间。严禁在主机执行本节命令。对照原厂记录和[主板清单](../boards/piano/board.toml)，核实内置 UFS LUN0 的磁盘 GUID、容量、4096 字节逻辑扇区及受保护分区前缀，设备路径须为 `/dev/sda`。绝不修改启动盘 `/dev/sde` 的 GPT。去掉注释前先用现场分区号替换 `USERDATA_NUMBER`，备份路径必须尚不存在。

```sh
lsblk -o NAME,SIZE,LOG-SEC,PARTLABEL,MOUNTPOINTS
sgdisk -p /dev/sda
sgdisk -v /dev/sda
sgdisk --backup=/tmp/piano-before.bin /dev/sda
# sgdisk -i USERDATA_NUMBER /dev/sda
```

备份文件名不能与已有文件重名。将二进制备份和表格输出复制到平板之外并校验。遇到警告或不符立即停下。用 `-i` 逐项检查尾部分区。**绝不照抄其他分区表的编号。** 核对原厂 `userdata` 的编号、起始 LBA、准确名称、完整类型 GUID（Partition GUID code）、独立的分区唯一 GUID 和十六进制属性。结束位置取当前磁盘的最后可用 LBA。

### 只重建尾部

除重建 `userdata` 外，不得删除或修改任何原厂分区。严禁动 `super`、`persist`、`modemst*`、`fsg`、`abl`、`vbmeta*`、`dtbo*`。只能删除物理位置在 `userdata` 之后、符合[支持布局](../tools/installer/layout.py)且确认由本项目创建的分区，可能包括 `linux_rootfs`、`linux_data`、`macos_esp`、`macos_nvram` 和 `macos`。发现未知分区就停止。

下面是模板。用核对过的本机记录替换所有占位符。按起始 LBA 从大到小，为每个确认的自定义分区各写一个 `--delete=<custom-number>`。所有操作合在一次调用中。

```text
sgdisk --pretend --set-alignment=1 \
  --delete=<custom-number> \
  --delete=<U> --new=<U>:<original-start>:<last-usable> \
  --change-name=<U>:userdata --typecode=<U>:<type-guid> \
  --partition-guid=<U>:<unique-guid> '--attributes=<U>:=:0x<flags>' \
  --print --verify /dev/sda
```

所有 U 均为本机 `userdata` 的同一编号。逐项核对 [sgdisk 预览](https://manpages.debian.org/bookworm/gdisk/sgdisk.8.en.html)与目标原厂布局。仅当预览无误且机主明确决定擦除时，去掉 `--pretend` 再执行一次。重新运行 `sgdisk -v /dev/sda`、`sgdisk -p /dev/sda` 和之前的 `-i`，确认无错误、受保护前缀未变、`userdata` 身份准确且已扩至盘尾。失败时保留备份，先求助，不要重启或格式化。

### 恢复原厂启动并清空数据

返回已解锁的引导加载程序 Fastboot。用 `fastboot devices` 重新识别设备，以实际序列号设置 `SERIAL`。重做准备中的全部查询，要求 `piano`、已解锁、`is-userspace=no`、当前 A 可启动、成功且重试数有效。失败立即停止。

仅在机主有针对该设备验证过的恢复流程并另行授权擦除时，才按该流程恢复与版本匹配的原厂 `boot_a` 并清空数据。确认 `init_boot_a` 和 `vendor_boot_a` 为原厂，B 保持自己的原厂版本。禁止复制 A 到 B。否则交小米售后。外部 Fastboot `-w` 的擦除范围不能视作项目显式擦除 `userdata` 和 `metadata` 的等价操作。

刷写清除成功标记。完成原厂设置，核实 ADB 目标及 `ro.boot.slot_suffix=_a`、`sys.boot_completed=1`、`ro.build.version.incremental` 与备份版本一致。检查容量，再返回引导加载程序 Fastboot 复查目标、A 槽可启动、`slot-successful:a=yes` 和重试数。未通过前不要反复启动。
