/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef OPENIPC_CHANNEL_H
#define OPENIPC_CHANNEL_H
#include "session.h"

/* Primary channel numbers for the calibrated receive-only tuning range. */
enum { TUNE_COUNT = 20, TUNE_DEFAULT = 161 };
static inline unsigned tune_channel(int index)
{
    if (index < 0 || index >= TUNE_COUNT) return 0;
    return index < 12 ? 100 + 4 * index : 149 + 4 * (index - 12);
}
static inline int tune_index(unsigned channel)
{
    if (!internal_channel(channel)) return -1;
    return channel < 149 ? (int)(channel - 100) / 4 : 12 + (int)(channel - 149) / 4;
}

static inline bool tune_width(unsigned mhz)
{
    return mhz == 20 || mhz == 40;
}

static inline unsigned tune_frequency(unsigned channel)
{
    return internal_channel(channel) ? 5000u + 5u * channel : 0;
}

/* Both groups start with the lower primary of a 40 MHz pair.
 * The primary stays visible in the UI and persists across width changes. */
static inline unsigned tune_center(unsigned channel, unsigned width)
{
    if (!internal_channel(channel) || !tune_width(width)) return 0;
    unsigned freq = tune_frequency(channel);
    if (width == 20) return freq;
    return (tune_index(channel) & 1) ? freq - 10 : freq + 10;
}

static inline const char *tune_mode(unsigned channel, unsigned width)
{
    if (!tune_center(channel, width)) return "";
    return width == 20 ? "HT20" : (tune_index(channel) & 1) ? "HT40-" : "HT40+";
}

static inline bool tune_label(unsigned channel, char *out, size_t capacity)
{
    if (!internal_channel(channel)) return false;
    int n = snprintf(out, capacity, "CH%u %uMHz", channel, tune_frequency(channel));
    return n > 0 && (size_t)n < capacity;
}

#define OPENIPC_CHANNEL_FILE "rx.channel"
static inline bool tune_file(struct stat st)
{
    return S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == geteuid() &&
           (st.st_mode & 0777) == 0600;
}

static inline unsigned tune_saved(const char *dir)
{
    int base = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (base < 0) return 0;
    int fd = openat(base, OPENIPC_CHANNEL_FILE, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    close(base);
    if (fd < 0) return 0;
    char text[5];
    struct stat st;
    bool ok = !fstat(fd, &st) && tune_file(st) && read(fd, text, sizeof text) == 4;
    close(fd);
    if (!ok || text[3] != '\n' || text[0] != '1' || text[1] < '0' || text[1] > '9' ||
        text[2] < '0' || text[2] > '9') return 0;
    unsigned channel = 100 + (text[1] - '0') * 10 + text[2] - '0';
    return internal_channel(channel) ? channel : 0;
}

/* Called by the settings writer after a confirmed choice. Atomic rename
 * leaves the last complete selection intact if power is lost mid-write. */
static inline bool tune_store(const char *dir, unsigned channel)
{
    if (!internal_channel(channel)) return false;
    int base = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (base < 0) return false;
    const char *name = OPENIPC_CHANNEL_FILE, *temp = "." OPENIPC_CHANNEL_FILE ".new";
    struct stat st;
    bool ok = false;
    if (!fstatat(base, name, &st, AT_SYMLINK_NOFOLLOW) ? !tune_file(st) : errno != ENOENT) goto out;
    if (!fstatat(base, temp, &st, AT_SYMLINK_NOFOLLOW)) {
        if (!tune_file(st) || unlinkat(base, temp, 0)) goto out;
    } else if (errno != ENOENT) goto out;
    int fd = openat(base, temp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) goto out;
    char text[5];
    ok = snprintf(text, sizeof text, "%u\n", channel) == 4 &&
         write(fd, text, 4) == 4 && !fsync(fd);
    if (close(fd) || !ok || renameat(base, temp, base, name)) {
        unlinkat(base, temp, 0);
        ok = false;
    } else (void)fsync(base);
out:
    close(base);
    return ok;
}
#endif
