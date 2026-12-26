# RTL9607Cv2 CPU frequency and invariant LX timing

Phoebus supports 900 MHz (factory default), 1200 MHz, Normal Boost at 1400 MHz and Super Boost at 1600 MHz on the Archer AX10 v3. Boost is an opt-in overclock. These are project-supported settings, not manufacturer speed ratings. The platform does not adjust voltage.

## Timebase and transitions

The board uses the upstream Realtek Otto timer implementation, including native-endian register access. The relevant upstream discussion is https://lkml.iu.edu/hypermail/linux/kernel/2607.3/02875.html . Timers 0–3 provide one clockevent per VPE; the separate counter at the existing board timer resource supplies the clocksource and scheduler clock. The input is LX, divided to 3,125,000 Hz. A 28-bit counter wraps about every 85.9 seconds; the kernel clocksource and scheduler-clock infrastructure extend that counter.

The platform clock provider preserves unrelated PLL fields and accepts 900, 1200, 1400 and 1600 MHz targets. Transitions into and out of Super Boost use 100 MHz increments, with delays outside the register lock. The driver preserves the independent OCP1 clock field. No intermediate frequency is selectable. It refuses transitions if LX setup fails or the counter does not advance, and refuses unsupported CPU/CMU divider configurations. No PLL initialization sequence, DDR changes or voltage programming is introduced.

GIC is not registered as a clocksource or scheduler clock on this DT profile. Its fallback clockevents retain the upstream rate-change notifier, with the cached rate updated for subsequent CPU hotplug. LX clockevents have higher priority and their deadlines do not scale with the CPU. The target configuration does not enable CP0 Count as a clocksource or clockevent. Existing MIPS CPUFreq notification adjusts delay-loop calibration; governors, OPP and cpufreq-dt algorithms remain upstream.

The four CPU nodes share one clock and an `opp-shared` table. The initial governor is `userspace`; automatic governors are compiled but must not be selected until manual transition tests pass. Standard boost control is required to admit the supported boost rates.

## Thermal integration

The existing SoC temperature reader also registers with the standard thermal framework through hwmon. A DT passive trip at 70°C with 5°C hysteresis binds the generic CPUFreq cooling device. This is a conservative engineering test constraint, not a manufacturer-specified silicon limit. No unsupported sensor or voltage value is invented.

## Hardware acceptance procedure

Keep recovery and a serial console available. Boot only into RAM. Do not change NAND, saved environment or installed U-Boot for these tests.

1. Confirm `current_clocksource` is `realtek_otto_timer`, and inspect `/proc/interrupts` and per-CPU clockevent devices for LX timer activity.
2. Confirm one CPUFreq policy, `related_cpus` containing `0 1 2 3`, `userspace` governor, and boost initially disabled. Check available non-turbo frequencies are 900000 and 1200000 kHz.
3. Check the thermal zone temperature and CPU cooling-device binding. Verify no sensor-read or timer initialization errors in dmesg.
4. At 900 MHz, run the independent host-clock timing checker over an existing SSH control connection:

   ```sh
   python3 tools/check-timekeeping.py --host '<user>@<router>' --socket '<control-socket>' --runs 5 --short 2 --long 20
   ```

5. Manually select 1200000 kHz with standard CPUFreq sysfs or cpupower, then repeat the independent test. Repeat at 900000 kHz. For boost validation, explicitly select Normal Boost at 1400000 kHz first. Check the effective policy ceiling at each stage. After validation, test Super Boost at 1600000 kHz separately and verify rollback to 1400000 kHz and then 900000 kHz.
6. Compare longer wall-clock intervals, including several 28-bit timer wraps, against an independent host. Exercise short timer deadlines, monotonic reads, networking and CPU hotplug during repeated manual transitions. Suspend/resume is not validated by this work.
7. Run bounded computational correctness and thermal/network load tests at each OPP. Retain raw results with build artifacts. Do not enable automatic governors if monotonicity, timer delivery, delay calibration or thermal constraints fail.

The host checker is read-only and never changes a frequency or connects to a device without explicit host/socket arguments. Its paired guest uptime and sleep measurements compare both clock advancement and timer deadlines against host CLOCK_MONOTONIC, cancelling approximately constant SSH overhead; they are a smoke test, not a substitute for transition-boundary and long-duration measurements. Disagreement or high scheduling jitter must be investigated rather than reported as a pass.

## Management control

Configure → Performance uses the standard policy0 attributes. Factory
selection stays manual at 900 MHz. Automatic selection requires a positive
operator declaration that the timing checks above have passed on this
firmware. An old benchmark by itself does not validate a new kernel build.
Both boost levels require explicit manual approval and last only for
the current boot. Both userspace and performance support these rates.
Performance requests the selected ceiling subject to thermal limits.
Dynamic governors remain restricted to non-boost rates.
Super Boost requires a sensor reading below 67 °C at admission. This
check does not change the kernel passive trip at 70 °C. The four-VPE RAM test verified 52,044 CRC blocks in 300 seconds at
1600 MHz with a peak of 57.2 °C. This test used direct PLL control.
The operator also reported hours of CPUFreq operation and could not
reproduce an earlier reset before a subsequent power outage interrupted
testing. The cause of the earlier reset remains unknown. The performance
governor integration has passed simulated transitions and browser tests.
On-board validation of that specific path is pending.
After reboot the factory policy applies unless a normal policy has been
confirmed instead. The adapter refuses unexpected CPU groups, a different
clocksource, unsupported rates and governors, or elevated clocks without
a usable sensor below the test threshold. It reads back the applied rate
for manual changes and the active governor for dynamic changes. Thermal
cooling remains a kernel function. No raw register writes are exposed.

Run the host-only adapter tests with `python3 sdk/management/tests/performance.py`
and the UI tests with `node sdk/management/tests/performance-ui.mjs`.
They use a temporary filesystem and synthetic telemetry. Do the actual
timing and thermal checks separately on the target.
