// SPDX-License-Identifier: GPL-2.0-only
/* Bounded, read-only MEMREAD diagnostic. No erase/program/file-mode ioctls. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <mtd/mtd-abi.h>

static uint32_t table[256];
static uint32_t crc(uint32_t value, const unsigned char *data, size_t size)
{
	value = ~value;
	while (size--)
		value = table[(value ^ *data++) & 255] ^ (value >> 8);
	return ~value;
}
static uint64_t number(const char *arg)
{
	char *end;
	uint64_t value;
	errno = 0;
	value = strtoull(arg, &end, 0);
	if (errno || !*arg || *end || *arg == '-') {
		fprintf(stderr, "invalid numeric argument\n");
		exit(2);
	}
	return value;
}
static uint64_t nanoseconds(void)
{
	struct timespec t;
	if (clock_gettime(CLOCK_MONOTONIC, &t)) {
		perror("clock_gettime");
		exit(1);
	}
	return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
int main(int argc, char **argv)
{
	struct mtd_info_user info;
	struct mtd_read_req request;
	struct stat st;
	unsigned char *data = NULL, *oob = NULL;
	uint64_t start, pages, bytes, spare, begin, elapsed;
	uint32_t data_crc, oob_crc, all_crc;
	int fd = -1, ret = 1;

	if (argc != 5 || (strcmp(argv[4], "raw") && strcmp(argv[4], "bch"))) {
		fprintf(stderr, "usage: %s MTD-device offset pages raw|bch\n", argv[0]);
		return 2;
	}
	start = number(argv[2]);
	pages = number(argv[3]);
	if (!pages || pages > 2048 || start % 2048)
		return 2;
	bytes = pages * 2048;
	spare = pages * 64;
	fd = open(argv[1], O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0 || fstat(fd, &st)) {
		perror("open physical MTD");
		goto out;
	}
	if (!S_ISCHR(st.st_mode)) {
		fprintf(stderr, "expected a physical MTD character device\n");
		goto out;
	}
	if (ioctl(fd, MEMGETINFO, &info)) {
		perror("MEMGETINFO");
		goto out;
	}
	if (info.type != MTD_NANDFLASH || info.writesize != 2048 ||
	    info.oobsize != 64 || start >= info.size || bytes > info.size - start) {
		fprintf(stderr, "unsupported geometry or out-of-range read\n");
		goto out;
	}
	data = malloc(bytes);
	oob = malloc(spare);
	if (!data || !oob)
		goto out;
	memset(&request, 0, sizeof(request));
	request.start = start;
	request.len = bytes;
	request.ooblen = spare;
	request.usr_data = (uintptr_t)data;
	request.usr_oob = (uintptr_t)oob;
	request.mode = !strcmp(argv[4], "raw") ? MTD_OPS_RAW : MTD_OPS_PLACE_OOB;
	begin = nanoseconds();
	if (ioctl(fd, MEMREAD, &request) && errno != EUCLEAN) {
		perror("MEMREAD");
		goto out;
	}
	elapsed = nanoseconds() - begin;
	if (request.len != bytes || request.ooblen != spare ||
	    request.ecc_stats.uncorrectable_errors) {
		fprintf(stderr, "short or uncorrectable read\n");
		goto out;
	}
	for (unsigned i = 0; i < 256; i++) {
		uint32_t value = i;
		for (unsigned j = 0; j < 8; j++)
			value = (value >> 1) ^ ((value & 1) ? 0xedb88320U : 0);
		table[i] = value;
	}
	data_crc = crc(0, data, bytes);
	oob_crc = crc(0, oob, spare);
	all_crc = crc(data_crc, oob, spare);
	printf("bytes=%" PRIu64 " oob=%" PRIu64 " ns=%" PRIu64
	       " main_crc32=%08" PRIx32 " oob_crc32=%08" PRIx32
	       " combined_crc32=%08" PRIx32 " corrected=%u failed=%u\n",
	       bytes, spare, elapsed, data_crc, oob_crc, all_crc,
	       request.ecc_stats.corrected_bitflips,
	       request.ecc_stats.uncorrectable_errors);
	ret = 0;
out:
	free(data);
	free(oob);
	if (fd >= 0)
		close(fd);
	return ret;
}
