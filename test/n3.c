/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include <assert.h>
#include "n3_firmware.h"
#define TG_FLAT_CURRENT "flat"
#define TG_FLAT_PREFIX "tg_"
#define TG_PATH_CURRENT "current"
#include "receiver_assets.h"

static void touch(const char *name)
{
    int fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0700);
    assert(fd >= 0);
    close(fd);
}

static void check_assets(const char *viewer, const char *expected)
{
    int fd = open_receiver_assets(viewer);
    assert(fd >= 0 && !faccessat(fd, expected, F_OK, 0));
    close(fd);
}

int main(void)
{
    assert(n3_match_build("e3t_zv300", "01.00.09.00", "29024") == N3_0900);
    assert(n3_match_build("e3t_zv300", "01.00.0900", "29024") == N3_0900);
    assert(n3_match_build("e3t_zv300", "01.00.15.00", "41539") == N3_1500);
    assert(n3_match_build("e3t_zv300", "01.00.1500", "41539") == N3_1500);
    assert(!n3_match_build("e3t_zv300", "01.00.1500", "29024"));
    assert(!n3_match_build("e3t_zv300", "01.00.0900", "41539"));
    assert(!n3_match_build("e3t_zv300", "01.00.1000", "41539"));
    assert(!n3_match_build("other", "01.00.1500", "41539"));

    const char *dirs[] = {"flat", "flat/mods", "flat/mods/openipc", "flat/mods/openipc/assets",
                          "v1", "v1/mods", "v1/mods/openipc", "v1/mods/openipc/assets", "v1/mods/openipc/bin"};
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) assert(!mkdir(dirs[i], 0700));
    touch("tg_openipc_viewer");
    touch("flat/mods/openipc/assets/old");
    check_assets("tg_openipc_viewer", "old");
    touch("v1/mods/openipc/bin/viewer");
    touch("v1/mods/openipc/assets/new");
    assert(!symlink("v1", "current"));
    assert(!symlink("v1/mods/openipc/bin/viewer", "self"));
    check_assets("self", "new");
    check_assets("tg_openipc_viewer", "old");
    assert(open_receiver_assets("check") < 0);
    assert(!unlink("v1/mods/openipc/assets/new"));
    assert(!rmdir("v1/mods/openipc/assets"));
    assert(!symlink("../../../flat/mods/openipc/assets", "v1/mods/openipc/assets"));
    assert(open_receiver_assets("self") < 0);
    assert(!unlink("current"));
    assert(open_receiver_assets("self") < 0);
    return 0;
}
