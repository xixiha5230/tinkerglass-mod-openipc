/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int viewer_file_matches(const struct stat *self, int dir, const char *path)
{
    struct stat file;
    return !fstatat(dir, path, &file, AT_SYMLINK_NOFOLLOW) && S_ISREG(file.st_mode) &&
           self->st_dev == file.st_dev && self->st_ino == file.st_ino;
}

/* The same firmware can run two Tinkerglass layouts. Only accept the tree
 * containing this viewer, even when an old installation is still present.
 * Pin the versioned current symlink once before verifying its viewer. */
static inline int open_receiver_assets(const char *executable)
{
    struct stat self;
    if (stat(executable, &self)) return -1;
    const int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    int dir;
    if (viewer_file_matches(&self, AT_FDCWD, TG_FLAT_PREFIX "openipc_viewer")) {
        dir = open(TG_FLAT_CURRENT, flags | O_NOFOLLOW);
    } else {
        dir = open(TG_PATH_CURRENT, flags);
        if (dir < 0) return -1;
        if (!viewer_file_matches(&self, dir, "mods/openipc/bin/viewer")) {
            close(dir);
            return -1;
        }
    }
    const char *parts[] = {"mods", "openipc", "assets"};
    for (unsigned i = 0; dir >= 0 && i < sizeof parts / sizeof *parts; ++i) {
        int child = openat(dir, parts[i], flags | O_NOFOLLOW);
        close(dir);
        dir = child;
    }
    return dir;
}
