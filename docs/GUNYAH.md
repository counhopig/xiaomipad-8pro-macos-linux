<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 在 Gunyah 上运行 Alpine Linux 与 Docker

[English](GUNYAH.en.md)

以下流程最初按 `dev`（`20102d4f`）编写。[更新日志](../CHANGELOG.md)记录了此前在 `f51fb109` 上 Stage 16 只读共享的实机验证，当前版本的完整流程仍待平板复测。

[随包的 `piano-virt`](ARCHITECTURE.md#gunyah-客体) 使用 vmnet，支持[只读探测 `--probe`](BUILD.md#输入)。本指南要求在运行 macOS 的 piano 上另备 `gh-nat` 和 `gh-linux`。非 root 任务可打开 `Sm8750Gunyah` 的类型 1 客户端。驱动检查调用任务，因此 `gh-linux` 须具备 `com.apple.security.hypervisor` 权限。

## 在 Linux 上离线构建

在一次性 arm64 Linux 环境中以 root 从仓库根目录执行。只用可信输入。准备 Python 3.11+、GNU tar、LLVM 21.1.8、内核构建工具、cpio 和 e2fsprogs。把 `yzddmr6/linux-sm8750` 的 `e87020348141086978e542fcd9661fbf4359e82a`（7.4.0-rc2）解包到 `linux-sm8750/`。

准备静态 arm64 BusyBox（含 `switch_root`）、单行 Ed25519 公钥、Alpine 3.22 aarch64 minirootfs 和匹配的签名 APK 仓库快照（tar.gz 内含 `main/aarch64/`、`community/aarch64/` 的索引、软件包及依赖）。将两个压缩包各自的可信 SHA-256 值填入下面对应的环境变量。仅需 Alpine 时删去 `--docker`。

~~~sh
guest=userland/virt/guest
python3 "$guest/kernel-oci.py" --src linux-sm8750 --out guest-kernel
(cd guest-kernel && sha256sum -c SHA256SUMS)
bash "$guest/alpine-vm.sh" --minirootfs alpine.tar.gz --sha256 "$ALPINE_SHA256" \
  --apk-cache apk.tar.gz --apk-sha256 "$APK_SHA256" --busybox busybox \
  --ssh-pubkey dev.pub --out vm --docker
(cd vm && sha256sum -c SHA256SUMS)
~~~

`guest-kernel/` 须在 `linux-sm8750/` 之外，且尚不存在或为空。Alpine 输出目录 `vm/` 必须尚不存在。`kernel-oci.py` 在源码树外构建，核对清理后的源码摘要，将 `oci-7.4.fragment` 合入 tinyconfig，校验内建配置及 arm64 Image。`alpine-vm.sh` 通过离线 apk 安装软件包，启用 Docker 时核对相关版本锁定值，并在 `vm/versions` 记录版本。

## 在 macOS 上启动

将 `guest-kernel/arch/arm64/boot/Image`、`vm/initramfs-switchroot.gz` 和 `vm/alpine.ext4` 复制到 macOS 上两个程序所在的目录。在该目录运行以下命令。磁盘写入会保留，每次只让一个客体使用该文件。

~~~sh
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4
~~~

仅当标准输入和输出共用同一前台终端时，才可将 `--console` 换成 `--raw-console`。此时 Ctrl-C 传给来宾。要从外部停止虚拟机，可向 `gh-linux` 发送 SIGTERM。挂断、输入结束和作业控制信号也会停止虚拟机。SIGSTOP 和 SIGKILL 会阻止清理，必要时运行 `stty sane`。

- `--cpus` 可选 1、2 或 4（默认 1）。`--mem-mb` 接受 512 至 2048 之间的偶数 MiB（默认 512）。若出现 `Create NoMemory`，请等宿主内存压力下降或调低 `--mem-mb`。
- `gh-linux` 自动写入设备树的 `/chosen/rng-seed`（32 字节随机数）和 `/chosen/piano,utc-seconds`（宿主机 Unix 时间）。早期用户空间用有效时间校时，默认将 `/dev/vda` 挂为可写 ext4，再用 `switch_root` 让 Alpine 的 `/sbin/init` 接管 PID 1。只读的 `--disk` 无法启动此镜像。
- 向 `alpine-vm.sh` 传入 `--strict-blk-serial` 后，必须找到可写的 `piano-gh-linux` 根盘，探测顺序不限。若构建时设定 `PIANO_SEED_RO=1`，还必须找到只读的 `piano-gh-seed` 项目盘。initramfs 内的 `/piano,strict-blk-serial` 标记独立于 chosen 属性决定所需磁盘。缺盘等待十秒后超时，遇到未知或重复序列号、读写模式错误、标记无效或挂载源不符时停止启动。同时省略此选项和 `--data-disk` 保留原有探测行为。
- 仅使用项目盘时，在 Alpine 构建命令前加 `PIANO_SEED_RO=1`。配套使用生成的 initramfs 和根盘镜像，按下例准备 `project.ext4`。
- 在 `--disk-rw alpine.ext4` 后追加一次 `--seed-ro project.ext4`。使用独立的普通文件（512 B 至 1 TiB，大小为 512 B 的整数倍，不能是符号链接或根盘别名）。当 `/chosen/piano,seed-ro` 为字符串 `1` 时，早期用户空间按序列号（`piano-gh-linux` 和 `piano-gh-seed`）识别可写根盘和只读项目盘，核对两者的读写模式，再用 `ro,noload,nodev,nosuid,noexec` 将项目盘挂载到 `/mnt/project`。
- 追加一次 `--share-ro <host_dir>`，通过只读 `9P2000.L` 共享受控的宿主目录。配合支持 `PIANO_SHARE_RO=1` 的客户机镜像，当 `/chosen/piano,share-ro` 为字符串 `1` 时，将标签 `host` 挂载到 `/mnt/share`。槽位 4（MMIO `0x0a004000`、SPI 20、RM 门铃 14）可与 `--seed-ro` 同时使用。宿主启动时解析指定路径。目录树中不要放置敏感文件或挂载别名，运行期间避免并发写入。客户机遍历时拒绝符号链接。

`gh-nat` 在非特权用户态提供 IPv4 DHCP、UDP、DNS 和 TCP NAT，并自动传入 `--net-fd`。没有 `--net` 开关。每条 `--forward host_port:guest_port` 仅监听 `127.0.0.1` 上的 TCP 端口，参数中不写地址。最多 16 条，端口范围 1–65535，主机端口不可重复。不提供宿主机二层网桥或 virtio-fs 目录共享。

在另一个 macOS 终端执行 `ssh -p 2222 dev@127.0.0.1`，接受主机密钥前与控制台显示的 Ed25519 指纹核对。默认 SSH 只允许 `dev` 使用公钥，禁用密码和 root 登录。

启用 `--docker` 后，OpenRC 启动 rootful Docker，使用 ext4 上的 `overlay2`、统一的 cgroup2（`cgroupfs`）和 `iptables-nft`。守护进程仅监听客体的 `/var/run/docker.sock`。`dev` 不获 Docker 权限。已有客体管理员权限时可运行 `piano-docker-check` 验证配置。

如需从 macOS 访问 Docker，构建镜像时在 `--docker` 之外加上 `--docker-ssh-pubkey docker.pub`，提供单独的单行 Ed25519 公钥。私钥留在 Mac 上并加载到 SSH agent。按上例通过 `gh-nat --forward 2222:22` 启动 `gh-linux`，先核对主机指纹。

仅启用此选项才会创建 `docker-ssh`。SSH 仅允许公钥认证，强制执行 `/usr/bin/docker system dial-stdio`，禁用 shell 会话、PTY 和转发。**持有此密钥等同于拥有客体 root 权限。** 该账号属于 `docker` 组，可通过 Unix 套接字控制客体。Docker 不开放 TCP 监听。在 macOS 上使用 Docker CLI 执行以下命令

~~~sh
DOCKER_HOST=ssh://docker-ssh@127.0.0.1:2222 docker version
~~~

要通过 macOS 回环接口访问 HTTP 服务，在 `--` 前再加一条 `--forward 8080:8080`。选用在 80 端口提供服务的可信 arm64 镜像，以客体管理员身份运行 `docker run -p 10.0.2.15:8080:80 IMAGE`，将服务发布到客体的 DHCP 地址。在 macOS 上访问 `127.0.0.1:8080`。

## 持久化数据盘

在上面的 `alpine-vm.sh` 构建命令中加上 `--data-disk`，自动启用严格序列号探测。搭配 `--docker` 时，PID 1 先将数据盘挂载到 `/var/lib/docker`，再交给 Alpine，由 OpenRC 启动 Docker。未启用 Docker 时挂载到 `/mnt/data`。根盘和 initramfs 必须配套使用，旧版 initramfs 可能把数据盘误当成根盘。

在 Linux 空目录中一次性创建**新**镜像。

~~~sh
mke2fs -t ext4 data.ext4 8G
~~~

将未挂载的镜像复制到 macOS 的虚拟机文件目录。使用独立的可写普通文件（512 B 至 1 TiB，大小为 512 B 的整数倍，不能是符号链接，也不能与内核、initramfs、根盘或项目盘指向同一文件）。

~~~sh
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4 --data-disk data.ext4
~~~

除根盘和构建时要求的项目盘外，initramfs 必须找到唯一的 `piano-gh-data`，且 `ro=0`。启动时绝不格式化数据盘。缺盘、序列号重复、模式错误、ext4 挂载失败、挂载源或标志不符都会停止启动。正常关机后，重建配套根盘和 initramfs 时复用原数据文件，即可保留 Docker 镜像、容器和本地卷。请保留备份，每次只供一台虚拟机使用。

包含槽 5（MMIO `0x0a005000`、SPI 21、TX 门铃 15）的六设备配置仍待在 SM8750 资源管理器上进行实机验证（此前追踪基线为 `f51fb109`）。

## Stage 16 只读共享与项目盘

在 Linux 上复用前述输入和内核，准备可信的 `project/` 目录，确保 `project.ext4` 与 `vm-ro/` 尚不存在。任一功能（包括仅共享目录）都要求 BusyBox 包含 `stat` 和 `ls`。仅共享时保留 `PIANO_SHARE_RO=1`，省略 `PIANO_SEED_RO=1`，跳过项目盘制作和复制，并去掉下方的 `--seed-ro project.ext4`。

~~~sh
PIANO_SEED_RO=1 PIANO_SHARE_RO=1 bash userland/virt/guest/alpine-vm.sh \
  --minirootfs alpine.tar.gz --sha256 "$ALPINE_SHA256" \
  --apk-cache apk.tar.gz --apk-sha256 "$APK_SHA256" --busybox busybox \
  --ssh-pubkey dev.pub --out vm-ro --docker
(cd vm-ro && sha256sum -c SHA256SUMS)
mke2fs -t ext4 -d project/ project.ext4 256M
~~~

将 `guest-kernel/arch/arm64/boot/Image`、`vm-ro/initramfs-switchroot.gz`、`vm-ro/alpine.ext4` 和干净且未挂载的 `project.ext4` 复制到 macOS 上存放两个启动程序的新目录。保持项目盘不变。在该目录中创建新的共享目录并启动一个客体。

~~~sh
mkdir "$HOME/guest-export" &&
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4 \
  --seed-ro project.ext4 --share-ro "$HOME/guest-export"
~~~

在 Alpine 中核对实际挂载。

~~~sh
grep -E ' /mnt/(project|share) ' /proc/mounts
~~~

`/mnt/share` 应挂载 `host`（9p），`/mnt/project` 应挂载项目盘（ext4），两者均须有 `ro,nodev,nosuid`。项目盘另须有 `noexec`，挂载时用 `noload` 禁止日志回放。逐项核对标志，顺序可不同。

缺少挂载时先核对对应的 `/chosen` 标记。若构建时未启用相应支持，重新成套构建根盘和 initramfs。出现 `mount share` 时检查内核是否内建 VirtIO 9P。路径、权限或目录非空报错时，离线检查客体镜像。`/mnt` 和所需挂载点均须是 `root:root` 所有、权限为 `0755` 的真实目录，挂载点还须为空。
