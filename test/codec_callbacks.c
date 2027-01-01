/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stddef.h>
#include "../viewer/codec_callbacks.c"

int main(void)
{
    void *first = NULL, *second = NULL, *debug = NULL;
    assert(mdc_service_start(NULL) != 0);
    assert(mdc_service_start(&first) == 0 && first);
    assert(mdc_service_start(&second) == 0 && second == first);
    assert(debug_hub_init(&debug, NULL) == 0 && debug && debug != first);
    assert(debug_hub_deinit(debug) == 0);
    return 0;
}
