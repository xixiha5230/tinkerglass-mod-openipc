/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include "session.h"
#include "key_import.h"

static void upload(const char *name, size_t size, mode_t mode, char value)
{
    char bytes[65];
    assert(size <= sizeof bytes);
    memset(bytes, value, sizeof bytes);
    int fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, bytes, size) == (ssize_t)size);
    assert(!fchmod(fd, mode) && !close(fd));
}

static int expect(char value)
{
    int fd = session_key("openipc");
    char bytes[64];
    assert(fd >= 0 && pread(fd, bytes, 64, 0) == 64);
    for (size_t i = 0; i < sizeof bytes; ++i) assert(bytes[i] == value);
    return fd;
}

int main(void)
{
    struct stat st;
    assert(!mkdir("openipc", 0771) && !chmod("openipc", 0771));
    assert(openipc_import_key("openipc") == 0 && session_key("openipc") == -1);
    assert(!stat("openipc", &st) && (st.st_mode & 0777) == 0700);
    assert(!symlink("openipc", "not-a-directory") && openipc_import_key("not-a-directory") < 0);
    /* Only a completed upload is imported. */
    upload("openipc/gs.import.part", 64, 0644, 'a');
    assert(openipc_import_key("openipc") == 0 && session_key("openipc") == -1);
    assert(!rename("openipc/gs.import.part", "openipc/gs.import"));
    assert(openipc_import_key("openipc") == 1 && openipc_import_key("openipc") == 0);
    assert(access("openipc/gs.import", F_OK) < 0 && errno == ENOENT);
    int pinned = expect('a');
    for (size_t n = 0; n <= 65; ++n) {
        if (n == 64) continue;
        upload("openipc/gs.import", n, 0644, 'b');
        assert(openipc_import_key("openipc") < 0 && openipc_import_key("openipc") == 0);
    }
    upload("openipc/gs.import", 64, 0666, 'c');
    assert(openipc_import_key("openipc") < 0);
    upload("unrelated", 64, 0644, 'd');
    assert(!symlink("../unrelated", "openipc/gs.import"));
    assert(openipc_import_key("openipc") < 0 && !unlink("openipc/gs.import"));
    assert(!link("unrelated", "openipc/gs.import"));
    assert(openipc_import_key("openipc") < 0 && !unlink("openipc/gs.import"));
    assert(!stat("unrelated", &st) && (st.st_mode & 0777) == 0644);
    assert(!mkfifo("openipc/gs.import", 0600));
    assert(openipc_import_key("openipc") < 0 && !unlink("openipc/gs.import"));
    close(expect('a'));
    /* An interrupted import is completed first. A later one is still queued. */
    upload("openipc/.gs.pending", 64, 0600, 'e');
    upload("openipc/gs.import", 64, 0644, 'f');
    assert(openipc_import_key("openipc") == 1);
    close(expect('e'));
    assert(openipc_import_key("openipc") == 1 && openipc_import_key("openipc") == 0);
    close(expect('f'));
    char old;
    assert(pread(pinned, &old, 1, 0) == 1 && old == 'a');
    close(pinned);
    return 0;
}
