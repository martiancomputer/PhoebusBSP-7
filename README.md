# PhoebusBSP-7

**A modern Linux router platform for the Realtek RTL9607C / RTL9607Cv2.**

Phoebus brings a current Linux kernel, supervised services, a lightweight management
console and signed package updates to hardware usually tied to an aging vendor
firmware. The goal is a router you can understand, measure, configure and maintain
without giving up its hardware acceleration or spending its limited RAM on the UI.

**Active development · Linux 7.4-rc5 · MIPS32r2 · 256 MiB hardware target**

[Explore the console](#the-console) · [Build](#build) · [Project direction](#what-we-are-building) · [Status and limits](#status-and-limits)

[![Phoebus resource monitor: four logical CPU traces, memory, temperature and load](docs/screenshots/resource-monitor.jpg)](docs/screenshots/resource-monitor-4k.jpg)

*The shipped console, captured in a virtual browser with a 3840 × 2160 desktop
viewport. Screenshot readings and network identities are synthetic illustrations,
not benchmark results. [Screenshot gallery and full-resolution originals](docs/screenshots/README.md).*

## What we are building

A maintainable Linux system for this board, with the same care given to the
forwarding path, administration and recovery:

- **Current kernels with a small, reviewable board port.** Reconstruct the kernel
  from upstream source, a pinned shared SDK and explicit BSP overlays. Keep board
  adaptations identifiable and move toward upstream interfaces where practical.
- **Fast forwarding with correct ownership and policy.** Retain the Realtek
  switch/NIC and hardware NAT capabilities while fixing conntrack lifetimes,
  tunnel boundaries and stale policy state. Performance must be measured together
  with correctness.
- **An administrator-owned system.** Persistent configuration, SSH identity,
  authorized keys, service definitions and packages should survive routine
  upgrades. CLI administration is a supported part of the system.
- **A small, useful management plane.** Show actual resource measurements, make
  configuration changes reviewable and recoverable, and keep authentication and
  privileged operations bounded. The UI uses local assets and native browser
  rendering with no external font or CDN requirement.
- **A reproducible update and recovery path.** Signed XPKG packages and firmware,
  verified image readback, RAM boot for development, and a documented bootloader
  recovery route. Preserve the preloader and respect physical NAND write bounds.
- **Evidence before claims.** Record build identity, checksums, workload and
  measurement method. A compiled driver, a selectable option and a passing target
  test are three different milestones.

This is an independent BSP and firmware development project. It is not an
OpenWrt derivative or a generic image for every Realtek router.

## The console

The interface separates observation, configuration and maintenance:

| Area | What it provides |
| --- | --- |
| **Observe** | Four logical CPU utilization traces, frequency when reported, memory, temperature, load, WAN traffic, physical links, clients and acceleration state. |
| **Configure** | WAN/LAN, DHCP/DNS, Wi-Fi and radio controls, zones, firewall and device policies, WireGuard, Tailscale and traffic shaping adapters. Availability follows backend and hardware capabilities. |
| **Maintain** | System and service administration, SSH access controls, diagnostics, logs and package/storage information. Some package and firmware workflows currently use the CLI. |

Authentication uses Argon2id and server-side sessions with a **900-second absolute
lifetime**. Disruptive configuration changes use a supervisor-owned apply deadline
and **90-second confirmation window**. Missing measurements stay unavailable;
the console does not invent sensor values or station statistics.

<table>
<tr>
<td width="50%"><a href="docs/screenshots/login-4k.jpg"><img src="docs/screenshots/login.jpg" alt="Phoebus administrator sign-in page" /></a></td>
<td width="50%"><a href="docs/screenshots/radio-settings-4k.jpg"><img src="docs/screenshots/radio-settings.jpg" alt="Editable dual-band radio settings with requested and operating channel widths" /></a></td>
</tr>
<tr><td>Administrator sign-in</td><td>Radio configuration</td></tr>
</table>

<details>
<summary>Traffic instrumentation</summary>

[![Traffic view showing throughput history, compute, physical links and radios](docs/screenshots/traffic.jpg)](docs/screenshots/traffic-4k.jpg)

The screenshots use synthetic telemetry through the normal API shape. They show
the actual UI; the displayed numbers do not establish forwarding performance.

</details>

## Hardware and system

The principal development board is the RTL9607Cv2-based **TP-Link Archer
AX10/AX1500**. Exact board revision, RF front end, calibration and NAND layout
matter; matching a product name alone is insufficient.

| Component | Platform |
| --- | --- |
| CPU | Big-endian MIPS32r2 interAptiv, CPS/MT SMP, four logical VPEs |
| Physical memory | 256 MiB; Linux `MemTotal` excludes resident kernel and reserved memory |
| Ethernet | Four gigabit LAN ports, separate WAN SerDes/PHY path, Realtek switch/NIC integration |
| Wireless | RTL8192F 2.4 GHz and RTL8832BR 5 GHz vendor-driver integration |
| Storage | SPI-NAND with BCH ECC, UBI and persistent UBIFS rootdata |
| Userspace | BusyBox, s6/s6-rc supervision, native management daemons, Dropbear and network services |
| Updates | XPKG signed package generations and a signed kernel-volume updater |

The BSP includes Linux platform support, interrupt/timer integration, GPIO/LEDs,
thermal reporting, PCIe, networking and wireless API adaptations. Shared vendor
sources and userspace live in [Phoebus-SDK](https://github.com/martiancomputer/Phoebus-SDK).
The modern bootloader is developed separately in
[uboot-rtl9607c](https://github.com/martiancomputer/uboot-rtl9607c).

## Status and limits

The current development line has booted **Linux 7.4-rc5** on hardware. The **1.39**
image has completed a normal boot, and the **1.9** UI bundle includes the console
redesign and Traffic channel-parsing correction. Networking, Wi-Fi, native signed
upgrades, persistent configuration and SSH identities have been exercised on the
development board. This is ongoing engineering work, not a blanket production
qualification of every control or client combination.

Recent fixes cover cross-network skb conntrack ownership, stale shortcut tuple
validation, DHCP-to-device policy refresh, restoration of the selected accelerator
mode after configuration changes, and virtual AP creation during configuration
replay. Hardware acceleration remains part of the supported design.

Outstanding validation includes long-duration tunnel/forwarding stress, the full
network isolation and recovery matrix, and board/client-specific radio behavior.
Requested channel width can differ from operating width. DFS, station statistics
and switch capabilities must be verified on the actual hardware before exposure.
CPU-frequency experiments remain separate from factory-clock defaults.

The management design retains a **20 MiB combined backend PSS ceiling**, with only
a separately measured temporary Argon2id working region excluded. Resource and
latency limits are acceptance requirements; screenshots are not proof that those
gates have passed. See the
[feature inventory and hardware evidence](https://github.com/martiancomputer/PhoebusBSP-7/blob/codex/publish-rc5-nand-layout/docs/feature-status.md)
for test boundaries and historical measurements.

**BSP-7 is the active development line.**
[PhoebusBSP-6](https://github.com/martiancomputer/PhoebusBSP-6) is retired and retained
for historical Linux 6.18 bring-up reference. New fixes and hardware validation
belong here and in the shared SDK.

## Build

The current integration branch contains the kernel, SDK pin and userspace updates
described above. Clone it together with its pinned submodule:

```sh
git clone --recurse-submodules --branch codex/publish-rc5-nand-layout \
  https://github.com/martiancomputer/PhoebusBSP-7.git
cd PhoebusBSP-7
git submodule update --init --recursive
```

Install the host build prerequisites:

```sh
# Arch / Artix
sudo pacman -S base-devel bc uboot-tools xz flex bison

# Debian / Ubuntu
sudo apt install build-essential bc u-boot-tools xz-utils flex bison
```

The build fetches the cross-toolchain and pinned dependencies. Additional
userspace dependencies and vendor source requirements are documented in the
[SDK userspace guide](https://github.com/martiancomputer/Phoebus-SDK/blob/codex/rc5-nand-layout/docs/userspace.md).
Keep provisioning secrets in ignored local configuration.

```sh
# Full kernel and userspace image, with an explicit artifact identity.
KVER=7.4-rc5 \
IMAGE_NAME="uImage-7.4-rc5-<revision>-<description>" \
BOOT_COMPRESSION=gz ./build.sh
```

Replace the angle-bracket placeholders before running that command. New images
follow `uImage-<linux-version>-<revision>-<short-description>`; keep tested versioned
artifacts instead of overwriting them. Gzip and LZMA packaging are supported;
the selected bootloader must support the image's compression.

A build is reconstructed as:

```text
Upstream Linux + pinned sdk/vendor sources + BSP-7 overlay
                         │
              kernel + modules + userspace
                         │
                 versioned U-Boot image
```

`build/` is disposable. Changes made only inside a generated kernel tree will be
lost. `SKIP_USERSPACE=1` is for kernel iteration; use a full build when preparing
an independently deployable image.

## Boot, persistence and updates

RAM boot remains the development and recovery route. The host
[`tools/tftp-serve.sh`](tools/tftp-serve.sh) and
[`tools/tftp-server/`](tools/tftp-server/) support the transfer workflow; use the
load address, console baud, memory map and board arguments verified for your
bootloader. Bismarck recovery and installation details live in the
[U-Boot installation guide](https://github.com/martiancomputer/uboot-rtl9607c#readme).

Persistent installations separate the kernel volume from **rootdata**. Confirmed
configuration, administrative files, SSH host/authorized keys, VPN identities and
package state live in persistent storage. Runtime supervision state, temporary
files and volatile logs remain in RAM. Storage recovery is explicit rather than
silently replacing an unavailable persistent configuration with defaults.

On a correctly provisioned persistent installation, the native upgrade flow is:

```sh
xpkg firmware status
xpkg firmware download "$SIGNED_RELEASE_URL"
# Use the verified staging directory printed by the download command.
xpkg firmware install "$STAGED_DIRECTORY" --reboot
```

The installer authenticates the release, validates its board/ABI and target
volume, writes the existing kernel volume, and verifies full SHA-256 readback.
It preserves rootdata. It does not format NAND or install U-Boot.

**The single-kernel layout has no automatic A/B firmware fallback.** Interrupted
programming can require RAM recovery. Initial stock-to-custom layout migration
is a separate board-specific operation and is not a routine XPKG upgrade.

Read the [XPKG commands and firmware safeguards](https://github.com/martiancomputer/Phoebus-SDK/blob/codex/rc5-nand-layout/xpkg/README.md)
before installation. UI bundles can be updated separately from the kernel.

## Source map and engineering guides

| Path / project | Responsibility |
| --- | --- |
| [`build.sh`](build.sh) | Reconstruct, configure, build and package the firmware |
| [`configs/rtl9607c.config`](configs/rtl9607c.config) | Target kernel configuration |
| [`overlay/`](overlay/) | Platform and kernel-version-specific adaptations |
| [`tools/`](tools/) | Build checks, source regressions, TFTP and diagnostic tools |
| [`sdk/`](sdk/) | Pinned shared vendor code, management, services and package manager |
| [Management UI source](https://github.com/martiancomputer/Phoebus-SDK/tree/codex/rc5-nand-layout/management/ui) | HTML, CSS, JavaScript and local SVG instruments |
| [NAND read path](https://github.com/martiancomputer/PhoebusBSP-7/blob/codex/publish-rc5-nand-layout/docs/nand-read.md) | DMA ownership, BCH, pipelining and read validation |
| [Memory profiling](https://github.com/martiancomputer/PhoebusBSP-7/blob/codex/publish-rc5-nand-layout/docs/memory-profiling.md) | Kernel memory accounting and measured reclamation |
| [CPU frequency and timekeeping](https://github.com/martiancomputer/PhoebusBSP-7/blob/codex/publish-rc5-nand-layout/docs/cpufreq-lx-timing.md) | Frequency transition and independent timer work |
| [Feature preservation](https://github.com/martiancomputer/PhoebusBSP-7/blob/codex/publish-rc5-nand-layout/docs/feature-status.md) | Implemented features, gaps and hardware evidence |

## Contributing

Start with a reproducible failure, a precise source change and a test that would
have caught it. Keep kernel-version-specific fixes in this BSP and shared changes
in the SDK. Publish the SDK change before advancing its submodule pin.

For networking work, check both forwarding and policy enforcement with hardware
offload enabled. For updates, compare saved configuration and key identities
before and after reboot. Report hardware measurements with their build and test
conditions; avoid extrapolating a short test into a long-term stability claim.

Public issues and patches must exclude credentials, private keys, real client
identities, raw private logs and machine-specific provisioning. Firmware and
vendor-source redistribution remains subject to the applicable component licenses
and firmware notices.
