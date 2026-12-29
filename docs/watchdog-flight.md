# RTL9607C watchdog diagnostics (1.73)

Read the live snapshot as root using `cat /proc/rtl_flight`. Reading it does not kick the watchdog. The four existing watchdog threads publish progress on their normal wakeups. Boot prints a summary and repeats it with four VPE rows on the sixth coordinator check for the existing kernel relay.

| Field | Interpretation |
|---|---|
| marker_valid, marker | Platform readl value before watchdog initialization. The boot chain can change it. Watchdog enable writes 0x0d itself, so this marker cannot prove a timeout. |
| reserved | 1 if the page reservation succeeded. Zero disables warm-reset storage while live diagnostics remain available. |
| previous, exception | Sequence of the latest retained record and a retained fault if available. Zero means no usable record. |
| ms, beat_ms, beats | Monotonic milliseconds since boot, last heartbeat timestamp and count. Use unsigned 32-bit differences within a boot. |
| mhz | Clock decoded at initialization and after CPUFreq transitions. Direct PLL writes outside CPUFreq are not tracked. |
| missing, streak | Hex bitmap with bit N for VPE N and overlapping missed-check streak. The coordinator checks VPEs 1–3. Peers can flag bit 0 for a late coordinator. |
| cs | Low 32 bits of Linux's per-CPU context switch count. |
| arms, delta, arm_j | LX one-shot programs, latest delta in 3.125 MHz counter ticks and low 32 bits of jiffies at programming. |
| irq, done, irq_j, null | LX interrupt entries, returns from the handler, last IRQ jiffies and missing callback count. A single snapshot can catch an active IRQ. Compare multiple records. |

The second and fourth overlapping misses escalate. No new timers, work queues, IPIs, periodic SSH probes or flash logging. A lost heartbeat can reflect delayed scheduling, missing interrupts or another stall. An idle CPU can legitimately have no pending clock event. Compare progress across VPEs with the receiver timeline.

## Retention

On the 256 MiB target one page at physical 192 MiB is reserved before boot allocation. It lies outside the normal kernel, compressed input and bootloader relocation ranges. Two alternating slots per VPE, four fault slots and separate panic, restart, first-miss and frequency slots occupy 3,328 bytes. Uncached writes publish the validity word last. Each slot has a format tag and CRC32. The next boot consumes validated slots once. No record drives boot decisions. The latest sample and a retained Oops or panic are reported, preferring an Oops over a subsequent panic. A DDR retrain, power cut or early bootloader write can destroy evidence.

Record reasons 1–9 are sample, first miss, continued miss, recovery, Oops, panic, orderly restart notification, late coordinator and CPUFreq change. A restart notification only marks intent. Sequence numbers are local to a boot. Retention is best effort until tested through the complete board reset chain.

## Existing receiver

Use the updated tools/phoebus-watch.py in the existing private incident job on the collector. It consumes rtl-diag records from the kernel and netconsole channels. A first miss goes into the timeline. Escalations, missing handlers, a late coordinator or a retained fault trigger an incident. The summary includes up to 96 diagnostic rows and the full window remains in compressed streams. Raw addresses stay out of the searchable summary. No panic-time network transmitter is enabled by this change.
