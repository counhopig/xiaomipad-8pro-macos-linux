# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared host environment, input staging, and container invocation helpers."""
import hashlib
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib
import urllib.request
import zipfile


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def parse_build_jobs(value, *, max_cpus=None):
    """Parse PIANO_BUILD_JOBS, treating None or empty string as unset."""
    if value is None or value == '':
        return None
    try:
        jobs_n = int(value)
    except ValueError as error:
        raise ValueError(f'PIANO_BUILD_JOBS must be a positive integer, got {value!r}') from error
    if max_cpus is not None and (jobs_n < 1 or jobs_n > max_cpus):
        raise ValueError(f'PIANO_BUILD_JOBS={jobs_n} must be between 1 and this host CPU count ({max_cpus})')
    return jobs_n


def build_jobs(requested=None):
    if requested is None:
        parsed = parse_build_jobs(os.environ.get('PIANO_BUILD_JOBS'))
        requested = max(1, parsed if parsed is not None else (os.cpu_count() or 8))
    return str(requested)


def board_name():
    return os.environ.get('BOARD') or 'piano'


def load_board(repo, board=None):
    name = board or board_name()
    return tomllib.loads((Path(repo) / 'boards' / name / 'board.toml').read_text())


def boot_board(repo, board=None):
    """Board values of the boot images: the bootloader load window, the splash framebuffer and boot_a."""
    repo = Path(repo)
    name = board or board_name()
    stage0 = load_board(repo, name)['boot']['stage0']
    gop = tomllib.loads((repo / 'boards' / name / 'gop.toml').read_text())['arm-io']['gop-display']['u64']
    return dict(kernel_load=stage0['kernel_load'], initrd_top=stage0['initrd_top'], dtb_window=stage0['dtb_window'],
                splash_base=gop['framebuffer-base'], splash_size=gop['framebuffer-size'], boot_bytes=stage0['boot_bytes'])


def stage_file(pin, inputs, destination):
    inputs = Path(inputs)
    destination = Path(destination)
    if destination.is_file() and digest(destination) == pin['sha256']:
        return
    source = inputs / pin['filename']
    if source.is_file():
        shutil.copyfile(source, destination)
    elif 'archive' in pin:
        # The piano release publishes the maintenance boot image inside a ZIP.
        # Verify the archive through the same cache path and extract only the pinned member.
        with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
            archive = Path(tmp) / pin['archive']['filename']
            stage_file(pin['archive'], inputs, archive)
            try:
                with zipfile.ZipFile(archive) as package, package.open(pin['member']) as image:
                    with destination.open('wb') as output:
                        shutil.copyfileobj(image, output)
            except (zipfile.BadZipFile, KeyError) as error:
                sys.exit(f'Cannot extract {pin["member"]} from {archive.name}: {error}')
    else:
        try:
            # Preserved download timeout from tools/build stage_file().
            with urllib.request.urlopen(pin['url'], timeout=60) as stream, destination.open('wb') as output:
                shutil.copyfileobj(stream, output)
        except OSError as error:
            sys.exit(f'{error}\nSupply the pinned input at {source}')
    if digest(destination) != pin['sha256']:
        sys.exit(f'Wrong {pin["filename"]} digest. Supply the pinned input at {source}')
    if not os.environ.get('PIANO_BUILD_CACHE') and not source.is_file() and inputs.is_dir():
        # Keep the download where every later step and build looks first, so a pin is fetched once.
        shutil.copyfile(destination, source)


def linux_release(repo, pin, inputs, directory):
    """The released Linux Image and DTB, with the OS version and load addresses of its boot header, from the
    pinned Ubuntu setup boot image (tools/boot-hook.py read_v2_boot)."""
    repo = Path(repo)
    linux_pin = pin['linux_boot_piano']
    path = Path(directory) / linux_pin['filename']
    stage_file(linux_pin, inputs, path)
    parts = runpy.run_path(str(repo / 'tools/boot-hook.py'))['read_v2_boot'](path.read_bytes())
    if not parts or hashlib.sha256(parts['kernel']).hexdigest() != linux_pin['image_sha256'] or \
            hashlib.sha256(parts['dtb']).hexdigest() != linux_pin['dtb_sha256']:
        sys.exit(f'{path}: the Linux Image or DTB differs from the pin')
    return parts


def container_image(pin, repo, inputs=None, directory=None):
    tag = pin['container']['image']
    if subprocess.run(['docker', 'image', 'inspect', tag], stdout=subprocess.DEVNULL,
                      stderr=subprocess.DEVNULL).returncode:
        registry = pin['container'].get('registry')
        if registry and os.environ.get('PIANO_PULL_IMAGE') == '1':
            remote = f'{registry}:{tag.rsplit(":", 1)[1]}'
            if subprocess.run(['docker', 'pull', '--platform', 'linux/amd64', remote]).returncode == 0:
                subprocess.run(['docker', 'tag', remote, tag], check=True)
                return tag
        with (Path(repo) / 'tools/build-support/Dockerfile').open('rb') as stream:
            subprocess.run(['docker', 'build', '--platform', 'linux/amd64', '-t', tag, '-'], stdin=stream, check=True)
    return tag


def docker_run(image, command, *, jobs=None, memory='14g', memory_swap='20g', network='none',
               mounts=(), workdir=None, env=(), check=True, runner=None):
    """Run a pinned amd64 build container with consistent isolation and no-bytecode defaults."""
    cmd = ['docker', 'run', '--rm', '--platform', 'linux/amd64']
    if network is not None:
        cmd.append(f'--network={network}')
    cmd += ['--user', f'{os.getuid()}:{os.getgid()}']
    if memory is not None:
        cmd += ['--memory', str(memory)]
    if memory_swap is not None:
        cmd += ['--memory-swap', str(memory_swap)]
    if jobs is not None:
        cmd += ['--cpus', str(jobs)]
    cmd += [str(m) for m in mounts]
    if workdir is not None:
        cmd += ['-w', str(workdir)]
    env_list = list(env)
    if not any(kv == 'PYTHONDONTWRITEBYTECODE' or kv.startswith('PYTHONDONTWRITEBYTECODE=') for kv in env_list):
        env_list.append('PYTHONDONTWRITEBYTECODE=1')
    for kv in env_list:
        cmd += ['-e', str(kv)]
    cmd += [str(image), *(str(part) for part in command)]
    if runner is not None:
        return runner(cmd, check=check)
    return subprocess.run(cmd, check=check)
