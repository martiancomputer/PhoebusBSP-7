/* filesystem_tests.c -- confined-root, traversal, temp/publish tests.
 *
 * POSIX-only scaffolding (mkdtemp + recursive cleanup); run on
 * Linux/macOS/FreeBSD.
 */
#include "tftp.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        ++checks;                                                           \
        if (!(cond)) {                                                      \
            ++failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b)                                                      \
    do {                                                                    \
        ++checks;                                                           \
        unsigned long long va_ = (unsigned long long)(a);                   \
        unsigned long long vb_ = (unsigned long long)(b);                   \
        if (va_ != vb_) {                                                   \
            ++failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s == %s (%llu != %llu)\n",         \
                    __FILE__, __LINE__, #a, #b, va_, vb_);                  \
        }                                                                   \
    } while (0)

/* ---- test scaffolding ---- */

static char base_dir[256];

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        perror("mkdir");
        exit(2);
    }
}

static void write_file(const char *path, const char *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_EXCL, 0644);
    if (fd < 0) {
        perror("open(w)");
        exit(2);
    }
    if (n > 0 && write(fd, data, n) != (ssize_t)n) {
        perror("write");
        exit(2);
    }
    (void)close(fd);
}

static void make_symlink(const char *target, const char *linkpath)
{
    if (symlink(target, linkpath) != 0) {
        perror("symlink");
        exit(2);
    }
}

/* Recursive delete; never follows symlinks. */
static void rmrf(const char *path)
{
    DIR *d = opendir(path);
    if (d != NULL) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            char sub[512];
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
                continue;
            }
            (void)snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
            rmrf(sub);
        }
        (void)closedir(d);
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static void setup(void)
{
    (void)snprintf(base_dir, sizeof(base_dir), "/tmp/tftpfs-XXXXXX");
    if (mkdtemp(base_dir) == NULL) {
        perror("mkdtemp");
        exit(2);
    }
}

static void teardown(void)
{
    rmrf(base_dir);
}

static void path_of(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
}

/* Counts entries in a directory (excluding . and ..). */
static int dir_count(const char *dir)
{
    int n = 0;
    DIR *d = opendir(dir);
    struct dirent *e;
    if (d == NULL) {
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
            ++n;
        }
    }
    (void)closedir(d);
    return n;
}

/* ---- tests ---- */

static void test_root_open(void)
{
    char err[128];
    tftp_root_t *root = NULL;
    char p[512];

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, err, sizeof(err)), 0);
    CHECK(root != NULL);
    fs_root_close(root);
    root = NULL;
    fs_root_close(NULL); /* must be a no-op */

    CHECK(fs_root_open("/nonexistent-dir-for-tftp-tests", &root, err,
                       sizeof(err)) != 0);
    CHECK(root == NULL);
}

static void test_read_basic(void)
{
    char err[128];
    char p[512];
    tftp_root_t *root = NULL;
    tftp_file_t f;
    uint64_t size = 0;

    path_of(p, sizeof(p), "%s", base_dir);
    make_dir(p);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    path_of(p, sizeof(p), "%s/hello.bin", base_dir);
    write_file(p, "abcdef", 6);

    path_of(p, sizeof(p), "%s/hello.bin", base_dir);
    CHECK_EQ(fs_open_read(root, "hello.bin", &f, &size), FS_OK);
    CHECK_EQ(size, 6);
    fs_root_close(root); /* closes open file handles too */
}

static void test_read_missing_and_dir(void)
{
    char err[128];
    char p[512];
    tftp_root_t *root = NULL;
    tftp_file_t f;
    uint64_t size;

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    CHECK_EQ(fs_open_read(root, "nope.bin", &f, &size), FS_NOT_FOUND);

    path_of(p, sizeof(p), "%s/adir", base_dir);
    make_dir(p);
    CHECK_EQ(fs_open_read(root, "adir", &f, &size), FS_ISDIR);

    /* subdirectory file works */
    path_of(p, sizeof(p), "%s/adir/x.txt", base_dir);
    write_file(p, "z", 1);
    CHECK_EQ(fs_open_read(root, "adir/x.txt", &f, &size), FS_OK);
    CHECK_EQ(size, 1);

    fs_root_close(root);
}

static void test_traversal_rejected(void)
{
    char err[128];
    char p[512];
    char outside[512];
    tftp_root_t *root = NULL;
    tftp_file_t f;
    uint64_t size;

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    /* a secret outside the root */
    path_of(outside, sizeof(outside), "%s-secret", base_dir);
    write_file(outside, "TOPSECRET", 9);

    /* direct .. traversal */
    CHECK_EQ(fs_open_read(root, "../tftpfs-XXXXXX-secret", &f, &size),
             FS_TRAVERSAL);
    CHECK_EQ(fs_open_read(root, "..", &f, &size), FS_TRAVERSAL);
    CHECK_EQ(fs_open_read(root, "a/../..", &f, &size), FS_TRAVERSAL);
    CHECK_EQ(fs_open_read(root, "/etc/passwd", &f, &size), FS_TRAVERSAL);

    /* symlink pointing outside the root */
    path_of(p, sizeof(p), "%s/leak", base_dir);
    make_symlink(outside, p);
    CHECK_EQ(fs_open_read(root, "leak", &f, &size), FS_TRAVERSAL);

    /* symlink to a directory outside, named like a file component */
    path_of(p, sizeof(p), "%s/subdir", base_dir);
    make_dir(p);
    path_of(p, sizeof(p), "%s/escape", base_dir);
    make_symlink(outside, p);
    CHECK_EQ(fs_open_read(root, "escape/../whatever", &f, &size),
             FS_TRAVERSAL);

    /* symlink INSIDE the root is still refused (no following at all) */
    path_of(p, sizeof(p), "%s/subdir/target", base_dir);
    write_file(p, "in", 2);
    path_of(p, sizeof(p), "%s/link-in", base_dir);
    make_symlink("subdir/target", p);
    CHECK_EQ(fs_open_read(root, "link-in", &f, &size), FS_TRAVERSAL);

    fs_root_close(root);
    (void)unlink(outside);
}

static void test_bad_paths(void)
{
    char err[128];
    char p[512];
    tftp_root_t *root = NULL;
    tftp_file_t f;
    uint64_t size;
    static const char *bad[] = {
        "",                        /* empty */
        "a//b",                    /* empty component */
        "a/",                      /* trailing empty component */
        "/abs",                    /* absolute */
        "con",                     /* reserved (case-insensitive below) */
        "CON", "nul", "COM1", "lpt9.txt", "aux.png",
        "a\\b",                    /* backslash */
        "a<b", "a>b", "a:b", "a\"b", "a|b", "a?b", "a*b",
        "a\x01" "b",                  /* control char */
        "a\x7f" "b",               /* DEL */
        "\xc3\x28",                /* invalid UTF-8 */
        "a/\xed\xa0\x80",          /* surrogate */
        "sub/../CON",
    };
    char longname[TFTP_FILENAME_MAX + 2];

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        CHECK_EQ(fs_open_read(root, bad[i], &f, &size),
                 bad[i][0] == '/' || strstr(bad[i], "/../") ? FS_TRAVERSAL : FS_BAD_PATH);
    }

    memset(longname, 'x', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    CHECK_EQ(fs_open_read(root, longname, &f, &size), FS_BAD_PATH);

    /* good UTF-8 name still works */
    path_of(p, sizeof(p), "%s/caf\xc3\xa9.txt", base_dir);
    write_file(p, "u", 1);
    CHECK_EQ(fs_open_read(root, "caf\xc3\xa9.txt", &f, &size), FS_OK);
    CHECK_EQ(size, 1);

    /* a legitimate file named "conf" is fine (prefix is not reserved) */
    path_of(p, sizeof(p), "%s/conf", base_dir);
    write_file(p, "ok", 2);
    CHECK_EQ(fs_open_read(root, "conf", &f, &size), FS_OK);

    fs_root_close(root);
}

static void test_write_publish_discard(void)
{
    char err[128];
    char p[512];
    tftp_root_t *root = NULL;
    tftp_write_open_t w;
    fs_status_t st;
    char buf[16];
    ssize_t r;
    int fd;

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    /* existing destination that must never be overwritten */
    path_of(p, sizeof(p), "%s/keep.bin", base_dir);
    write_file(p, "ORIGINAL", 8);

    /* upload a new name */
    st = fs_open_write(root, "new.bin", &w);
    CHECK_EQ(st, FS_OK);
    CHECK(dir_count(base_dir) == 2); /* keep.bin + one temp */
    CHECK(platform_file_valid(w.file));

    CHECK_EQ(platform_pwrite(w.file, (const uint8_t *)"DATA", 4, 0), 0);
    st = fs_publish(&w, "new.bin");
    CHECK_EQ(st, FS_OK);
    CHECK(dir_count(base_dir) == 2); /* keep.bin + new.bin */

    path_of(p, sizeof(p), "%s/new.bin", base_dir);
    fd = open(p, O_RDONLY);
    CHECK(fd >= 0);
    r = read(fd, buf, sizeof(buf));
    CHECK_EQ(r, 4);
    CHECK(memcmp(buf, "DATA", 4) == 0);
    (void)close(fd);

    /* temp name must be gone after publish */
    CHECK(dir_count(base_dir) == 2);

    /* publishing over an existing name must fail without touching it */
    st = fs_open_write(root, "raced.bin", &w);
    CHECK_EQ(st, FS_OK);
    path_of(p, sizeof(p), "%s/raced.bin", base_dir);
    write_file(p, "ORIGINAL", 8);
    CHECK_EQ(platform_pwrite(w.file, (const uint8_t *)"EVIL", 4, 0), 0);
    st = fs_publish(&w, "raced.bin");
    CHECK_EQ(st, FS_EXISTS);
    fs_discard(&w);
    fd = open(p, O_RDONLY);
    CHECK(fd >= 0);
    r = read(fd, buf, sizeof(buf));
    CHECK_EQ(r, 8);
    CHECK(memcmp(buf, "ORIGINAL", 8) == 0);
    (void)close(fd);

    CHECK_EQ(unlink(p), 0);

    /* discard removes the temp and leaves no litter */
    st = fs_open_write(root, "never.bin", &w);
    CHECK_EQ(st, FS_OK);
    CHECK(dir_count(base_dir) == 3);
    fs_discard(&w);
    fs_discard(&w); /* idempotent */
    CHECK(dir_count(base_dir) == 2);

    /* upload into a missing subdirectory fails cleanly */
    st = fs_open_write(root, "nosub/x.bin", &w);
    CHECK(st == FS_NOT_FOUND || st == FS_ACCESS);
    CHECK(dir_count(base_dir) == 2); /* no temp litter left behind */

    fs_root_close(root);
}

static void test_write_traversal_rejected(void)
{
    char err[128];
    char p[512];
    tftp_root_t *root = NULL;
    tftp_write_open_t w;

    path_of(p, sizeof(p), "%s", base_dir);
    CHECK_EQ(fs_root_open(p, &root, &err[0], sizeof(err)), 0);

    CHECK_EQ(fs_open_write(root, "../escape.bin", &w), FS_TRAVERSAL);
    CHECK_EQ(fs_open_write(root, "/escape.bin", &w),
             FS_TRAVERSAL);
    CHECK_EQ(fs_open_write(root, "bad\\name.bin", &w), FS_BAD_PATH);
    CHECK_EQ(fs_open_write(root, "", &w), FS_BAD_PATH);
    /* dir component traversal */
    CHECK_EQ(fs_open_write(root, "sub/../../x", &w), FS_TRAVERSAL);

    CHECK(dir_count(base_dir) == 0); /* nothing was created */
    fs_root_close(root);
}

static void test_size_check(void)
{
    CHECK_EQ(fs_size_check(0, 100), FS_OK);
    CHECK_EQ(fs_size_check(100, 100), FS_OK);
    CHECK_EQ(fs_size_check(101, 100), FS_TOO_BIG);
    CHECK_EQ(fs_size_check(0, 0), FS_OK);
    CHECK_EQ(fs_size_check(1, 0), FS_TOO_BIG);
    CHECK_EQ(fs_size_check(1, UINT64_MAX), FS_OK);
}

int main(void)
{
    setup();
    test_root_open();
    teardown();
    setup();
    test_read_basic();
    teardown();
    setup();
    test_read_missing_and_dir();
    teardown();
    setup();
    test_traversal_rejected();
    teardown();
    setup();
    test_bad_paths();
    teardown();
    setup();
    test_write_publish_discard();
    teardown();
    setup();
    test_write_traversal_rejected();
    teardown();
    test_size_check();

    printf("filesystem_tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
