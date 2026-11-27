/* filesystem.c -- portable, confined access to the serving roots.
 *
 * Path handling rules (identical wire behavior on every host OS):
 *   - only regular files are ever served or created
 *   - absolute paths, ".." components, empty components, control
 *     characters, malformed UTF-8 and Windows-reserved device names are
 *     rejected before anything is opened
 *   - POSIX: component-by-component openat() with O_NOFOLLOW, so a symlink
 *     anywhere on the path (including the final file) cannot be followed
 *   - Windows: every path component is opened and checked for reparse
 *     points (symlinks/junctions) before the next one is used, and the
 *     final open is re-checked the same way; no string-prefix shortcut
 *   - uploads go to a unique temp file (exclusive creation) and are
 *     published atomically without ever replacing an existing file
 */
#include "tftp.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

static int dup_cloexec(int fd);
#endif

struct tftp_root {
#ifdef _WIN32
    HANDLE dir;
    wchar_t wpath[TFTP_PATH_MAX]; /* normalized, no trailing slash */
#else
    int dirfd;
#endif
};

static uint32_t g_temp_counter = 1u;

/* ---- path validation (shared by both backends) ---- */

static fs_status_t validate_chars(const char *rel, size_t len)
{
    size_t i;
    if (!tftp_utf8_valid(rel, len)) {
        return FS_BAD_PATH;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)rel[i];
        if (c < 0x20u || c == 0x7Fu) {
            return FS_BAD_PATH; /* control characters */
        }
        switch (c) {
        /* Backslash and Windows-hostile characters are rejected everywhere
         * so every host OS applies identical rules. */
        case (unsigned char)'\\':
        case (unsigned char)'<':
        case (unsigned char)'>':
        case (unsigned char)':':
        case (unsigned char)'"':
        case (unsigned char)'|':
        case (unsigned char)'?':
        case (unsigned char)'*':
            return FS_BAD_PATH;
        default:
            break;
        }
    }
    return FS_OK;
}

/* Case-insensitive compare of a component against reserved device names
 * (optionally followed by ".ext"), e.g. "CON", "nul.txt", "COM1.bak". */
static int is_reserved_win_name(const char *comp, size_t len)
{
    static const char *const names[] = {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
        "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8",
        "LPT9"
    };
    size_t base = len;
    size_t i;
    for (i = 0; i < len; i++) {
        if (comp[i] == '.') {
            base = i;
            break;
        }
    }
    if (base == 0u || base > 4u) {
        return 0;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const char *n = names[i];
        size_t j;
        int eq = 1;
        for (j = 0; j < base; j++) {
            char a = comp[j];
            char b = n[j];
            if (a >= 'a' && a <= 'z') {
                a = (char)(a - 'a' + 'A');
            }
            if (b != a) {
                eq = 0;
                break;
            }
        }
        if (eq && n[base] == '\0') {
            return 1;
        }
    }
    return 0;
}

static fs_status_t validate_rel(const char *rel)
{
    size_t len = strlen(rel);
    size_t start = 0;
    size_t i;
    fs_status_t st;

    if (len == 0u) {
        return FS_BAD_PATH;
    }
    if (len > TFTP_FILENAME_MAX) {
        return FS_BAD_PATH;
    }
    if (rel[0] == '/') {
        return FS_TRAVERSAL; /* absolute path */
    }
    st = validate_chars(rel, len);
    if (st != FS_OK) {
        return st;
    }
    for (i = 0; i <= len; i++) {
        if (i == len || rel[i] == '/') {
            size_t clen = i - start;
            if (clen == 0u) {
                return FS_BAD_PATH; /* empty component */
            }
            if (clen == 2u && rel[start] == '.' && rel[start + 1u] == '.') {
                return FS_TRAVERSAL;
            }
            if (!(clen == 1u && rel[start] == '.') &&
                is_reserved_win_name(rel + start, clen)) {
                return FS_BAD_PATH;
            }
            start = i + 1u;
        }
    }
    return FS_OK;
}

#if !defined(_WIN32)
/* ============================ POSIX ============================ */

static void close_fd(int fd)
{
    if (fd >= 0) {
        (void)close(fd);
    }
}

static fs_status_t map_open_errno(int e)
{
    switch (e) {
    case ELOOP:
        return FS_TRAVERSAL;
    case ENOENT:
    case ENOTDIR:
        return FS_NOT_FOUND;
    case EACCES:
    case EPERM:
        return FS_ACCESS;
    case ENOSPC:
    case EDQUOT:
        return FS_NO_SPACE;
    case EEXIST:
        return FS_EXISTS;
    default:
        return FS_IO;
    }
}

/* Walks `rel` (already validated) one component at a time with O_NOFOLLOW.
 * On success, *out_parent is an OWNED directory fd for the parent of the
 * final component (always safe to close) and *out_last points into rel. */
static fs_status_t posix_traverse(tftp_root_t *root, const char *rel,
                                  int *out_parent, const char **out_last)
{
    size_t len = strlen(rel);
    size_t start = 0;
    size_t i;
    int cur;
    int owned = 0; /* cur differs from root->dirfd */

    cur = root->dirfd;
    for (i = 0; i <= len; i++) {
        if (i == len || rel[i] == '/') {
            size_t clen = i - start;
            if (clen == 0u) {
                if (owned) {
                    close_fd(cur);
                }
                return FS_BAD_PATH;
            }
            if (i < len) {
                /* intermediate directory component */
                int next;
                if (clen == 2u && rel[start] == '.' &&
                    rel[start + 1u] == '.') {
                    if (owned) {
                        close_fd(cur);
                    }
                    return FS_TRAVERSAL;
                }
                if (clen == 1u && rel[start] == '.') {
                    start = i + 1u;
                    continue; /* "." stays in the current directory */
                }
                char component[TFTP_FILENAME_MAX + 1];
                memcpy(component, rel + start, clen);
                component[clen] = '\0';
                next = openat(cur, component,
                              O_RDONLY | O_NOFOLLOW | O_DIRECTORY |
                                  O_CLOEXEC);
                if (next < 0) {
                    fs_status_t st = map_open_errno(errno);
                    if (owned) {
                        close_fd(cur);
                    }
                    return st;
                }
                if (owned) {
                    close_fd(cur);
                }
                cur = next;
                owned = 1;
            } else {
                /* final component */
                if (clen == 2u && rel[start] == '.' &&
                    rel[start + 1u] == '.') {
                    if (owned) {
                        close_fd(cur);
                    }
                    return FS_TRAVERSAL;
                }
                if (!owned) {
                    /* give the caller a private fd so publish/discard can
                     * close it without touching the root handle */
                    int dup_fd = dup_cloexec(cur);
                    if (dup_fd < 0) {
                        return FS_IO;
                    }
                    cur = dup_fd;
                    owned = 1;
                }
                *out_parent = cur;
                *out_last = rel + start;
                return FS_OK;
            }
            start = i + 1u;
        }
    }
    return FS_BAD_PATH; /* unreachable */
}

static int dup_cloexec(int fd)
{
#ifdef F_DUPFD_CLOEXEC
    return fcntl(fd, F_DUPFD_CLOEXEC, 0);
#else
    return dup(fd);
#endif
}

fs_status_t fs_open_read(tftp_root_t *root, const char *rel, tftp_file_t *out,
                         uint64_t *size)
{
    int parent;
    const char *last;
    int fd;
    struct stat st;
    fs_status_t rc = validate_rel(rel);
    if (rc != FS_OK) {
        return rc;
    }
    rc = posix_traverse(root, rel, &parent, &last);
    if (rc != FS_OK) {
        return rc;
    }
    fd = openat(parent, last, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    close_fd(parent);
    if (fd < 0) {
        return map_open_errno(errno);
    }
    if (fstat(fd, &st) != 0) {
        close_fd(fd);
        return FS_IO;
    }
    if (S_ISDIR(st.st_mode)) {
        close_fd(fd);
        return FS_ISDIR;
    }
    if (!S_ISREG(st.st_mode)) {
        close_fd(fd);
        return FS_NOTREG;
    }
    *out = fd;
    *size = (uint64_t)st.st_size;
    return FS_OK;
}

fs_status_t fs_open_write(tftp_root_t *root, const char *rel,
                          tftp_write_open_t *out)
{
    int parent;
    const char *last;
    struct stat st;
    int tries;
    fs_status_t rc;

    memset(out, 0, sizeof(*out));
    out->file = TFTP_INVALID_FILE;
    out->parent = TFTP_INVALID_DIR;
    out->tmpname[0] = '\0';

    rc = validate_rel(rel);
    if (rc != FS_OK) {
        return rc;
    }
    rc = posix_traverse(root, rel, &parent, &last);
    if (rc != FS_OK) {
        return rc;
    }

    /* Refuse early when the destination name is taken (any type, including
     * a dangling symlink). The publish step re-checks atomically. */
    if (fstatat(parent, last, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        close_fd(parent);
        return FS_EXISTS;
    }

    for (tries = 0; tries < 8; tries++) {
        char tmp[TFTP_TEMP_NAME_MAX];
        int fd;
        uint32_t r1 = platform_rand32();
        uint32_t r2 = platform_rand32();
        (void)snprintf(tmp, sizeof(tmp), "tftp-%08x-%08x-%04x.tmp",
                       (unsigned)r1, (unsigned)r2,
                       (unsigned)(g_temp_counter++ & 0xFFFFu));
        fd = openat(parent, tmp,
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    0644);
        if (fd >= 0) {
            out->file = fd;
            out->parent = parent;
            memcpy(out->tmpname, tmp, strlen(tmp) + 1u);
            return FS_OK;
        }
        if (errno != EEXIST) {
            fs_status_t st2 = map_open_errno(errno);
            close_fd(parent);
            return st2;
        }
    }
    close_fd(parent);
    return FS_IO; /* could not find a unique temp name */
}

fs_status_t fs_publish(tftp_write_open_t *w, const char *rel)
{
    size_t len = strlen(rel);
    size_t start = 0;
    size_t i;
    char lastbuf[TFTP_FILENAME_MAX + 2u];
    size_t last_len = 0;
    fs_status_t rc;

    /* locate the final component (validated at open time; unchanged since) */
    for (i = 0; i <= len; i++) {
        if (i == len || rel[i] == '/') {
            size_t clen = i - start;
            if (clen == 0u) {
                return FS_BAD_PATH;
            }
            if (i == len) {
                last_len = clen;
            }
            start = i + 1u;
        }
    }
    if (last_len > TFTP_FILENAME_MAX) {
        return FS_BAD_PATH;
    }
    memcpy(lastbuf, rel + (len - last_len), last_len);
    lastbuf[last_len] = '\0';

    platform_file_close(w->file);
    w->file = TFTP_INVALID_FILE;

    /* link() is atomic and fails with EEXIST when the destination name is
     * taken: a no-clobber publish without renameat2 support. */
    if (linkat(w->parent, w->tmpname, w->parent, lastbuf, 0) == 0) {
        (void)unlinkat(w->parent, w->tmpname, 0);
        rc = FS_OK;
    } else {
        rc = map_open_errno(errno);
        (void)unlinkat(w->parent, w->tmpname, 0);
    }
    if (rc == FS_OK) {
        /* best-effort directory sync so the name survives a crash */
        int dfd = openat(w->parent, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            (void)fsync(dfd);
            close_fd(dfd);
        }
    }
    close_fd(w->parent);
    w->parent = TFTP_INVALID_DIR;
    return rc;
}

void fs_discard(tftp_write_open_t *w)
{
    if (platform_file_valid(w->file)) {
        platform_file_close(w->file);
        w->file = TFTP_INVALID_FILE;
    }
    if (w->parent >= 0) {
        (void)unlinkat(w->parent, w->tmpname, 0);
        close_fd(w->parent);
        w->parent = TFTP_INVALID_DIR;
    }
    w->tmpname[0] = '\0';
}

int fs_root_open(const char *path, tftp_root_t **out, char *err, size_t errcap)
{
    tftp_root_t *root = (tftp_root_t *)malloc(sizeof(*root));
    int fd;
    struct stat st;
    if (root == NULL) {
        (void)snprintf(err, errcap, "out of memory");
        return -1;
    }
    fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        (void)snprintf(err, errcap, "cannot open %s: %s", path,
                       strerror(errno));
        free(root);
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        (void)snprintf(err, errcap, "%s is not a directory", path);
        close_fd(fd);
        free(root);
        return -1;
    }
    root->dirfd = fd;
    *out = root;
    return 0;
}

void fs_root_close(tftp_root_t *root)
{
    if (root != NULL) {
        close_fd(root->dirfd);
        free(root);
    }
}

#else
/* ============================ Windows ============================ */

static fs_status_t map_win_error(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return FS_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
        return FS_ACCESS;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return FS_EXISTS;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_QUOTA_EXCEEDED:
        return FS_NO_SPACE;
    default:
        return FS_IO;
    }
}

/* Opens an intermediate directory component and verifies it is a real
 * directory, not a reparse point (symlink/junction). */
static fs_status_t win_check_dir(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                        FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
                           NULL);
    BY_HANDLE_FILE_INFORMATION fi;
    fs_status_t st;
    if (h == INVALID_HANDLE_VALUE) {
        return map_win_error(GetLastError());
    }
    if (!GetFileInformationByHandle(h, &fi)) {
        (void)CloseHandle(h);
        return FS_IO;
    }
    if (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        st = FS_TRAVERSAL;
    } else if (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        st = FS_OK;
    } else {
        st = FS_NOT_FOUND; /* a file where a directory is required */
    }
    (void)CloseHandle(h);
    return st;
}

struct win_ctx {
    wchar_t path[TFTP_PATH_MAX * 2u]; /* accumulated prefix */
    size_t path_len;
    tftp_file_t file;
    uint64_t size;
    wchar_t dst_full[TFTP_PATH_MAX * 2u];
    wchar_t tmp_full[TFTP_PATH_MAX * 2u];
};

/* Appends "\comp" to ctx->path; fails when the buffer would overflow. */
static fs_status_t win_append_comp(struct win_ctx *c, const wchar_t *comp)
{
    size_t clen = wcslen(comp);
    size_t cap = sizeof(c->path) / sizeof(c->path[0]);
    if (c->path_len + clen + 2u >= cap) {
        return FS_NOT_FOUND; /* path too long */
    }
    c->path[c->path_len] = L'\\';
    memcpy(c->path + c->path_len + 1u, comp, clen * sizeof(wchar_t));
    c->path_len += clen + 1u;
    c->path[c->path_len] = L'\0';
    return FS_OK;
}

/* Splits validated `rel` into wide components and calls `cb` per
 * component. cb returns FS_OK to continue. */
typedef fs_status_t (*win_comp_cb)(struct win_ctx *c, const wchar_t *comp,
                                   int is_last);

static fs_status_t win_walk(tftp_root_t *root, const char *rel,
                            win_comp_cb cb, struct win_ctx *c)
{
    wchar_t wrel[TFTP_FILENAME_MAX + 2u];
    wchar_t comp[TFTP_FILENAME_MAX + 2u];
    size_t rlen = strlen(rel);
    size_t i;
    size_t start = 0;
    fs_status_t st;

    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, rel, (int)rlen,
                            wrel,
                            (int)(sizeof(wrel) / sizeof(wrel[0]) - 1)) <= 0) {
        return FS_BAD_PATH;
    }
    wrel[rlen] = L'\0';

    for (i = 0; i <= rlen; i++) {
        if (i == rlen || rel[i] == '/') {
            size_t clen = i - start;
            size_t j;
            if (clen == 0u) {
                return FS_BAD_PATH;
            }
            for (j = 0; j < clen; j++) {
                comp[j] = wrel[start + j];
            }
            comp[clen] = L'\0';
            st = cb(c, comp, (i == rlen) ? 1 : 0);
            if (st != FS_OK) {
                return st;
            }
            start = i + 1u;
        }
    }
    return FS_OK;
}

static fs_status_t win_read_cb(struct win_ctx *c, const wchar_t *comp,
                               int is_last)
{
    fs_status_t st = win_append_comp(c, comp);
    if (st != FS_OK) {
        return st;
    }
    if (!is_last) {
        return win_check_dir(c->path);
    }
    {
        HANDLE h = CreateFileW(c->path, GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        BY_HANDLE_FILE_INFORMATION fi;
        if (h == INVALID_HANDLE_VALUE) {
            return map_win_error(GetLastError());
        }
        if (!GetFileInformationByHandle(h, &fi)) {
            (void)CloseHandle(h);
            return FS_IO;
        }
        if (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            (void)CloseHandle(h);
            return FS_TRAVERSAL;
        }
        if (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            (void)CloseHandle(h);
            return FS_ISDIR;
        }
        if (fi.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) {
            (void)CloseHandle(h);
            return FS_NOTREG;
        }
        c->file = h;
        c->size = ((uint64_t)fi.nFileSizeHigh << 32) | fi.nFileSizeLow;
        return FS_OK;
    }
}

fs_status_t fs_open_read(tftp_root_t *root, const char *rel, tftp_file_t *out,
                         uint64_t *size)
{
    struct win_ctx ctx;
    fs_status_t rc = validate_rel(rel);
    if (rc != FS_OK) {
        return rc;
    }
    memset(&ctx, 0, sizeof(ctx));
    {
        size_t n = wcslen(root->wpath);
        if (n + 1u >= sizeof(ctx.path) / sizeof(ctx.path[0])) {
            return FS_BAD_PATH;
        }
        memcpy(ctx.path, root->wpath, (n + 1u) * sizeof(wchar_t));
        ctx.path_len = n;
    }
    rc = win_walk(root, rel, win_read_cb, &ctx);
    if (rc != FS_OK) {
        return rc;
    }
    *out = ctx.file;
    *size = ctx.size;
    return FS_OK;
}

/* Called with c->path = parent directory. Captures the destination path
 * (must not exist) and leaves c->path as the parent dir for the temp. */
static fs_status_t win_write_cb(struct win_ctx *c, const wchar_t *comp,
                                int is_last)
{
    size_t clen = wcslen(comp);
    size_t cap = sizeof(c->dst_full) / sizeof(c->dst_full[0]);
    if (!is_last) {
        fs_status_t st = win_append_comp(c, comp);
        if (st != FS_OK) {
            return st;
        }
        return win_check_dir(c->path);
    }
    if (c->path_len + clen + 2u >= cap) {
        return FS_BAD_PATH;
    }
    memcpy(c->dst_full, c->path, c->path_len * sizeof(wchar_t));
    c->dst_full[c->path_len] = L'\\';
    memcpy(c->dst_full + c->path_len + 1u, comp, clen * sizeof(wchar_t));
    c->dst_full[c->path_len + 1u + clen] = L'\0';
    if (GetFileAttributesW(c->dst_full) != INVALID_FILE_ATTRIBUTES) {
        return FS_EXISTS;
    }
    return FS_OK;
}

fs_status_t fs_open_write(tftp_root_t *root, const char *rel,
                          tftp_write_open_t *out)
{
    struct win_ctx ctx;
    fs_status_t rc;
    int tries;

    memset(out, 0, sizeof(*out));
    out->file = TFTP_INVALID_FILE;
    out->parent = TFTP_INVALID_DIR;
    out->tmpname[0] = '\0';

    rc = validate_rel(rel);
    if (rc != FS_OK) {
        return rc;
    }
    memset(&ctx, 0, sizeof(ctx));
    {
        size_t n = wcslen(root->wpath);
        if (n + 1u >= sizeof(ctx.path) / sizeof(ctx.path[0])) {
            return FS_BAD_PATH;
        }
        memcpy(ctx.path, root->wpath, (n + 1u) * sizeof(wchar_t));
        ctx.path_len = n;
    }
    rc = win_walk(root, rel, win_write_cb, &ctx);
    if (rc != FS_OK) {
        return rc;
    }

    for (tries = 0; tries < 8; tries++) {
        wchar_t tmpbase[TFTP_TEMP_NAME_MAX];
        uint32_t r1 = platform_rand32();
        uint32_t r2 = platform_rand32();
        int n;
        (void)snprintf(out->tmpname, sizeof(out->tmpname),
                       "tftp-%08x-%08x-%04x.tmp", (unsigned)r1, (unsigned)r2,
                       (unsigned)(g_temp_counter++ & 0xFFFFu));
        n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out->tmpname,
                                -1, tmpbase,
                                (int)(sizeof(tmpbase) / sizeof(tmpbase[0])));
        if (n <= 0) {
            return FS_IO;
        }
        if (ctx.path_len + (size_t)n + 2u >=
            sizeof(ctx.tmp_full) / sizeof(ctx.tmp_full[0])) {
            return FS_BAD_PATH;
        }
        memcpy(ctx.tmp_full, ctx.path, ctx.path_len * sizeof(wchar_t));
        ctx.tmp_full[ctx.path_len] = L'\\';
        memcpy(ctx.tmp_full + ctx.path_len + 1u, tmpbase,
               (size_t)n * sizeof(wchar_t));

        out->file = CreateFileW(ctx.tmp_full, GENERIC_WRITE, FILE_SHARE_READ,
                                NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                NULL);
        if (platform_file_valid(out->file)) {
            (void)wcscpy(out->tmp_full, ctx.tmp_full);
            (void)wcscpy(out->dst_full, ctx.dst_full);
            /* keep a handle on the destination directory for publish */
            out->parent = CreateFileW(
                ctx.path, 0,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (out->parent == TFTP_INVALID_DIR) {
                platform_file_close(out->file);
                out->file = TFTP_INVALID_FILE;
                (void)DeleteFileW(ctx.tmp_full);
                return FS_IO;
            }
            return FS_OK;
        }
        {
            DWORD e = GetLastError();
            if (e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) {
                return map_win_error(e);
            }
        }
    }
    return FS_IO; /* no unique temp name found */
}

fs_status_t fs_publish(tftp_write_open_t *w, const char *rel)
{
    /* rel is unchanged since open (session-owned string); the destination
     * path was fully validated and captured then. */
    (void)rel;
    platform_file_close(w->file);
    w->file = TFTP_INVALID_FILE;

    /* no MOVEFILE_REPLACE_EXISTING: fails when the destination exists */
    if (MoveFileExW(w->tmp_full, w->dst_full, 0)) {
        (void)CloseHandle(w->parent);
        w->parent = TFTP_INVALID_DIR;
        return FS_OK;
    }
    {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS) {
            (void)CloseHandle(w->parent);
            w->parent = TFTP_INVALID_DIR;
            return FS_EXISTS;
        }
        (void)DeleteFileW(w->tmp_full);
        (void)CloseHandle(w->parent);
        w->parent = TFTP_INVALID_DIR;
        return FS_IO;
    }
}

void fs_discard(tftp_write_open_t *w)
{
    if (platform_file_valid(w->file)) {
        platform_file_close(w->file);
        w->file = TFTP_INVALID_FILE;
    }
    if (w->tmpname[0] != '\0') {
        (void)DeleteFileW(w->tmp_full);
    }
    if (w->parent != TFTP_INVALID_DIR) {
        (void)CloseHandle(w->parent);
        w->parent = TFTP_INVALID_DIR;
    }
    w->tmpname[0] = '\0';
}

int fs_root_open(const char *path, tftp_root_t **out, char *err, size_t errcap)
{
    tftp_root_t *root = (tftp_root_t *)malloc(sizeof(*root));
    wchar_t wpath[TFTP_PATH_MAX];
    wchar_t finalpath[TFTP_PATH_MAX * 2u];
    HANDLE h;
    BY_HANDLE_FILE_INFORMATION fi;
    DWORD n;

    if (root == NULL) {
        (void)snprintf(err, errcap, "out of memory");
        return -1;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath,
                            (int)(sizeof(wpath) / sizeof(wpath[0]))) <= 0) {
        (void)snprintf(err, errcap, "invalid root path encoding: %s", path);
        free(root);
        return -1;
    }
    h = CreateFileW(wpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                  FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        (void)snprintf(err, errcap, "cannot open %s (error %lu)", path,
                       (unsigned long)GetLastError());
        free(root);
        return -1;
    }
    if (!GetFileInformationByHandle(h, &fi) ||
        !(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        (void)snprintf(err, errcap, "%s is not a directory", path);
        (void)CloseHandle(h);
        free(root);
        return -1;
    }
    n = GetFinalPathNameByHandleW(h, finalpath,
                                  (DWORD)(sizeof(finalpath) /
                                          sizeof(finalpath[0])),
                                  0);
    if (n == 0 || n >= sizeof(finalpath) / sizeof(finalpath[0])) {
        (void)snprintf(err, errcap, "cannot resolve %s", path);
        (void)CloseHandle(h);
        free(root);
        return -1;
    }
    if (n + 1u > sizeof(root->wpath) / sizeof(root->wpath[0])) {
        (void)snprintf(err, errcap, "root path too long: %s", path);
        (void)CloseHandle(h);
        free(root);
        return -1;
    }
    memcpy(root->wpath, finalpath, (size_t)n * sizeof(WCHAR));
    root->wpath[n] = L'\0';
    root->dir = h; /* keep the handle: wpath is derived from it */
    *out = root;
    return 0;
}

void fs_root_close(tftp_root_t *root)
{
    if (root != NULL) {
        if (root->dir != INVALID_HANDLE_VALUE) {
            (void)CloseHandle(root->dir);
        }
        free(root);
    }
}

#endif /* Windows backend */

fs_status_t fs_size_check(uint64_t size, uint64_t max)
{
    if (size > max) {
        return FS_TOO_BIG;
    }
    return FS_OK;
}
