#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read-only CPUFreq/LX timing smoke test using a host monotonic clock."""
import argparse
import json
import math
import statistics
import subprocess
import sys
import time


def estimate_rate(short, long, short_seconds, long_seconds):
    """Paired durations cancel approximately constant SSH overhead."""
    wall = long - short
    if wall <= 0 or long_seconds <= short_seconds:
        raise ValueError("invalid timing pair")
    return (long_seconds - short_seconds) / wall


def guest_elapsed(output):
    """/proc/uptime is CLOCK_BOOTTIME, with centisecond text precision."""
    lines = output.splitlines()
    if len(lines) != 2:
        raise ValueError("invalid guest uptime capture")
    if any(not line.split() for line in lines):
        raise ValueError("empty guest uptime sample")
    values = [float(line.split()[0]) for line in lines]
    if not all(math.isfinite(v) and v >= 0 for v in values) or values[1] <= values[0]:
        raise ValueError("guest clock did not advance monotonically")
    return values[1] - values[0]


def collect(args):
    ssh = ["ssh", "-S", args.socket, "-p", str(args.port),
           "-o", "BatchMode=yes", "-o", "ControlMaster=no"]

    def check_master():
        subprocess.run(ssh + ["-O", "check", args.host], check=True,
                       capture_output=True, text=True, timeout=10)

    def remote(cmd, timeout=15):
        start = time.monotonic_ns()
        result = subprocess.run(ssh + [args.host, cmd], check=True,
                                capture_output=True, text=True, timeout=timeout)
        return (time.monotonic_ns() - start) / 1e9, result.stdout

    check_master()
    snapshot = """for p in \
/sys/devices/system/clocksource/clocksource0/current_clocksource \
/sys/devices/system/clocksource/clocksource0/available_clocksource \
/sys/devices/system/cpu/cpufreq/policy*/related_cpus \
/sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq \
/sys/devices/system/cpu/cpufreq/policy*/scaling_governor; do
    if [ -r "$p" ]; then printf '%s=' "$p"; cat "$p"; fi
done"""
    _, before = remote(snapshot)
    rows = []
    for i in range(args.runs):
        # Alternate order to reduce bias from transient changes in host load.
        durations = [args.short, args.long]
        if i % 2:
            durations.reverse()
        samples = {n: remote(f"cat /proc/uptime; sleep {n}; cat /proc/uptime",
                             timeout=max(30, 3*n)) for n in durations}
        times = {n: samples[n][0] for n in durations}
        guest = {n: guest_elapsed(samples[n][1]) for n in durations}
        rate = estimate_rate(times[args.short], times[args.long],
                             guest[args.short], guest[args.long])
        deadline_rate = estimate_rate(times[args.short], times[args.long],
                                      args.short, args.long)
        rows.append({"run": i + 1, "short_wall_s": times[args.short],
                     "long_wall_s": times[args.long], "short_guest_s": guest[args.short],
                     "long_guest_s": guest[args.long], "guest_rate_ratio": rate,
                     "deadline_rate_ratio": deadline_rate})
        print(f"run {i+1}: guest/host rate {rate:.6f}", file=sys.stderr)
    _, after = remote(snapshot)
    check_master()
    median = statistics.median(r["guest_rate_ratio"] for r in rows)
    stable_snapshot = before == after
    passed = stable_snapshot and all(abs(r["guest_rate_ratio"] - 1.0) <= args.tolerance and
                                     abs(r["deadline_rate_ratio"] - 1.0) <= args.tolerance
                                     for r in rows)
    return {"host": args.host, "timing_reference": "host CLOCK_MONOTONIC versus guest CLOCK_BOOTTIME",
            "snapshot_before": before, "snapshot_after": after,
            "snapshot_unchanged": stable_snapshot, "short_requested_s": args.short,
            "long_requested_s": args.long, "tolerance_fraction": args.tolerance,
            "runs": rows, "median_guest_rate_ratio": median,
            "median_error_percent": (median - 1) * 100, "smoke_test_pass": passed}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--host", required=True)
    p.add_argument("--socket", required=True)
    p.add_argument("--port", type=int, default=22)
    p.add_argument("--short", type=int, default=2)
    p.add_argument("--long", type=int, default=10)
    p.add_argument("--runs", type=int, default=3)
    p.add_argument("--tolerance", type=float, default=0.02,
                   help="fractional rate error allowed for every pair (smoke test)")
    args = p.parse_args()
    if not (0 < args.short < args.long <= 60 and 1 <= args.runs <= 30 and 0 < args.tolerance < 1
            and 1 <= args.port <= 65535 and not args.host.startswith('-')):
        p.error("invalid duration, run count, port, host or tolerance")
    try:
        result = collect(args)
    except (OSError, subprocess.SubprocessError, ValueError) as exc:
        print(f"timing test could not complete: {exc}", file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2))
    return 0 if result["smoke_test_pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
