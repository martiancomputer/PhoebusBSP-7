# PhoebusBSP-7

**Linux router firmware for the Realtek RTL9607C and RTL9607Cv2**

<p align="center">
  <a href="https://github.com/martiancomputer/PhoebusBSP-7/raw/refs/heads/main/docs/media/phoebus-1.47.mp4">
    <picture>
      <source media="(prefers-reduced-motion: reduce)" srcset="https://raw.githubusercontent.com/martiancomputer/PhoebusBSP-7/main/docs/screenshots/resource-monitor.jpg">
      <img src="docs/media/phoebus-1.47.webp" width="100%" alt="Phoebus 1.47 demo showing live traffic, dual-band Wi-Fi, client routing, CPU presets and signed updates">
    </picture>
  </a>
</p>

<p align="center">
  <a href="https://github.com/martiancomputer/PhoebusBSP-7/raw/refs/heads/main/docs/media/phoebus-1.47.mp4"><strong>Download the silent demo</strong></a> · 66 seconds · 1080p MP4 · <a href="docs/screenshots/README.md">4K screenshots</a>
</p>

**Firmware 1.47** · **Linux 7.4-rc5** · **Management UI 1.16** · **MIPS32r2**

[Console tour](#the-console) · [Hardware verification](#status-and-limits) · [Build](#build) · [Upgrades](#boot-persistence-and-updates)

Phoebus brings a current kernel, hardware forwarding and an administrator-controlled
userspace to a router with 256 MiB of RAM. Trace a client's route, change how a
radio operates and upgrade the kernel while keeping the same configuration and
SSH identity. The source for the board port, services and console is here and in
the [shared SDK](https://github.com/martiancomputer/Phoebus-SDK).

*The demo and screenshots use the shipped UI with synthetic readings and example clients.*

## What we are building

Our aim is to keep this hardware useful as Linux evolves. BSP-7 reconstructs a
kernel from upstream sources, a pinned SDK and board-specific overlays. We keep
the Realtek forwarding path, measure what it actually accelerates and check that
policy changes still take effect. Local assets and native daemons leave more of
the router's memory for network traffic.

The project is independent of OpenWrt. Support depends on the board revision,
radio calibration and storage layout. Check [the hardware](#hardware-and-system)
before choosing an image.

## The console

Open `https://<router-LAN-address>/` on the LAN. Port **443** is the default.
The HTTP listener redirects to HTTPS. On first use, compare the certificate
fingerprint with `mgmtctl fingerprint` on a trusted console.

### Observe

[![Resource monitor in Phoebus Management](docs/screenshots/resource-monitor.jpg)](docs/screenshots/resource-monitor-4k.jpg)

Start with **Traffic** to see when throughput changes. Open **Topology** to
identify the client and inspect its route. **Events** collects logins, leases
and association changes. **Logs** shows the available boot and service journal.

<table>
<tr>
<td width="50%"><a href="docs/screenshots/traffic-4k.jpg"><img src="docs/screenshots/traffic.jpg" alt="Traffic in Phoebus Management" /></a><br/><strong>Traffic</strong><br/>Compare WAN download and upload history with link state, radio activity and hardware flows.</td>
<td width="50%"><a href="docs/screenshots/topology-4k.jpg"><img src="docs/screenshots/topology.jpg" alt="Topology in Phoebus Management" /></a><br/><strong>Topology</strong><br/>Follow a client from its network to direct WAN, a WireGuard profile or a Tailscale exit.</td>
</tr>
</table>

### Configure

- **Wireless.** Compare the actual width with the requested width on each radio.
  The UI checks driver controls for SU beamforming, MU beamforming and combined
  OFDMA. A capability such as TWT responder can be read-only.
- **Routing.** Choose direct WAN, WireGuard or a Tailscale exit per client. Local
  VLAN routes take priority. Tailscale's *Shields Up* controls incoming connections
  independently of subnet and exit-node advertisements.
- **Forwarding.** Inspect hardware flow counts and change FleetConntrack mode.
  CAKE/SQM uses CPU forwarding so traffic passes through the shaper. Disabling
  shaping restores the prior acceleration mode. AdGuard Home is an optional package.
- **Performance.** All four VPEs share a CPUFreq policy. The factory setting is
  900 MHz. Validate [timing and thermals](docs/cpufreq-lx-timing.md) before
  enabling automatic scaling. Normal Boost (1400 MHz) and Super Boost
  (1600 MHz) are supported on this board with the `userspace` and
  `performance` governors. Both require opt-in and expire at reboot.

<table>
<tr>
<td width="50%"><a href="docs/screenshots/radio-settings-4k.jpg"><img src="docs/screenshots/radio-settings.jpg" alt="Radio settings in Phoebus Management" /></a><br/><strong>Radio settings</strong><br/>Compare requested and operating width, then inspect power, beamforming and OFDMA by band.</td>
<td width="50%"><a href="docs/screenshots/performance-4k.jpg"><img src="docs/screenshots/performance.jpg" alt="Performance in Phoebus Management" /></a><br/><strong>Performance</strong><br/>Inspect the shared CPUFreq policy, governor, clocksource and measured temperature.</td>
</tr>
</table>

### Maintain

**Storage** separates available file space from firmware and flash reserves.
**Packages & updates** searches a local index populated by `xpkg -Sy` or
`xpkg -Syu`. Use **System** for restart, supported settings export and restore,
and configuration rollback. The default confirmation window is 90 seconds.
It can be set to 15–600 seconds or disabled. Keep confirmation enabled when a
change might disconnect you.

**Access & SSH** controls 15-, 30- or 60-minute web sessions and separate admin
and root SSH permissions over Tailscale. The optional browser terminal uses an
unprivileged account. [See sign-in, SSH, Tailscale and Terminal](docs/screenshots/README.md#access-and-remote-administration).

<table>
<tr>
<td width="50%"><a href="docs/screenshots/storage-4k.jpg"><img src="docs/screenshots/storage.jpg" alt="Storage in Phoebus Management" /></a><br/><strong>Storage</strong><br/>See boot, environment, kernel, persistent data, usable space and UBI overhead on the same chart.</td>
<td width="50%"><a href="docs/screenshots/packages-4k.jpg"><img src="docs/screenshots/packages.jpg" alt="Packages &amp; updates in Phoebus Management" /></a><br/><strong>Packages &amp; updates</strong><br/>Search the local package index and compare installed versions with the signed repository snapshot.</td>
</tr>
</table>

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

On the RTL9607Cv2 development board, XPKG upgraded **1.46 → 1.47** and verified
the complete kernel volume by SHA-256 readback. After reboot, both APs, WAN,
DNS and SSH were up. FleetConntrack was in mode 1 with active hardware flows.
The LAN and tailnet HTTPS listeners served UI 1.16 on port 443. Tailnet ICMP
worked with subnet advertisement, exit advertisement and route acceptance off.

Of 656 files compared across the upgrade, only the two XPKG firmware transaction
records changed. The comparison covered saved settings, TLS credentials, SSH
files and Tailscale state. It was a single upgrade on the development board.
The [gallery](docs/screenshots/README.md) uses synthetic telemetry throughout.

Outstanding validation includes long-duration tunnel/forwarding stress, the full
network isolation and recovery matrix, and board/client-specific radio behavior.
Requested channel width can differ from operating width. DFS, station statistics
and switch capabilities must be verified on the actual hardware before exposure.
CPU-frequency experiments remain separate from factory-clock defaults.

The management design retains a **20 MiB combined backend PSS ceiling**, with only
a separately measured temporary Argon2id working region excluded. Resource and
latency limits are acceptance requirements; screenshots are not proof that those
gates have passed. See the
[feature inventory and hardware evidence](docs/feature-status.md)
for test boundaries and historical measurements.

**BSP-7 is the active development line.**
[PhoebusBSP-6](https://github.com/martiancomputer/PhoebusBSP-6) is retired and retained
for historical Linux 6.18 bring-up reference. New fixes and hardware validation
belong here and in the shared SDK.

## Build

Clone the active `main` branch with its pinned SDK.

```sh
git clone --recurse-submodules --branch main \
  https://github.com/martiancomputer/PhoebusBSP-7.git
cd PhoebusBSP-7
git submodule update --init --recursive
```

Install the basic host tools. The access guard requires Go 1.23 or later.

```sh
# Arch / Artix
sudo pacman -S base-devel bc uboot-tools xz flex bison go

# Debian / Ubuntu
sudo apt install build-essential bc u-boot-tools xz-utils flex bison golang-go
```

The build fetches the cross-toolchain and pinned dependencies. Additional
userspace dependencies and vendor source requirements are documented in the
[SDK userspace guide](https://github.com/martiancomputer/Phoebus-SDK/blob/master/docs/userspace.md).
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

A package upgrade and a firmware upgrade are separate operations. Run `xpkg -Q`
to inspect installed versions and `xpkg -Sy` to refresh the catalog alone.
`xpkg -Syu` also upgrades packages.

Read the [XPKG commands and firmware safeguards](https://github.com/martiancomputer/Phoebus-SDK/blob/master/xpkg/README.md)
before installation. UI bundles can be updated separately from the kernel.

## Source map and engineering guides

| Path / project | Responsibility |
| --- | --- |
| [`build.sh`](build.sh) | Reconstruct, configure, build and package the firmware |
| [`configs/rtl9607c.config`](configs/rtl9607c.config) | Target kernel configuration |
| [`overlay/`](overlay/) | Platform and kernel-version-specific adaptations |
| [`tools/`](tools/) | Build checks, source regressions, TFTP and diagnostic tools |
| [`sdk/`](sdk/) | Pinned shared vendor code, management, services and package manager |
| [Management UI source](https://github.com/martiancomputer/Phoebus-SDK/tree/master/management/ui) | HTML, CSS, JavaScript and local SVG instruments |
| [NAND read path](docs/nand-read.md) | DMA ownership, BCH, pipelining and read validation |
| [Memory profiling](docs/memory-profiling.md) | Kernel memory accounting and measured reclamation |
| [CPU frequency and timekeeping](docs/cpufreq-lx-timing.md) | Frequency transition and independent timer work |
| [Feature preservation](docs/feature-status.md) | Implemented features, gaps and hardware evidence |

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
