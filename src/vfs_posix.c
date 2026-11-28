#define _XOPEN_SOURCE 700
#include "keel.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { keel_file base; int fd; } pfile;

static long p_read(keel_file *f, void *buf, size_t n, uint64_t off) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(((pfile *)f)->fd, (char *)buf + got, n - got, (off_t)(off + got));
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) break;
        got += (size_t)r;
    }
    return (long)got;
}

static int p_write(keel_file *f, const void *buf, size_t n, uint64_t off) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = pwrite(((pfile *)f)->fd, (const char *)buf + done, n - done, (off_t)(off + done));
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        done += (size_t)r;
    }
    return 0;
}

static int p_sync(keel_file *f) { return fsync(((pfile *)f)->fd); }
static int p_nosync(keel_file *f) { (void)f; return 0; }
static int p_truncate(keel_file *f, uint64_t size) { return ftruncate(((pfile *)f)->fd, (off_t)size); }

static int64_t p_size(keel_file *f) {
    struct stat st;
    if (fstat(((pfile *)f)->fd, &st) < 0) return -1;
    return (int64_t)st.st_size;
}

static void p_close(keel_file *f) { close(((pfile *)f)->fd); free(f); }

static const keel_file_ops ops_sync = { p_read, p_write, p_sync, p_truncate, p_size, p_close };
static const keel_file_ops ops_nosync = { p_read, p_write, p_nosync, p_truncate, p_size, p_close };

static keel_file *open_with(const char *name, const keel_file_ops *ops) {
    int fd = open(name, O_RDWR | O_CREAT, 0644);
    if (fd < 0) return NULL;
    pfile *p = malloc(sizeof *p);
    if (!p) { close(fd); return NULL; }
    p->base.ops = ops;
    p->fd = fd;
    return &p->base;
}

static keel_file *open_sync(keel_vfs *v, const char *name) { (void)v; return open_with(name, &ops_sync); }
static keel_file *open_nosync(keel_vfs *v, const char *name) { (void)v; return open_with(name, &ops_nosync); }

static keel_vfs vfs_sync = { open_sync };
static keel_vfs vfs_nosync = { open_nosync };

keel_vfs *keel_vfs_posix(void) { return &vfs_sync; }
keel_vfs *keel_vfs_posix_nosync(void) { return &vfs_nosync; }
