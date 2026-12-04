// SPDX-License-Identifier: GPL-2.0-only
/* Explicit, bounded, unprivileged RAM/CPU correctness test. Never auto-started. */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

static volatile sig_atomic_t stop;
static long peak_temperature = -100001;
static void stopped(int sig) { (void)sig; stop = 1; }

static uint32_t crc32_bytes(const unsigned char *p, size_t n)
{
	uint32_t crc = ~0U;
	for (size_t i = 0; i < n; i++) {
		crc ^= p[i];
		for (unsigned j = 0; j < 8; j++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
	}
	return ~crc;
}

static double now(void)
{
	struct timespec t;
	if (clock_gettime(CLOCK_MONOTONIC, &t)) { perror("clock_gettime"); exit(1); }
	return t.tv_sec + t.tv_nsec / 1e9;
}

static unsigned long available_kib(void)
{
	char line[256];
	unsigned long value = 0;
	FILE *f = fopen("/proc/meminfo", "r");
	if (!f) return 0;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "MemAvailable: %lu kB", &value) == 1) break;
	fclose(f);
	return value;
}

static int thermal_ok(void)
{
	char path[128], name[48];
	long temperature;
	for (unsigned i = 0; i < 8; i++) {
		snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%u/name", i);
		FILE *f = fopen(path, "r");
		if (!f) continue;
		int match = fgets(name, sizeof(name), f) && !strcmp(name, "rtl9607c\n");
		fclose(f);
		if (!match) continue;
		snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%u/temp1_input", i);
		f = fopen(path, "r");
		if (!f) return 0;
		int valid = fscanf(f, "%ld", &temperature) == 1;
		fclose(f);
		if (valid && temperature > peak_temperature) peak_temperature = temperature;
		/* Conservative test guard, not a claimed silicon temperature limit. */
		return valid && temperature >= -100000 && temperature < 70000;
	}
	return 0;
}

int main(int argc, char **argv)
{
	unsigned cpu, seconds, mib;
	char *end;
	if (argc != 4) {
		fprintf(stderr, "usage: clock-stress CPU SECONDS MIB\nCPU 0..3, SECONDS 1..600, MIB 1/16/32\n");
		return 2;
	}
	unsigned long values[3];
	for (unsigned i = 0; i < 3; i++) {
		errno = 0;
		values[i] = strtoul(argv[i + 1], &end, 10);
		if (errno || end == argv[i + 1] || *end || values[i] > 1000000) return 2;
	}
	cpu = values[0]; seconds = values[1]; mib = values[2];
	if (cpu > 3 || !seconds || seconds > 600 || (mib != 1 && mib != 16 && mib != 32)) return 2;
	if (available_kib() < (mib + 48UL) * 1024) {
		fputs("Insufficient memory headroom; test not started\n", stderr); return 1;
	}
	if (!thermal_ok()) {
		fputs("SoC thermal guard unavailable or at/above 70 C; test not started\n", stderr);
		return 1;
	}
	cpu_set_t set;
	CPU_ZERO(&set); CPU_SET(cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set)) { perror("sched_setaffinity"); return 1; }
	size_t bytes = (size_t)mib * 1048576;
	unsigned char *data = malloc(bytes);
	if (!data) { perror("malloc"); return 1; }
	uint32_t state = 0x12345678;
	for (size_t i = 0; i < bytes; i++) {
		state = state * 1664525U + 1013904223U;
		data[i] = state >> 24;
	}
	const uint32_t expected = mib == 1 ? 0xe0a14d88U : mib == 16 ? 0xafa201c3U : 0xae9a333bU;
	signal(SIGTERM, stopped); signal(SIGINT, stopped);
	double start = now();
	unsigned passes = 0;
	do {
		uint32_t got = crc32_bytes(data, bytes);
		if (got != expected) {
			fprintf(stderr, "FAIL cpu=%u expected=%08x observed=%08x\n", cpu, expected, got);
			free(data); return 1;
		}
		passes++;
		if (available_kib() < 48UL * 1024) {
			fputs("Memory guard triggered\n", stderr); free(data); return 1;
		}
		if (!thermal_ok()) {
			fputs("SoC thermal guard triggered\n", stderr); free(data); return 1;
		}
	} while (!stop && now() - start < seconds);
	struct rusage usage;
	if (getrusage(RUSAGE_SELF, &usage)) { perror("getrusage"); free(data); return 1; }
	double user_s = usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6;
	double system_s = usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6;
	printf("{\"cpu\":%u,\"mib\":%u,\"passes\":%u,\"seconds\":%.3f,\"crc32\":\"%08x\","
	       "\"user_s\":%.3f,\"system_s\":%.3f,\"maxrss_kib\":%ld,\"peak_millicelsius\":%ld,\"cancelled\":%s}\n",
	       cpu, mib, passes, now() - start, expected, user_s, system_s,
	       usage.ru_maxrss, peak_temperature, stop ? "true" : "false");
	free(data);
	return stop ? 130 : 0;
}
