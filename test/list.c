/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stddef.h>
#include "aircraft.h"

int main(void)
{
    int first, second;
    struct openipc_list list = {0};
    assert(openipc_size(&list, NULL, 6, true) == 6);
    assert(openipc_size(&list, &first, 0, true) == 0);
    assert(openipc_size(&list, &first, 14, true) == 14);
    assert(openipc_size(&list, &first, 6, false) == 6);
    assert(!list.source);
    assert(openipc_size(&list, &first, 6, true) == 7);
    for (int row = -1; row < 6; ++row)
        assert(openipc_select(&list, row) == KEEP_DJI);
    assert(openipc_select(&list, 6) == IGNORE);
    list.built = true;
    assert(openipc_size(&list, &first, 6, true) == 7);
    assert(openipc_select(&list, 6) == SELECT_OPENIPC);
    assert(openipc_select(&list, 7) == IGNORE);
    assert(openipc_select(&list, -2) == IGNORE);
    assert(openipc_size(&list, &second, 6, true) == 7);
    assert(openipc_select(&list, 6) == IGNORE);
    list.built = true;
    assert(openipc_size(&list, &second, 5, true) == 6);
    assert(openipc_select(&list, 6) == IGNORE);
    assert(openipc_select(&list, 5) == IGNORE);
    return 0;
}
