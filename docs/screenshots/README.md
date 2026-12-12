# Phoebus Management 1.16

**Firmware 1.47** · [SDK source](https://github.com/martiancomputer/Phoebus-SDK/tree/7843dff5d600c21d49dcf355727adb5d7fe30ec3/management/ui) · [BSP-7](../../README.md)

These captures use the shipped HTML, CSS and JavaScript in an isolated browser.
Each 1920 × 1080 preview links to a 3840 × 2160 capture. The browser rendered
a 1920 × 1080 CSS viewport at 2× pixel density.

The local API fixture supplies synthetic telemetry, documentation addresses,
example clients and terminal output. These images illustrate the interface.
Use the [hardware verification notes](../../README.md#status-and-limits) for
observations from a physical board.

## Observe

### Resource monitor

Follow four logical CPU traces alongside memory, SoC temperature and load.

[![Resource monitor in Phoebus Management](resource-monitor.jpg)](resource-monitor-4k.jpg)

### Traffic

Compare WAN download and upload history with link state, radio activity and hardware flows.

[![Traffic in Phoebus Management](traffic.jpg)](traffic-4k.jpg)

### Topology

Follow a client from its network to direct WAN, a WireGuard profile or a Tailscale exit.

[![Topology in Phoebus Management](topology.jpg)](topology-4k.jpg)

## Configure

### Radio settings

Compare requested and operating width, then inspect power, beamforming and OFDMA by band.

[![Radio settings in Phoebus Management](radio-settings.jpg)](radio-settings-4k.jpg)

### Performance

Inspect the shared CPUFreq policy, governor, clocksource and measured temperature.

[![Performance in Phoebus Management](performance.jpg)](performance-4k.jpg)

## Access and remote administration

### Sign in

The local management console uses a self-signed HTTPS certificate and Argon2id authentication.

[![Sign in in Phoebus Management](login.jpg)](login-4k.jpg)

### Tailscale

Manage peers, route advertisements, exit nodes and incoming connections independently.

[![Tailscale in Phoebus Management](tailscale.jpg)](tailscale-4k.jpg)

### Access & SSH

Set session limits and choose which accounts may connect over the tailnet.

[![Access & SSH in Phoebus Management](access-ssh.jpg)](access-ssh-4k.jpg)

### Terminal

The optional WebShell runs under a dedicated unprivileged account.

[![Terminal in Phoebus Management](terminal.jpg)](terminal-4k.jpg)

## Maintain

### Storage

See boot, environment, kernel, persistent data, usable space and UBI overhead on the same chart.

[![Storage in Phoebus Management](storage.jpg)](storage-4k.jpg)

### Packages & updates

Search the local package index and compare installed versions with the signed repository snapshot.

[![Packages & updates in Phoebus Management](packages.jpg)](packages-4k.jpg)
