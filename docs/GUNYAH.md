<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# 在 Gunyah 上运行 Alpine Linux 与 Docker

[English](GUNYAH.en.md)

以下步骤针对 main 分支，尚未在平板上验证。piano 的 macOS 端需另备 `gh-nat` 和带 `com.apple.security.hypervisor` 权限的 `gh-linux`，后者通过 `Sm8750Gunyah` 启动客体。

## 在 Linux 上离线构建

在一次性 arm64 Linux 环境中以 root 从仓库根目录执行。只用可信输入。准备 Python 3.11+、GNU tar、LLVM 21.1.8、内核构建工具、cpio 和 e2fsprogs。把 `yzddmr6/linux-sm8750` 的 `e87020348141086978e542fcd9661fbf4359e82a`（7.4.0-rc2）解包到 `linux-sm8750/`。

准备静态 arm64 BusyBox（含 `switch_root`）、单行 Ed25519 公钥、Alpine 3.22 aarch64 minirootfs 和匹配的签名 APK 仓库快照（tar.gz 内含 `main/aarch64/`、`community/aarch64/` 的索引、软件包及依赖）。将两个压缩包各自的可信 SHA-256 值填入下面对应的环境变量。仅需 Alpine 时删去 `--docker`。

~~~sh
guest=userland/virt/guest
python3 "$guest/kernel-oci.py" --src linux-sm8750 --out kernel
(cd kernel && sha256sum -c SHA256SUMS)
bash "$guest/alpine-vm.sh" --minirootfs alpine.tar.gz --sha256 "$ALPINE_SHA256" \
  --apk-cache apk.tar.gz --apk-sha256 "$APK_SHA256" --busybox busybox \
  --ssh-pubkey dev.pub --out vm --docker
(cd vm && sha256sum -c SHA256SUMS)
~~~

使用新输出目录。`kernel-oci.py` 在源码树外构建，核对清理后的源码摘要，将 `oci-7.4.fragment` 合入 tinyconfig，校验内建配置及 arm64 Image。`alpine-vm.sh` 通过离线 apk 安装软件包，启用 Docker 时核对相关版本锁定值，并在 `vm/versions` 记录版本。

## 在 macOS 上启动

将 `kernel/arch/arm64/boot/Image`、`vm/initramfs-switchroot.gz` 和 `vm/alpine.ext4` 复制到 macOS 上两个程序所在的目录。在该目录运行以下命令。磁盘写入会保留，每次只让一个客体使用该文件。

~~~sh
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4
~~~

仅当标准输入和输出共用同一前台终端时，才可将 `--console` 换成 `--raw-console`。此时 Ctrl-C 传给来宾。要从外部停止虚拟机，可向 `gh-linux` 发送 SIGTERM。挂断、输入结束和作业控制信号也会停止虚拟机。SIGSTOP 和 SIGKILL 会阻止清理，必要时运行 `stty sane`。

- `--cpus` 可选 1、2 或 4（默认 1）。`--mem-mb` 接受 512 至 2048 之间的偶数 MiB（默认 512）。
- `gh-linux` 自动写入设备树的 `/chosen/rng-seed`（32 字节随机数）和 `/chosen/piano,utc-seconds`（宿主机 Unix 时间）。早期用户空间用有效时间校时，默认将 `/dev/vda` 挂为可写 ext4，再用 `switch_root` 让 Alpine 的 `/sbin/init` 接管 PID 1。只读的 `--disk` 无法启动此镜像。
- 要使用只读项目盘，在 `alpine-vm.sh` 命令前加上 `PIANO_SEED_RO=1`，并确保 BusyBox 包含 `stat` 和 `ls`。配套使用生成的 initramfs 和根盘镜像。在 Linux 上用 `mke2fs -t ext4 -d project/ project.ext4 256M` 从可信的暂存目录创建新镜像。将干净且未挂载的镜像复制到 macOS，运行期间不要改动。
- 在 `--disk-rw alpine.ext4` 后追加一次 `--seed-ro project.ext4`。使用独立的普通文件（512 B 至 1 TiB，大小为 512 B 的整数倍，不能是符号链接或根盘别名）。当 `/chosen/piano,seed-ro` 为字符串 `1` 时，早期用户空间按序列号（`piano-gh-linux` 和 `piano-gh-seed`）识别可写根盘和只读项目盘，核对两者的读写模式，再用 `ro,noload,nodev,nosuid,noexec` 将项目盘挂载到 `/mnt/project`。
- 追加一次 `--share-ro <host_dir>`，通过只读 `9P2000.L` 共享受控的宿主目录。配合支持 `PIANO_SHARE_RO=1` 的客户机镜像，当 `/chosen/piano,share-ro` 为字符串 `1` 时，将标签 `host` 挂载到 `/mnt/share`。槽位 4（MMIO `0x0a004000`、SPI 20、RM 门铃 14）可与 `--seed-ro` 同时使用。宿主启动时解析指定路径。目录树中不要放置敏感文件或挂载别名，运行期间避免并发写入。客户机遍历时拒绝符号链接。

`gh-nat` 在非特权用户态提供 IPv4 DHCP、UDP、DNS 和 TCP NAT，并自动传入 `--net-fd`。没有 `--net` 开关。每条 `--forward host_port:guest_port` 仅监听 `127.0.0.1` 上的 TCP 端口，参数中不写地址。最多 16 条，端口范围 1–65535，主机端口不可重复。不提供宿主机二层网桥或 virtio-fs 目录共享。

在另一个 macOS 终端执行 `ssh -p 2222 dev@127.0.0.1`，接受主机密钥前与控制台显示的 Ed25519 指纹核对。SSH 只允许 `dev` 使用公钥，禁用密码和 root 登录。

启用 `--docker` 后，OpenRC 启动 rootful Docker，使用 ext4 上的 `overlay2`、统一的 cgroup2（`cgroupfs`）和 `iptables-nft`。守护进程仅监听客体的 `/var/run/docker.sock`。`dev` 不获 Docker 权限。已有客体管理员权限时可运行 `piano-docker-check` 验证配置。

要通过 macOS 回环接口访问 HTTP 服务，在 `--` 前再加一条 `--forward 8080:8080`。选用在 80 端口提供服务的可信 arm64 镜像，以客体管理员身份运行 `docker run -p 10.0.2.15:8080:80 IMAGE`，将服务发布到客体的 DHCP 地址。在 macOS 上访问 `127.0.0.1:8080`。
