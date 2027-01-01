/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_KEY_IMPORT_H
#define OPENIPC_KEY_IMPORT_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/* The SDK publishes gs.import with a rename, after closing gs.import.part.
 * Claim the complete upload under a temporary name: a concurrent second upload
 * must never replace the inode being validated. Resume a claim after restart.
 * Pairing bytes are never loaded into the UI process. */
static inline int openipc_claim_key(int base)
{
    const char *incoming = "gs.import", *pending = ".gs.pending";
    struct stat st;
    if (fstatat(base, pending, &st, AT_SYMLINK_NOFOLLOW)) {
        if (errno != ENOENT) return -1;
        if (fstatat(base, incoming, &st, AT_SYMLINK_NOFOLLOW))
            return errno == ENOENT ? 0 : -1;
        if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid()) return -1;
        if (renameat(base, incoming, base, pending)) return -1;
    }
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != geteuid()) return -1;
    int fd = openat(base, pending, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat actual;
    int result = -1;
    if (!fstat(fd, &actual) && actual.st_dev == st.st_dev && actual.st_ino == st.st_ino &&
        S_ISREG(actual.st_mode) && actual.st_nlink == 1 && actual.st_uid == geteuid()) {
        mode_t mode = actual.st_mode & 07777;
        if (actual.st_size != 64 || (mode != 0644 && mode != 0600)) {
            /* An incomplete pairing file must never replace the last working one. */
            unlinkat(base, pending, 0);
        } else if (!fchmod(fd, 0600) && !fsync(fd) &&
                   !renameat(base, pending, base, "gs.key")) {
            (void)fsync(base);
            result = 1;
        }
    }
    close(fd);
    return result;
}

static inline int openipc_import_key(const char *dir)
{
    int base = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (base < 0) return -1;
    /* Tinkerglass writes uploads with mode 0644. Restrict only our own
     * data directory, including the SDK's temporary upload, before use. */
    struct stat st;
    int result = -1;
    if (!fstat(base, &st) && st.st_uid == geteuid() &&
        ((st.st_mode & 07777) == 0700 || !fchmod(base, 0700)))
        result = openipc_claim_key(base);
    close(base);
    return result;
}
#endif
