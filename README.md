# Mime Lite (personal fork: Linux + AMD Radeon RX 9070)

> [!WARNING]
> Mime Lite is a personal fork of [Mime](https://code.vexcited.com/mime/mime).
> It is not the official project.
> It is a reduced version: only the x86_64 Linux host remains.
>
> - **Purpose:** learning and experiments only.
> - **Platform:** x86_64 Linux only.
> - **Graphics card:** tuned for one machine with an AMD Radeon RX 9070 series card and the Mesa RADV Vulkan driver.
> - **Stability:** not tested on other hardware. Changes can cause crashes, hangs, or data loss in the guest drive.
>
> Use this fork with caution. If you want a stable build, use the upstream project.

> **中文说明**
>
> Mime Lite 是 [Mime](https://code.vexcited.com/mime/mime) 的个人 fork，不是官方项目。
> 它是精简版：仅保留 x86_64 Linux 主机端。
>
> - **目的：** 仅用于学习和实验。
> - **平台：** 仅支持 x86_64 Linux。
> - **显卡：** 仅针对一台使用 AMD Radeon RX 9070 系列显卡和 Mesa RADV Vulkan 驱动的机器做优化。
> - **稳定性：** 未在其他硬件上测试。改动可能导致崩溃、卡死或客户机磁盘数据丢失。
>
> 请谨慎使用。需要稳定版本时，请使用上游项目。

## Upstream repositories

This fork uses two upstream repositories as reference.

| Git remote   | Repository | Role |
| ------------ | ---------- | ---- |
| `origin`     | [code.vexcited.com/mime/mime](https://code.vexcited.com/mime/mime) | The original Mime project by Mikkel ALMONTE--RINGAUD. Read-only GitHub mirror: [github.com/vexcited/mime](https://github.com/vexcited/mime). |
| `mime-daily` | [github.com/skjsbsnq/mime-daily](https://github.com/skjsbsnq/mime-daily) | A community fork with daily changes. This fork ports selected performance work from it. |

Almost all code in this repository comes from these two projects. The credit for Mime belongs to their authors.

Send bug reports for this fork to this fork only. Do not send them to the upstream projects.

## Differences from upstream

- macOS host support and arm64 host support are removed. Only the x86_64 Linux host with KVM remains.
- Performance work is ported from `mime-daily`. Examples: the AVL registry, zero-copy PE and font loading, the tickless timer, and VFS caches.
- Zero-copy paths are added between guest and host. Examples: `memfd` Wayland SHM buffers, DMA-BUF with `drm_syncobj` for Vulkan presentation on RADV, and `io_uring` file access.
- KVM is tuned for the test machine. Examples: vCPU topology and affinity, 2 MiB transparent huge pages, and idle handling.
- Direct3D 11 is tuned. Examples: command lists, fast-clear folding, and `Flush` coalescing.
- Input fixes are applied for IME and keyboard handling on Wayland.
- The upstream release files are removed: the GitHub workflows, the AUR package, and the NixOS package and module.

The commit history gives the full list. These changes are experimental. Their benefit on other hardware is not measured.

## Installation

This fork has no binary release. Build it from source.

The upstream NixOS module and the upstream AUR package install the upstream release binary. This fork does not include them.

### Requirements

- x86_64 Linux with KVM enabled.
- Read and write access to `/dev/kvm`. If `/dev/kvm` is not world writable, add your user to the `kvm` group.
- A Wayland session.
- A Vulkan driver. This fork is tested only with Mesa RADV on an AMD Radeon RX 9070 series card.

### Build

```sh
# Arch Linux
sudo pacman -Syu --needed base-devel clang llvm lld cmake ninja wayland wayland-protocols \
  libxkbcommon libpipewire curl vulkan-icd-loader vulkan-headers glslang spirv-cross \
  liburing libdrm

cmake -B build -G Ninja
cmake --build build
```

[CONTRIBUTING.md](CONTRIBUTING.md) lists the upstream packages for other distributions. This fork also needs glslang, SPIRV-Cross (the shared C library), liburing, libdrm, wayland-protocols and the Vulkan headers. Add these packages to the upstream lists.

### Run

```sh
sudo build/mime up
build/mime run notepad
build/mime down
```

`up` runs as root because it reads the firmware tables of the machine from `/sys/firmware`. Then it drops back to your user.

## Usage

```sh
mime setup

# the machine should be started as root.
sudo mime up
mime status

mime run ~/program.exe
mime run notepad
mime run --admin cmd

mime apps
mime apps --installed
mime apps --scheme

mime uninstall <id>

mime features
mime features enable <name>
mime features disable <name>

mime config
mime config set locale fr-FR

mime down
mime down --force
```

The upstream documentation explains each command: [mime.vexcited.com/docs](https://mime.vexcited.com/docs/commands/). This fork can differ from that documentation.

## Configuration

Mime reads `$XDG_CONFIG_HOME/com.vexcited.mime/config.ini`, which defaults to `~/.config/com.vexcited.mime/config.ini`.
It is read when the machine starts, so run `mime down` after a change.

### Default Values

```ini
[desktop]
shortcuts = false
protocols = true
```

### Keys

| Section     | Key         | Type      | Default | Platform | Description |
| ----------- | ----------- | --------- | ------- | ------- | ----------- |
| `[desktop]` | `shortcuts` | `boolean` | `false` | Linux   | Exports the Start Menu and desktop shortcuts of Windows programs as `.desktop` entries in `$XDG_DATA_HOME/applications`, so launchers list them. Entries follow the shortcuts as programs are installed or removed. |
| `[desktop]` | `protocols` | `boolean` | `true` | Linux   | Makes Mime the handler of the URL protocols that Windows programs register and that no program of the host answers, so a page of the host's browser can open them. A sign in that ends in the browser comes back to the program this way. With `shortcuts` on, a protocol goes on the entry of its program. A hidden entry is written for the others, and for all of them with `shortcuts` off. |

### Values

- `boolean` accepts `true`, `yes`, `on` and `1`

## How it works

Mime runs its own Windows-compatible kernel inside a virtual machine.
Windows programs load the system libraries of Windows 11, which Mime downloads from Microsoft. Their system calls reach the kernel of Mime.

- The [host](host/) connects the virtual machine to Linux. The `mime` command talks over a Unix socket to `mime-vmm`, a background process that runs the same binary. The host uses KVM to run the guest kernel. Graphics run on the GPU of the host: the Direct3D calls of the guest are translated to Vulkan, and the host runs these calls on its Vulkan driver.
- The [guest kernel](guest/ntos/) manages processes, threads, memory, files and the registry. It loads `win32k.sys` for window management, input and GDI drawing. When it needs a host service, such as file access, window display, networking, audio or GPU work, it makes a hypercall through the [host interface](include/mime/abi.h).
- The core libraries, such as `ntdll.dll`, `kernel32.dll` and `user32.dll`, are the files of Microsoft. Mime ships none of them. Mime downloads them from the servers of Microsoft on the first start and checks them against their hashes.
- The [Mime DLLs](guest/) cover the parts that must reach the host, such as Direct3D, and the parts of Windows that are not system files.

On x86_64 Linux, x64 code runs directly. 32-bit x86 code runs directly on the WOW64 layer of Microsoft, as on Windows.

## License

This fork keeps the license of upstream Mime: the [GNU Lesser General Public License](LICENSE), either version 2.1 of the License, or (at your option) any later version.

The LGPL is a copyleft license. A modified version of Mime must stay under the LGPL, so this fork cannot use a different license. The changes made in this fork are released under the same license. The copyright of the upstream code stays with the upstream authors.

The files of Microsoft that Mime downloads stay under the license terms of Microsoft. The license of Mime gives no rights to them.

This fork is not affiliated with the upstream Mime project or with Microsoft. Windows is a trademark of Microsoft Corporation.
