<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Alpine Linux and Docker on Gunyah

[中文](GUNYAH.md)

This recipe was originally authored against `dev` (`20102d4f`). The [changelog](../CHANGELOG.en.md) records a prior Stage 16 read-only share test on hardware at `f51fb109`. The full recipe below still awaits tablet retesting on current revisions.

The [packaged `piano-virt`](ARCHITECTURE.en.md#gunyah-guests) uses vmnet and offers a [read-only `--probe`](BUILD.en.md#inputs). For this guide, supply standalone `gh-nat` and `gh-linux` on piano running macOS. A non-root task can open the `Sm8750Gunyah` type-1 client. The driver checks the calling task, so `gh-linux` must have the `com.apple.security.hypervisor` entitlement.

## Build offline on Linux

Use a disposable arm64 Linux builder with trusted inputs. Run the commands as root from the repository’s top directory. Install Python 3.11+, GNU tar, LLVM 21.1.8, kernel build tools, cpio and e2fsprogs. Unpack `yzddmr6/linux-sm8750` at `e87020348141086978e542fcd9661fbf4359e82a` (7.4.0-rc2) into `linux-sm8750/`.

Supply static arm64 BusyBox with `switch_root`, one single-line Ed25519 public key, an Alpine 3.22 aarch64 minirootfs and a matching signed APK snapshot (tar.gz with indexes, packages and dependencies under `main/aarch64/` and `community/aarch64/`). Set the two digest variables below to the trusted SHA-256 values for the respective archives. Omit `--docker` for plain Alpine.

~~~sh
guest=userland/virt/guest
python3 "$guest/kernel-oci.py" --src linux-sm8750 --out guest-kernel
(cd guest-kernel && sha256sum -c SHA256SUMS)
bash "$guest/alpine-vm.sh" --minirootfs alpine.tar.gz --sha256 "$ALPINE_SHA256" \
  --apk-cache apk.tar.gz --apk-sha256 "$APK_SHA256" --busybox busybox \
  --ssh-pubkey dev.pub --out vm --docker
(cd vm && sha256sum -c SHA256SUMS)
~~~

Use a new or empty `guest-kernel/` outside `linux-sm8750/`. The Alpine output directory `vm/` must not yet exist. Outside the source tree, `kernel-oci.py` checks the cleaned source digest, merges `oci-7.4.fragment` into tinyconfig and validates the built-in configuration and arm64 Image. `alpine-vm.sh` installs packages with offline apk, checks Docker package pins when enabled and records versions in `vm/versions`.

## Launch on macOS

Copy `guest-kernel/arch/arm64/boot/Image`, `vm/initramfs-switchroot.gz` and `vm/alpine.ext4` to the directory containing both executables on macOS. Launch from that directory. Disk writes persist, so use the file with one guest at a time.

~~~sh
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4
~~~

Replace `--console` with `--raw-console` only when stdin and stdout share the same foreground terminal. Ctrl-C goes to the guest. To stop the VM externally, send SIGTERM to `gh-linux`. Hangup, EOF and job-control signals also stop it. SIGSTOP and SIGKILL prevent cleanup. Run `stty sane` if needed.

- `--cpus` accepts 1, 2 or 4 (default 1). `--mem-mb` accepts even values from 512 through 2048 MiB (default 512). On `Create NoMemory`, wait for host memory pressure to ease or reduce `--mem-mb`.
- `gh-linux` sets the device tree properties `/chosen/rng-seed` (32 random bytes) and `/chosen/piano,utc-seconds` (host Unix time) automatically. Early userspace sets the clock from a valid timestamp, by default mounts `/dev/vda` as writable ext4 and uses `switch_root` to hand PID 1 to Alpine’s `/sbin/init`. Read-only `--disk` cannot boot this image.
- Pass `--strict-blk-serial` to `alpine-vm.sh` to require a writable `piano-gh-linux` disk regardless of probe order. With `PIANO_SEED_RO=1`, the initramfs also requires a read-only `piano-gh-seed` disk. The archive marker `/piano,strict-blk-serial` selects the layout independently of the chosen property. Missing disks time out after ten seconds. Unknown or duplicate serials, wrong modes, invalid markers and mount source mismatches stop boot. Omit both this option and `--data-disk` to retain legacy discovery.
- For a project disk alone, prefix the Alpine build with `PIANO_SEED_RO=1`. Use the matching initramfs and root image and prepare `project.ext4` as shown below.
- Append `--seed-ro project.ext4` once alongside `--disk-rw alpine.ext4`. Use a separate regular file (512 B to 1 TiB, multiple of 512 B, no symlink or root alias). With `/chosen/piano,seed-ro` set to the string `1`, early userspace identifies the writable root and read-only project by serial (`piano-gh-linux` and `piano-gh-seed`) and checks both modes. It mounts the project at `/mnt/project` with `ro,noload,nodev,nosuid,noexec`.
- Append `--share-ro <host_dir>` once to export a controlled host directory over read-only `9P2000.L`. Use a guest image with `PIANO_SHARE_RO=1` support to mount tag `host` at `/mnt/share` when `/chosen/piano,share-ro` is the string `1`. Slot 4 (MMIO `0x0a004000`, SPI 20, RM bell 14) can coexist with `--seed-ro`. The host resolves the supplied path at startup. Keep the tree free of secrets, mount aliases and concurrent writers. Guest walks reject symlinks.

Unprivileged `gh-nat` provides user-mode IPv4 DHCP, UDP, DNS and TCP NAT and supplies `--net-fd` automatically. There is no `--net` flag. Each `--forward host_port:guest_port` listens for TCP on `127.0.0.1` only. Omit the address. Use up to 16 rules with ports 1–65535 and distinct host ports. There is no raw host bridge or virtio-fs folder sharing.

In another macOS terminal run `ssh -p 2222 dev@127.0.0.1`. Compare the Ed25519 fingerprint with the guest console before accepting the host key. By default SSH allows only `dev` with public-key authentication. Passwords and root SSH login are disabled.

With `--docker`, OpenRC starts rootful Docker with `overlay2` on ext4, unified cgroup2 (`cgroupfs`) and `iptables-nft`. The daemon listens only on the guest’s `/var/run/docker.sock`. The builder grants no Docker access to `dev`. If you already have guest administrator access, run `piano-docker-check` to verify the configuration.

For optional Docker access from macOS, add `--docker-ssh-pubkey docker.pub` alongside `--docker` when building the image. Supply a separate single-line Ed25519 public key. Keep the private key on the Mac and load it into your SSH agent. Launch `gh-linux` through `gh-nat --forward 2222:22` as above and verify the host fingerprint first.

Only this option creates `docker-ssh`. SSH accepts only public keys and forces `/usr/bin/docker system dial-stdio` without a shell session, PTY or forwarding. **Treat this key as guest root.** The account belongs to the `docker` group and can control the guest through the Unix socket. Docker opens no TCP listener. With the Docker CLI on macOS, run

~~~sh
DOCKER_HOST=ssh://docker-ssh@127.0.0.1:2222 docker version
~~~

To serve HTTP on the Mac’s loopback interface, add a second `--forward 8080:8080` before `--`. For a trusted arm64 image serving port 80, run `docker run -p 10.0.2.15:8080:80 IMAGE` as a guest administrator. This publishes on the guest’s DHCP address. Connect from macOS at `127.0.0.1:8080`.

## Persistent data disk

Add `--data-disk` to the `alpine-vm.sh` build above. It enables strict discovery automatically. With `--docker`, PID 1 mounts the disk at `/var/lib/docker` before handing control to Alpine and OpenRC starts Docker. Without Docker the mountpoint is `/mnt/data`. Use the matching root and initramfs together. A legacy initramfs may mistake the data disk for the root.

On Linux, create a **new** image once in an empty directory.

~~~sh
mke2fs -t ext4 data.ext4 8G
~~~

Copy the unmounted image to macOS alongside the VM files. Use a separate writable regular file (512 B to 1 TiB, multiple of 512 B, no symlink or alias of the kernel, initramfs, root or seed).

~~~sh
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4 --data-disk data.ext4
~~~

The initramfs requires exactly one `piano-gh-data` with `ro=0` alongside the root and any required seed. It never formats the disk. A missing disk, duplicate serial, wrong mode, failed ext4 mount or incorrect source or flags stops boot. After a clean shutdown, reuse the same data file with a rebuilt matching pair to retain Docker images, containers and local volumes. Keep backups and use one VM at a time.

Live SM8750 resource manager validation remains pending for the six-device configuration with slot 5 (MMIO `0x0a005000`, SPI 21, TX doorbell 15; previously tracked on `f51fb109`).

## Stage 16 read-only share with a project disk

On Linux, reuse the inputs and kernel from above. Start with a trusted `project/` directory and absent `project.ext4` and `vm-ro/` outputs. Either feature requires BusyBox with `stat` and `ls`, including share-only builds. For share-only use, keep `PIANO_SHARE_RO=1`, omit `PIANO_SEED_RO=1`, skip the project image and drop `--seed-ro project.ext4` below.

~~~sh
PIANO_SEED_RO=1 PIANO_SHARE_RO=1 bash userland/virt/guest/alpine-vm.sh \
  --minirootfs alpine.tar.gz --sha256 "$ALPINE_SHA256" \
  --apk-cache apk.tar.gz --apk-sha256 "$APK_SHA256" --busybox busybox \
  --ssh-pubkey dev.pub --out vm-ro --docker
(cd vm-ro && sha256sum -c SHA256SUMS)
mke2fs -t ext4 -d project/ project.ext4 256M
~~~

Copy `guest-kernel/arch/arm64/boot/Image`, `vm-ro/initramfs-switchroot.gz`, `vm-ro/alpine.ext4` and the clean, unmounted `project.ext4` into a fresh macOS directory with both launchers. Keep the project image unchanged. From that directory, create a new export and launch one guest.

~~~sh
mkdir "$HOME/guest-export" &&
./gh-nat --forward 2222:22 -- ./gh-linux Image initramfs-switchroot.gz \
  --cpus 2 --mem-mb 2048 --console --disk-rw alpine.ext4 \
  --seed-ro project.ext4 --share-ro "$HOME/guest-export"
~~~

In Alpine, inspect the effective mounts.

~~~sh
grep -E ' /mnt/(project|share) ' /proc/mounts
~~~

Expect `host` at `/mnt/share` (9p) and the seed disk at `/mnt/project` (ext4), both with `ro,nodev,nosuid`. The project also requires `noexec` and is mounted with `noload` to suppress journal replay. Check flags individually regardless of order.

If a mount is missing, check the corresponding `/chosen` marker and rebuild the matching pair if support was compiled out. For `mount share`, check built-in VirtIO 9P support. For path, permissions or nonempty-directory errors, inspect the guest image offline. `/mnt` and the requested mountpoints must be real `root:root` directories with mode `0755`, and the mountpoints must be empty.
