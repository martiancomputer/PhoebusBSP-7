// SPDX-License-Identifier: GPL-2.0-only
// Validate the actual ioctl payload without requiring privileged host devices.
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <assert.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
static int fixture_stat(int fd, struct stat *st)
{
    (void)fd;
    st->st_mode = S_IFBLK;
    st->st_rdev = makedev(250,3);
    return 0;
}
static int fixture_ioctl(int fd, unsigned long op, ...);
#define fstat fixture_stat
#define ioctl fixture_ioctl
#define main mapper_main
#include "system-map.c"
#undef main
#undef ioctl
#undef fstat

static FILE *image, *original;
static unsigned int loads, swaps;
static int fail_load;
static int fixture_ioctl(int fd, unsigned long op, ...)
{
    (void)fd;
    va_list ap;
    va_start(ap,op);
    struct dm_ioctl *io=va_arg(ap,struct dm_ioctl *);
    va_end(ap);
    if (op==DM_DEV_SUSPEND) {
        assert(!(io->flags&DM_SUSPEND_FLAG));
        assert(io->flags&DM_SKIP_LOCKFS_FLAG);
        swaps++;
        return 0;
    }
    assert(op==DM_TABLE_LOAD && io->flags&DM_READONLY_FLAG);
    if (fail_load) return -1;
    loads++;
    assert(io->data_size<=sizeof(table.buf));
    unsigned offset=io->data_start, sector=0;
    for (unsigned i=0;i<io->target_count;i++) {
        assert(offset%8==0 && offset<io->data_size);
        struct dm_target_spec *t=(void *)(table.buf+offset);
        assert(!strcmp(t->target_type,"linear"));
        assert(t->sector_start==sector && t->length);
        unsigned start;
        assert(sscanf((char *)(t+1),"250:3 %u",&start)==1);
        if (original) {
            assert(!fseek(image,start*512L,SEEK_SET));
            assert(!fseek(original,sector*512L,SEEK_SET));
            for (unsigned k=0;k<t->length;k++) {
                unsigned char a[512], b[512];
                assert(fread(a,1,sizeof a,image)==sizeof a);
                assert(fread(b,1,sizeof b,original)==sizeof b);
                assert(!memcmp(a,b,sizeof a));
            }
        } else if (io->target_count==1) assert(start==0);
        sector+=t->length;
        offset+=t->next;
    }
    assert(offset==io->data_size);
    if(original) assert(fgetc(original)==EOF);
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc==3);
    image=fopen(argv[1],"rb");
    original=fopen(argv[2],"rb");
    assert(image && original);
    unsigned char h[88];
    assert(fread(h,1,sizeof h,image)==sizeof h);
    unsigned first=le32(h+80), bytes=le32(h+84);
    assert(valid_size(bytes) && first);
    assert(!activate(0,first,bytes));
    fclose(image);
    fclose(original);
    original=NULL;
    assert(!activate(0,1,LIMIT));
    assert(!activate(0,0,bytes));
    assert(loads==3 && swaps==3);
    fail_load=1;
    assert(activate(0,0,bytes)<0 && swaps==3);
    assert(!valid_size(0) && !valid_size(LIMIT+4096) && !valid_size(bytes-1));
    puts("PASS complete linear mapping, max capacity, RAM mapping and failed table load");
}
