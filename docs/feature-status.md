# Firmware feature status and preservation gate

Audit date: 2026-12-06. Scope: the BSP-7 kernel overlay/configuration, shared SDK rootfs/services/management/XPKG, build tools, the RPK v1.2 final specification, UI integration contract v0, and saved BSP/U-Boot issue snapshots. This is a source/staging comparison, not a claim that every control passed hardware acceptance.

## Verified baseline and candidate

**1.34 (`nand-quad-read`) is NAND-installed through native XPKG firmware sequence 17 and verified after reboot.** Linux quad DMA and standard DMA API ownership achieved 22.49–22.72 MB/s across eight physical-read passes, versus 1.67 MB/s previously. Boot data/OOB, environment and frozen programmed-page checks passed without ECC failures or DMA timeouts. The normal RAM boot completed s6, both radio indicators and the loaded flow-cache module, with all 242 persistent records identical. The effective Kconfig, userspace/firmware inventory, vendor runtime sections and kernel exports are retained. Programming code and write bounds are unchanged. Native XPKG download/signature validation, kernel-only programming, full SHA-256 readback, Bismarck/U-Boot NAND boot and normal service startup passed. A fresh 242-record before/after comparison and persistent key-based SSH access passed. See [NAND read design](nand-read.md).

**1.22 (`uart-divisor-fix`) is the retained feature baseline.** Supplied target evidence establishes full boots at 115200 and 921600, s6 startup, AP/IoT AP startup, accelerator mode 1, existing SSH user/host keys with ML-KEM negotiation, and three 64 KiB transfers in both serial directions without errors. Earlier kernel-only upgrades preserved the known configuration files. A complete networking, VPN, package, persistence power-cut and performance matrix has not been run.

**1.23 (`conntrack-ownership`) is built only.** It changes FC private-reference ownership so unconfirmed/dying tracked connections defer acceleration, while confirmed connections remain eligible. Its 104 source regression cases passed. Hardware learning, policy invalidation, throughput and long-term runtime are unverified. The unchanged effective Kconfig and retained rootfs membership establish that the candidate did not intentionally remove a previously packaged feature; they do not establish that every feature still works.

| Image | Bytes | SHA-256 |
| --- | ---: | --- |
| 1.22 | 29,947,923 | `a5ceee892cf4ec1b25f950272b750a43a1c6cdcd31879de2986786d57f9cd9bf` |
| 1.23 | 29,945,891 | `b4ff72fc8a1a8dba0dead17aa20db27cc66c4b5d2897862ffc316b26924e892b` |
| 1.28 | 29,955,587 | `b2ec40df1a642f83b02b3963c29d068e2794de1b812b9a516ba329bf0ffbca88` |
| 1.32 | 29,562,904 | `42c679db493e3e8c9119f59650fbaa22ff8c7d52e348d3108c07818e0cd4e976` |
| 1.34 | 29,565,965 | `a15a11644f0fa40c09c5881009ccc02914bf325837fcb5f0b3829c20b5ba1014` |

**1.28 (`xpkg-publication-modes`) established the prior installed baseline for the upgrade tests.** The native XPKG updater downloaded a root-authorized release from a directly connected host, validated the manifest and image, updated only the static kernel volume, verified full SHA-256 readback and requested a clean reboot. Installed U-Boot 1.12 loaded the CRC-verified image and the full s6 service bundle started. The final comparison retained all 242 configuration/key/package/link records, including modes and ownership. Signed jq, ethtool and iperf3 packages execute after reboot as UID 1000 without capabilities. Testing corrected the offline Tailscale/PeerAPI dependency, early SSH firewall-lock contention, authorization-triggered package collection, and restrictive-umask extraction/generation permissions. Physical interrupted-update recovery and the complete networking/performance matrices remain unaccepted.

The U-Boot board1.12 full-page DMA reader passed read-only RAM comparisons against board1.11: raw main/OOB and BCH-decoded CRCs matched, and the same 29,947,923-byte kernel loaded with CRC verification in 5.95 seconds instead of 16.46 seconds, measured by the host. Tagged raw-OOB bootloader programming still uses the validated original RAM writer; the modern driver does not implement that write callback. Both bootloader copies passed byte-for-byte readback; preloader, unused boot tail and environment CRCs stayed unchanged. Native cold boot reports 256 MiB and the saved environment loads. The existing modern U-Boot `reset` command was observed to fail and halt; Linux supervised reboot works, and that separate CLI reset issue remains open.

**1.32 (`memory-reclaim`) is now installed.** Its normal boot reports 227,780 KiB MemTotal, recovering 3,112 KiB over the 224,668 KiB baseline. The kernel returns the unused boot-disabled kmemleak pool, shares identical wireless lookup/firmware data, reclaims proven PCI init-only helpers, and eliminates unreachable sections while retaining all opaque vendor hot sections and all 10,016 baseline exports. A kmemleak-enabled boot retained its fallback pool and completed a manual scan. Both radios and s6 started; the signed native upgrade retained all 242 configuration/key/package/link records. The wired endpoint sanity result remained about 234 Mbit/s; broad forwarding and long-term stability gates remain separate. See [memory profiling](memory-profiling.md) for allocator measurements.

## Reading the inventory

`implemented` means real source exists; `partial` means a required part is absent; `stub` means the requested operation returns unavailable/rejected; `gated` means intentionally disabled until its prerequisites are accepted; `missing` means the specified capability is absent. Hardware status is separate: `verified` covers only the stated test, `partial` covers a subset, and `unverified` is not a release pass. Staged binaries are listed explicitly in the machine manifest; a tool's presence does not mean its corresponding UI workflow exists.

The authoritative machine-readable inventory is [features/manifest.json](features/manifest.json). Its 65 feature families identify entrypoint source files and concrete remaining gaps. The table below is generated from that inventory.

| Feature / actual entrypoint | Implementation / hardware | Remaining gap or limit |
| --- | --- | --- |
| **boot-s6** · [`sdk/rootfs/init`](../sdk/rootfs/init) | implemented / partial | 1.26 completed confirmed offline replay and the service bundle; broad failure-injection acceptance remains |
| **base-network** · [`sdk/rootfs/etc/s6/scripts/network-up`](../sdk/rootfs/etc/s6/scripts/network-up) | implemented / partial | Full routing/isolation matrix and data-less boot acceptance remain |
| **wan** · [`sdk/management/network.c`](../sdk/management/network.c) | implemented / unverified | Each WAN mode, VLAN change and rollback needs target acceptance |
| **ipv6** · [`sdk/management/network.c`](../sdk/management/network.c) | implemented / unverified | RA requires delegated prefix; restricted Home policy requires IPv6 disabled |
| **firewall** · [`sdk/management/policy.c`](../sdk/management/policy.c) | implemented / unverified | IPv4/IPv6 and offloaded existing-flow isolation not fully accepted |
| **wifi-basic** · [`sdk/management/wireless.c`](../sdk/management/wireless.c) | implemented / partial | 1.22 AP and IoT AP startup verified; radio/security matrix remains |
| **wifi-zones** · [`sdk/management/wireless.c`](../sdk/management/wireless.c) | implemented / unverified | multi_bss_capacity unknown and isolated_zones_verified false |
| **wifi-acs-dfs** · [`sdk/rootfs/etc/s6/scripts/wifi-acs`](../sdk/rootfs/etc/s6/scripts/wifi-acs) | partial / unverified | Packaged vendor iwlist lacks scan: exits 1 before a scan ioctl; scanner/parser and transaction/width integration required; web ACS/CAC gated |
| **physical-trunks** · [`sdk/management/README.md`](../sdk/management/README.md) | missing / unverified | Requires verified switch port-assignment adapter |
| **wifi-wps** · [`sdk/docs/userspace.md`](../sdk/docs/userspace.md) | excluded / not-applicable | Deliberately not built; must not mistake exclusion for regression |
| **wireguard** · [`sdk/management/vpn.c`](../sdk/management/vpn.c) | implemented / unverified | Target handshake, kill switch and DNS/IPv6 leak tests remain |
| **vpn-policy** · [`sdk/management/policy.c`](../sdk/management/policy.c) | implemented / unverified | Namespace tests are not ASIC/target acceptance |
| **tailscale** · [`sdk/management/tailscale.c`](../sdk/management/tailscale.c) | implemented / unverified | No account-wide Admin API mutations; keys persistent in production |
| **sqm** · [`sdk/management/network.c`](../sdk/management/network.c) | implemented / unverified | Opt-in; target throughput, latency and offload interactions remain |
| **telemetry** · [`sdk/management/server.c`](../sdk/management/server.c) | implemented / unverified | Offloaded netdev counters may differ; no invented correction |
| **management-auth** · [`sdk/management/auth.c`](../sdk/management/auth.c) | implemented / partial | Target RSS/load/browser concurrency acceptance remains |
| **management-https** · [`sdk/management/web.c`](../sdk/management/web.c) | implemented / unverified | Self-signed certificate; no automatic production trust enrollment |
| **management-config** · [`sdk/management/settings.c`](../sdk/management/settings.c) | implemented / unverified | Power-cut and crash matrix across all adapters remains |
| **password-change** · [`sdk/management/web.c`](../sdk/management/web.c) | implemented / unverified | Implemented for persistent configuration; RAM profile still returns 503. Older unconditional README 503 claim is stale |
| **ui-six-tabs** · [`sdk/management/ui/admin.js`](../sdk/management/ui/admin.js) | implemented / unverified | Stale static labels and incomplete adapter controls remain |
| **ui-packages** · [`sdk/xpkg/transaction.c`](../sdk/xpkg/transaction.c) | implemented / unverified | Browser upgrade/revert/asset-consistency target matrix remains |
| **logs-api** · [`sdk/management/inventory.c`](../sdk/management/inventory.c) | stub / unverified | Inventory explicitly says journal adapter not implemented |
| **backup-export** · [`sdk/management/ui/admin.js`](../sdk/management/ui/admin.js) | partial / unverified | Not a full durable secret-bearing disaster-recovery backup |
| **bulk-restore** · [`sdk/management/ui/admin.js`](../sdk/management/ui/admin.js) | gated / unverified | UI action disabled pending verified recovery adapter |
| **web-reboot** · [`sdk/management/ui/admin.js`](../sdk/management/ui/admin.js) | gated / unverified | reboot-demo action disabled; powerctl CLI exists |
| **webshell** · [`sdk/management/terminal.c`](../sdk/management/terminal.c) | implemented / unverified | Physical isolation/resource and lifecycle tests remain |
| **ssh-lease** · [`sdk/management/lease-guard.c`](../sdk/management/lease-guard.c) | implemented / unverified | All expiry/restart/cgroup target cases remain |
| **ssh-production** · [`sdk/rootfs/usr/libexec/ssh-start`](../sdk/rootfs/usr/libexec/ssh-start) | implemented / partial | 1.22 existing-key/host-key/ML-KEM verified; full reload/failure matrix remains |
| **gpio-leds** · [`sdk/gpio/daemon.c`](../sdk/gpio/daemon.c) | implemented / unverified | Button reassignment and breathing support remain capability gated |
| **system-admin** · [`sdk/management/administration.c`](../sdk/management/administration.c) | implemented / unverified | Persistent CLI and browser lifecycle matrix remains |
| **diagnostics** · [`sdk/management/administration.c`](../sdk/management/administration.c) | implemented / unverified | Not an arbitrary privileged shell API |
| **persistence** · [`sdk/rootfs/persistent-tree.c`](../sdk/rootfs/persistent-tree.c) | implemented / partial | Upgrade preserved known files; exhaustive and power-cut matrix remains |
| **persistent-services** · [`sdk/rootfs/usr/sbin/service-reload`](../sdk/rootfs/usr/sbin/service-reload) | implemented / unverified | Conflicts/recovery and custom-service restart matrix remains |
| **shutdown** · [`sdk/rootfs/usr/libexec/power-down`](../sdk/rootfs/usr/libexec/power-down) | implemented / unverified | Repeated clean and abrupt restart endurance remains |
| **storage-diagnostics** · [`tools/build-mtd-tools.sh`](../tools/build-mtd-tools.sh) | implemented / unverified | ubinfo staged closes tooling omission; target acceptance not inferred |
| **xpkg-cli** · [`sdk/xpkg/main.c`](../sdk/xpkg/main.c) | implemented / partial | Native signed firmware and three-package activation/execution tested, including UID 1000 after reboot; remaining command/UI and service matrix remains |
| **xpkg-auth** · [`sdk/xpkg/trust.c`](../sdk/xpkg/trust.c) | implemented / partial | Native signed firmware accepted on device; signature/replay/fault negatives tested on host |
| **xpkg-persistence** · [`sdk/xpkg/ram.c`](../sdk/xpkg/ram.c) | implemented / partial | Three installed packages and configuration/key records retained across native firmware update; interrupted writes and full package-service matrix remain |
| **xpkg-generations** · [`sdk/xpkg/transaction.c`](../sdk/xpkg/transaction.c) | implemented / unverified | No firmware-target generation staging/early-ABI binding yet |
| **xpkg-ephemeral** · [`sdk/xpkg/main.c`](../sdk/xpkg/main.c) | partial / unverified | --ephemeral currently discarded; persistent marker selects UBIFS even for -Se |
| **xpkg-modules** · [`sdk/xpkg/transaction.c`](../sdk/xpkg/transaction.c) | missing / unverified | abi_check rejects kernel/module metadata; no merged module-index generation; Base-image staging also omits some configured optional modules; modularizing more features requires complete module/dependency/autoload provisioning |
| **xpkg-single-write** · [`sdk/xpkg/transaction.c`](../sdk/xpkg/transaction.c) | missing / unverified | copy_bounded caches full archive before extraction; not direct streaming |
| **xpkg-space-floor** · [`sdk/xpkg/transaction.c`](../sdk/xpkg/transaction.c) | partial / unverified | Current checks cover archive/expanded bytes but no reserved 6MiB UBIFS floor |
| **xpkg-configs** · [`sdk/xpkg/config.c`](../sdk/xpkg/config.c) | implemented / unverified | Mutable config rollback/reboot tests remain |
| **xpkg-services** · [`sdk/xpkg/services.c`](../sdk/xpkg/services.c) | implemented / unverified | On-target dependency/lifecycle and data-less boot tests remain |
| **xpkg-elf** · [`sdk/xpkg/elf.c`](../sdk/xpkg/elf.c) | implemented / unverified | Projected symlink $ORIGIN loader acceptance remains |
| **xpkg-solver** · [`sdk/xpkg/planner.c`](../sdk/xpkg/planner.c) | implemented / unverified | Bounded catalog; snapshot-wide downloads rather than lazy selection |
| **xpkg-firmware** · [`sdk/xpkg/main.c`](../sdk/xpkg/main.c) | implemented / partial | 1.28 native download/install/readback/clean reboot and 242-record preservation passed; physical interrupted-update recovery and package-generation ABI coordination remain |
| **firmware-preflight** · [`sdk/xpkg/firmware.c`](../sdk/xpkg/firmware.c) | implemented / partial | Board/device/calibration/ABI, signature, CRC, SHA and dynamic UBI target checks implemented; broader firmware/package compatibility matrix remains |
| **nand-unified** · [`overlay/drivers/mtd/rtl9607c-spinand-ro.c`](../overlay/drivers/mtd/rtl9607c-spinand-ro.c) | implemented / partial | Actual 48MiB kernel differs from original 32MiB spec; use queried capacity |
| **nand-full-page** · [`tools/nand-layout/README.md`](../tools/nand-layout/README.md) | implemented / partial | U-Boot 1.12 installed, cold-booted with 256 MiB and loaded the CRC-verified kernel; PIO/DMA CRC equality and 16.46s to 5.95s stockload measured; existing CLI reset failure remains |
| **nand-preloader-ecc** · [`overlay/drivers/mtd/rtl9607c-spinand-ro.c`](../overlay/drivers/mtd/rtl9607c-spinand-ro.c) | unresolved / unverified | Matching readback hashes do not establish ECC-clean preloader pages |
| **migration** · [`tools/nand-layout/install.sh`](../tools/nand-layout/install.sh) | implemented / partial | Not routine update; detach/resume issue acceptance tracked separately |
| **fastmap** · [`overlay/arch/mips/rtl9607c/ubi-bootargs.h`](../overlay/arch/mips/rtl9607c/ubi-bootargs.h) | implemented / partial | Both attachments observed fastmap; ten-cycle lifecycle gate remains |
| **uart** · [`overlay/drivers/tty/serial/8250/8250_of.c`](../overlay/drivers/tty/serial/8250/8250_of.c) | implemented / verified | 1.22 115200/921600 boot and 3x64KiB each way error-free; not every rate tested |
| **uart-rx** · [`sdk/rootfs/etc/s6/sv/getty-console/run`](../sdk/rootfs/etc/s6/sv/getty-console/run) | implemented / verified | CPU override/disable supported; target proof limited to tested setup |
| **fc-modes** · [`sdk/rootfs/usr/sbin/rtk-fc`](../sdk/rootfs/usr/sbin/rtk-fc) | implemented / partial | 1.22 mode1 observed; safe invalidation flag false, throughput matrix remains |
| **fc-conntrack** · [`sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver/src/rtk_fc_helper_ps.c`](../sdk/vendor/realtek-net/rtl86900/FleetConntrackDriver/src/rtk_fc_helper_ps.c) | implemented / unverified | 1.23 built only; 104 source regression cases passed; hardware learning/throughput pending |
| **cpufreq** · [`docs/cpufreq-lx-timing.md`](../docs/cpufreq-lx-timing.md) | implemented / unverified | Userspace default; automatic governors/thermal stability/transition correctness not accepted |
| **cpuidle** · [`configs/rtl9607c.config`](../configs/rtl9607c.config) | excluded / not-applicable | CONFIG_CPU_IDLE disabled; not accidentally removed by 1.23 |
| **radio-calibration** · [`tools/embed-radio-calibration.py`](../tools/embed-radio-calibration.py) | implemented / partial | Carry identity through updates; no generic cross-device image claim |
| **firmware-recovery** · [`tools/nand-layout/README.md`](../tools/nand-layout/README.md) | partial / unverified | Interrupted static-volume update recovery must be demonstrated; no automatic rollback |
| **secure-boot** · [`sdk/xpkg/README.md`](../sdk/xpkg/README.md) | missing / unverified | Package signatures do not prevent privileged serial/U-Boot bypass |
| **performance-gates** · [`sdk/management/docs/constraint.md`](../sdk/management/docs/constraint.md) | unverified / unverified | Build/host tests do not satisfy device benchmarks or long-term stability |
| **optional-package-catalog** · [`tools/build-rpk-catalog.sh`](../tools/build-rpk-catalog.sh) | partial / unverified | Only jq, ethtool and iperf3 have recipes in the initial builder; catalog proposals are not preinstalled packages or validated target ports |

The expanded optional-package catalog contains 427 proposed build candidates. The initial `tools/build-rpk-catalog.sh` has recipes for jq, ethtool and iperf3. A catalog entry, an upstream tarball, a host build, a signed repository object and an installed firmware tool are distinct states; the other catalog proposals must not be represented as completed ports.

## API and CLI surface comparison

Actual management routes are defined in `sdk/management/web.c`. Read aliases include `/api/v1/session`, `/capabilities`, `/overview`, `/interfaces`, `/telemetry/events`, plus `/ui/state`, `/system/summary`, `/network/interfaces` and `/telemetry/{snapshot,stream}`. Generic native writes use `/settings/{read,apply,transaction,confirm,revert}`. The older `/wifi/{ssid,transaction,confirm,revert}` and `/config/transactions` family remain. Tailscale has status/login/logout/stop routes; diagnostics use the singular `/diagnostic`; the isolated terminal exposes open/read/write/resize/close. Do not infer a dedicated endpoint from a feature's presence in UI mockups.

The UI contract's proposed `/wifi`, `/devices`, `/network`, `/policies`, `/wireguard`, `/ssh/leases`, `/logs` and plural `/diagnostics/{tool}` are not all dedicated implemented routes. Some information comes through `/ui/state` and typed settings instead. There is no native paginated redacted journal adapter. SSH leases use the `sshlease` settings component. Actual adapters include `wifi`, `radio`, `zone`, `wan`, `dns`, `ipv6`, `routes`, `sqm`, `forward`, `rules`, `deviceblock`, `reserve`, `device-route`, `wireguard`, `tailscale`, `system`, `terminal`, `leds`, `services`, `sshlease` and `accelerator`.

XPKG dispatch is in `sdk/xpkg/main.c` (`sdk/rpk` is its compatibility directory symlink). Implemented commands include `-S`, `-Se`, `-Syu`, `-Sy`, `-Ss`, `-U`, `-Q`, `-Qi`, `-Qo`, `-Qk`, `-Rns`, `rollback`, `repo`, `trust update` and `firmware status`. The presence of `-Se` in dispatch does **not** establish correct ephemeral mode on persistent images: `--ephemeral` is discarded and workspace selection is currently marker-based. The 1.22/1.23 binaries reject `firmware install`; the separate signed read-only firmware checker does not write NAND. Candidate 1.28 implements download/install/status in `firmware.c` and completed the signed native upgrade and clean reboot on hardware. It authenticates release metadata before the image download, locks package/security/configuration writers, checks the bounded UBI target, writes the kernel volume, and verifies complete readback. Interrupted-update recovery acceptance and firmware/package-generation ABI coordination remain separate gates.

## Specification deviations and release gates

The final RPK specification's 32 MiB kernel-volume design ceiling differs from the deployed 48 MiB nominal static volume. Firmware admission must query and validate the actual named volume, never resize or format rootdata to satisfy a historical nominal size. Preserve boot/env and per-device calibration/MAC identity. No A/B or automatic kernel rollback is implemented.

Persistent package stores and accepted trust/snapshot state now have UBIFS-backed paths; older README statements describing everything as RAM-only are stale. Conversely, persistent mode does not complete the specification: simultaneous ephemeral mode, package kernel-module indexes, single-write NAND extraction, a measured reserved 6 MiB UBIFS floor, and firmware-to-target-generation coordination remain gaps. Current repository resolution downloads the bounded snapshot's candidate archives rather than lazily downloading only selected packages. Base-only networking without rootdata is required by RPK v1.2, while production schema-2 boot currently enters a labelled console recovery when persistent storage cannot mount/validate. This is a deliberate recovery behavior but an unmet base-networking acceptance item.

CPUFreq is compiled with a userspace default and automatic governors available. `docs/cpufreq-lx-timing.md` explicitly requires manual transition, clock/deadline, thermal/network correctness and load tests before automatic governors are selected. Their compilation is not governor validation. CPU idle is intentionally disabled. Firmware signing is not secure boot; physical privileged access can bypass package trust.

The management inventory conservatively reports `multi_bss_capacity: null`, `isolated_zones_verified: false`, `policy_verified: false`, and `safe_invalidation_verified: false`. These flags must not be relabelled as passing solely because adapters or kernel modules build. Older management documentation still contains RAM-trial and password-route statements that current persistent source supersedes; this audit uses current dispatch and implementation.

## Saved open-issue coverage

Saved issue snapshots are historical input, not a fresh server status check. BSP issues cover signed firmware upgrades (#8), UBI diagnostics (#7), service-readiness latency (#6), preloader BCH interpretation (#5), migration detach/resume (#4), and clean shutdown (#3). `ubinfo` is now staged, boot markers/phased services and ordered shutdown exist, but each issue's complete acceptance matrix remains separate. No issue is declared closed here.

Saved U-Boot issues cover timing (#7), optional high baud (#6), MTD parser/probe cleanup (#5), environment-map policy (#4), 115200 UART corruption (#3), reset (#2), and Fastmap lifecycle (#1). UART has new 1.22 evidence; both boot stages have attached via Fastmap, but the ten-cycle clean/unclean lifecycle gate remains. U-Boot implementation is a separate repository and is not established by a BSP package guard. Matching preloader-region readback hashes do not resolve BCH warnings. Full-page U-Boot DMA reads and ordinary signed firmware installation now have the limited hardware results above. Tagged raw-OOB bootloader writes require the original RAM writer; hardware power-loss recovery remains unaccepted.

## Packaging guard and its limits

`tools/pack-ram-rootfs.py` enforces this gate before compression. It accepts `--kernel-config PATH`; absent that option, the adjacent `linux-7.4-rc5/.config` must exist or packaging fails with an actionable message. Run independently after rootfs construction and effective Kconfig generation:

```sh
python3 tools/check-feature-preservation.py \
  --rootfs build/rootfs-tree --config build/linux-7.4-rc5/.config
python3 tools/test-feature-preservation.py
```

[features/baseline-1.22.json](features/baseline-1.22.json) preserves 730 regular-file paths and 1,167 enabled tristate symbols from the unchanged 1.22 configuration. The saved pre-1.22 rootfs manifest is a valid presence baseline because the subsequent 1.22 changes altered only existing getty/factory files. The baseline deliberately contains no credentials, configuration contents, private device identity or credential-bearing file hashes. The additional 41 required executable entrypoints cover aliases and critical tools that regular-file snapshots omit.

The guard rejects removed baseline files, broken/non-executable required tools, disabled symbols and built-in-to-module changes. Firmware absolute symlinks are resolved within staging rather than against the host. Module-to-built-in changes and file-content updates are permitted. Intentional removals require an explicit reviewed baseline/manifest change; there is no command-line bypass list. The check does not prove that changed binaries retain every API, nor does it verify secrets/calibration continuity or actual board behavior. Continue the full rootfs validator, firmware-blob checks, image checks and feature-specific tests. Do not promote an untested candidate to the verified baseline simply to make packaging pass.
