#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>

/* Exercise a deferred initial DATA send and a deferred retransmission. */
ssize_t sendto(int fd, const void *buffer, size_t size, int flags,
               const struct sockaddr *address, socklen_t length)
{
    static unsigned calls135, calls200;
    const uint8_t *data = buffer;
    ssize_t (*real_sendto)(int, const void *, size_t, int,
                          const struct sockaddr *, socklen_t) =
        dlsym(RTLD_NEXT, "sendto");

    if (size >= 4 && data[0] == 0 && data[1] == 3) {
        unsigned block = ((unsigned)data[2] << 8) | data[3];
        if ((block == 135 && calls135++ == 0) ||
            (block == 200 && calls200++ == 1)) {
            errno = ENOBUFS;
            return -1;
        }
    }
    return real_sendto(fd, buffer, size, flags, address, length);
}
