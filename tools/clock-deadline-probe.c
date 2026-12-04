// SPDX-License-Identifier: GPL-2.0-only
/* Bounded userspace timer probe. Frequency changes belong to the operator. */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static int64_t stamp(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) { perror("clock_gettime"); exit(1); }
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

int main(int argc, char **argv)
{
    unsigned long v[2];
    char *end;
    if (argc != 3) return 2;
    for (unsigned i = 0; i < 2; i++) {
        errno = 0; v[i] = strtoul(argv[i+1], &end, 10);
        if (errno || end == argv[i+1] || *end) return 2;
    }
    if (v[0] > 3 || v[1] < 1 || v[1] > 30) return 2;
    cpu_set_t mask; CPU_ZERO(&mask); CPU_SET(v[0], &mask);
    if (sched_setaffinity(0, sizeof(mask), &mask)) { perror("affinity"); return 1; }
    int64_t start = stamp(), previous = start, latest = start, maximum = 0;
    unsigned backward = 0, early = 0, samples = v[1] * 1000;
    for (unsigned i = 1; i <= samples; i++) {
        int64_t due = start + (int64_t)i * 1000000;
        struct timespec deadline = { .tv_sec = due / 1000000000,
                                     .tv_nsec = due % 1000000000 };
        int ret;
        do { ret = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL); }
        while (ret == EINTR);
        if (ret) return 1;
        latest = stamp();
        if (latest < previous) backward++;
        if (latest < due) early++;
        if (latest - due > maximum) maximum = latest - due;
        previous = latest;
    }
    printf("{\"cpu\":%lu,\"samples\":%u,\"backward\":%u,\"early\":%u,"
           "\"max_lateness_ns\":%" PRId64 ",\"guest_duration_ns\":%" PRId64 "}\n",
           v[0], samples, backward, early, maximum, latest-start);
    return backward || early ? 1 : 0;
}
