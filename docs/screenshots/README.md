# Console screenshots

Captured on 2026-12-12 from the management UI in SDK commit
`9b9e827a46afd8e1876b545fe994b4c3c1a5a99c` (UI bundle 1.9).

The desktop originals use a **3840 × 2160 virtual browser viewport**. README
previews use tighter browser captures of the content or a 1920 × 1080 login
viewport. These are direct browser screenshots, with no generated replacement
artwork, altered controls or retouched measurements.

## Resource monitor

[![Four logical CPU traces, memory, temperature and system load](resource-monitor.jpg)](resource-monitor-4k.jpg)

## Sign-in

[![Administrator password login](login.jpg)](login-4k.jpg)

## Traffic

[![WAN throughput and system/network instrumentation](traffic.jpg)](traffic-4k.jpg)

## Radio settings

[![Dual-band channel, width and transmit-power configuration](radio-settings.jpg)](radio-settings-4k.jpg)

## Data and privacy

All telemetry and configuration values shown here are **synthetic examples**,
provided by a local development fixture through the existing API response shapes.
The UI assets are the same assets used by the firmware. No production router
configuration was changed to produce these screenshots.

Example network addresses use documentation/benchmark ranges; client names and
SSIDs are generic. No real host names, MAC addresses, passwords, SSH keys, VPN
identity or account information is included. Unreported sensors and unsupported
statistics retain their normal unavailable display.

The plotted values are illustrations of the interface. They are not measurements
of RAM consumption, latency, radio range, CPU overhead or forwarding throughput.
The fixture and capture-session files are private development artifacts and are
not firmware components. Screenshots are documentation assets, outside the
firmware's management asset directory and packaging inputs.

For future captures, serve the current UI with sanitized fixture responses,
allow the normal telemetry stream to populate history, check the displayed
connection state, and capture through the browser at the stated viewport size.
Do not insert fabricated readings into a live router or publish live sessions.
