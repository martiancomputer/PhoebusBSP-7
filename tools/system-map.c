// SPDX-License-Identifier: GPL-2.0-only
// A read-only view of the *same* bytes unpacked by U-Boot. No persistent state.
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/loop.h>
#include <linux/fs.h>
#include <mtd/ubi-user.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define SQ "/system.sqfs"
#define TARGET "/system"
#define KERNEL "/dev/ubi0_0"
#define SOURCE "/dev/ubiblock0_0"
#define NAME "phoebus-system"
#define LIMIT (32U << 20)
#define RUN 120U
#define TABLE_BYTES (96U << 10)

static int ctl;
static union { struct dm_ioctl h; char buf[TABLE_BYTES]; } table;
static struct dm_ioctl *init_table(void)
{
    struct dm_ioctl *h = &table.h;
    memset(h, 0, sizeof(*h));
    h->version[0] = DM_VERSION_MAJOR;
    h->data_start = h->data_size = sizeof(*h);
    h->flags = DM_READONLY_FLAG;
    strcpy(h->name, NAME);
    return h;
}

static int command(unsigned long op)
{
    return ioctl(ctl, op, init_table());
}

// RAM is one contiguous loop target. In firmware, each 60 KiB run is
// followed by one sector of deflate framing, except for the last run.
static int activate(int src, uint32_t first, uint32_t bytes)
{
    struct stat st;
    struct dm_ioctl *h = init_table();
    uint32_t sectors = bytes / 512;
    if (fstat(src, &st) || !S_ISBLK(st.st_mode)) return -1;
    for (uint32_t i = 0; i < sectors;) {
        uint32_t n = sectors - i;
        if (first && n > RUN) n = RUN;
        if (h->data_size + 128 > TABLE_BYTES) return -1;
        struct dm_target_spec *s = (void *)(table.buf + h->data_size);
        memset(s, 0, 128);
        s->sector_start = i;
        s->length = n;
        strcpy(s->target_type, "linear");
        s->next = 128;
        snprintf((char *)(s+1), 128-sizeof(*s), "%u:%u %u",
                 major(st.st_rdev), minor(st.st_rdev), first+i+i/RUN);
        h->data_size += s->next;
        h->target_count++;
        i += n;
    }
    if (ioctl(ctl, DM_TABLE_LOAD, h)) return -1;
    // Resume implicitly suspends and swaps the prepared table in-kernel.
    // Never leave a mounted filesystem suspended across userspace calls.
    h = init_table();
    h->flags |= DM_SKIP_LOCKFS_FLAG;
    if (!ioctl(ctl, DM_DEV_SUSPEND, h)) return 0;
    command(DM_TABLE_CLEAR);
    command(DM_DEV_SUSPEND);
    return -1;
}

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 |
           (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

static int same(int a, int b, uint32_t len, int copy)
{
    static unsigned char x[65536], y[65536];
    for (uint32_t pos = 0; pos < len;) {
        int n = len-pos > sizeof x ? sizeof x : len-pos;
        if (pread(a,x,n,pos) != n) return -1;
        if (copy) {
            if (pwrite(b,x,n,pos) != n) return -1;
        } else if (pread(b,y,n,pos) != n || memcmp(x,y,n)) return -1;
        pos += n;
    }
    return 0;
}

static int valid_size(uint64_t size)
{
    return size >= (1U << 20) && size <= LIMIT && !(size % 4096);
}

static int node(char *path, size_t size)
{
    if (command(DM_DEV_STATUS)) return -errno;
    if (!(table.h.flags & DM_ACTIVE_PRESENT_FLAG) ||
        !(table.h.flags & DM_READONLY_FLAG) ||
        (table.h.flags & (DM_SUSPEND_FLAG|DM_INACTIVE_PRESENT_FLAG))) return -EINVAL;
    snprintf(path, size, "/dev/dm-%u", minor((dev_t)table.h.dev));
    return 0;
}

static int attribute(const char *path, const char *expected)
{
    char buf[64];
    int fd = open(path,O_RDONLY|O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd,buf,sizeof buf);
    close(fd);
    return n == (ssize_t)strlen(expected) && !memcmp(buf,expected,n);
}

// This runs before stage two mounts proc and sysfs. Never attach a volume
// here. Rescue, maintenance and explicit RAM boots must stay independent.
static int eligible(void)
{
    char buf[4096], *arg, *save;
    int allowed = 0;
    if (mount("proc","/proc","proc",MS_RDONLY,NULL)) return 0;
    int fd = open("/proc/cmdline",O_RDONLY|O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd,buf,sizeof buf);
    if (fd >= 0) close(fd);
    if (umount("/proc") || n <= 0 || n >= (ssize_t)sizeof buf) return 0;
    buf[n] = 0;
    for (arg=strtok_r(buf," \t\n",&save); arg; arg=strtok_r(NULL," \t\n",&save)) {
        if (!strcmp(arg,"maintenance=1") || !strcmp(arg,"system_ram=1")) return 0;
        if (!strcmp(arg,"ubi.mtd=system") || !strncmp(arg,"ubi.mtd=system,",15))
            allowed = 1;
    }
    if (!allowed || mount("sysfs","/sys","sysfs",MS_RDONLY,NULL)) return 0;
    allowed = attribute("/sys/class/ubi/ubi0_0/name","kernel\n") &&
              attribute("/sys/class/ubi/ubi0_0/type","static\n") &&
              attribute("/sys/class/ubi/ubi0_0/corrupted","0\n") &&
              attribute("/sys/class/ubi/ubi0_0/upd_marker","0\n");
    return !umount("/sys") && allowed;
}

static int boot(void)
{
    struct stat st;
    char path[64];
    unsigned char hdr[88];
    int ram = open(SQ, O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (ram < 0 || fstat(ram,&st) || !S_ISREG(st.st_mode) ||
        !valid_size(st.st_size) || st.st_nlink != 1) return -1;
    int vol = open(KERNEL,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (vol < 0 || read(vol,hdr,sizeof hdr) != sizeof hdr ||
        memcmp(hdr,"\x27\x05\x19\x56",4) ||
        memcmp(hdr+64,"\x1f\x8b\x08\x04",4) ||
        memcmp(hdr+76,"P1",2) || le32(hdr+84) != st.st_size) return -1;
    uint32_t first = le32(hdr+80), bytes = st.st_size;
    if (!first || first >= 131072) return -1;
    struct ubi_blkcreate_req req = {0};
    if (ioctl(vol,UBI_IOCVOLCRBLK,&req)) return -1;
    int block = open(SOURCE,O_RDONLY|O_CLOEXEC|O_NOFOLLOW), mapped = -1;
    uint64_t capacity;
    uint32_t sectors = bytes/512;
    if (block < 0 || ioctl(block,BLKGETSIZE64,&capacity) ||
        first + sectors + (sectors-1)/RUN > capacity/512 ||
        command(DM_DEV_CREATE)) goto undo;
    if (activate(block, first, bytes) || node(path,sizeof path)) goto remove_map;
    mapped = open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    // Compare every byte through the actual mapping before mounting anything.
    if (mapped < 0 || same(mapped,ram,bytes,0) ||
        mount(path,TARGET,"squashfs",MS_RDONLY|MS_NODEV,NULL)) goto remove_map;
    if (unlink(SQ)) perror("system-map: RAM image retained");
    puts("system-map: verified read-only firmware mapping");
    return 0;
remove_map:
    if (mapped >= 0) close(mapped);
    command(DM_DEV_REMOVE);
undo:
    if (block >= 0) close(block);
    ioctl(vol,UBI_IOCVOLRMBLK);
    return -1;
}

static int enough_ram(uint64_t size)
{
    FILE *fp = fopen("/proc/meminfo","r");
    char line[128];
    unsigned long avail = 0;
    if (!fp) return 0;
    while (fgets(line,sizeof line,fp))
        if (sscanf(line,"MemAvailable: %lu kB",&avail) == 1) break;
    fclose(fp);
    return avail >= size/1024 + 32768;
}

// XPKG calls this under its install locks, before advancing its rollback
// floor or opening the volume for an update. No operation here writes UBI.
static int pin(void)
{
    char path[64];
    struct stat st, dev;
    uint64_t bytes;
    int status = node(path,sizeof path);
    if (status) return status == -ENXIO ? 0 : -1;
    int disk = open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (disk < 0 || fstat(disk,&dev) || stat(TARGET,&st) ||
        dev.st_rdev != st.st_dev || ioctl(disk,BLKGETSIZE64,&bytes) ||
        !valid_size(bytes)) return -1;
    int vol = open(KERNEL,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (vol < 0) return -1;
    if (table.h.target_count != 1) {
        if (!enough_ram(bytes)) return -1;
        int ram = memfd_create(NAME,MFD_CLOEXEC|MFD_ALLOW_SEALING);
        if (ram < 0 || same(disk,ram,bytes,1) ||
            fcntl(ram,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL) ||
            same(disk,ram,bytes,0)) return -1;
        int lc = open("/dev/loop-control",O_RDWR|O_CLOEXEC);
        int id = lc < 0 ? -1 : ioctl(lc,LOOP_CTL_GET_FREE);
        if (id < 0) return -1;
        snprintf(path,sizeof path,"/dev/loop%d",id);
        int loop = open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        struct loop_config config = {.fd=ram};
        config.info.lo_flags = LO_FLAGS_READ_ONLY|LO_FLAGS_AUTOCLEAR;
        if (loop < 0 || ioctl(loop,LOOP_CONFIGURE,&config) ||
            activate(loop,0,bytes) || same(disk,ram,bytes,0)) return -1;
    }
    if (ioctl(vol,UBI_IOCVOLRMBLK) && errno != ENODEV) return -1;
    puts("system-map: verified RAM backing for firmware update");
    return 0;
}

int main(int argc, char **argv)
{
    if (getuid() || geteuid() || argc != 2) return 2;
    ctl = open("/dev/mapper/control",O_RDWR|O_CLOEXEC|O_NOFOLLOW);
    if (ctl < 0) return 1;
    if (!strcmp(argv[1],"boot")) return !eligible() || boot() != 0;
    if (!strcmp(argv[1],"pin")) return !!pin();
    return 2;
}
