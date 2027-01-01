/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "ht40.h"
#include "wire.h"

int main(void)
{
    /* The AP transfer and the A55 decoder must agree on every frame size. */
    for (unsigned n = 56; n <= 1271; ++n) {
        unsigned words = ht40_words(n);
        assert(words && words <= HT40_MAX_WORDS);
        assert(2 * words == oi_wide_samples(n));
    }

    /* An empty capture must not turn into a valid MPDU in either orientation. */
    uint32_t samples[HT40_MAX_WORDS] = {0};
    uint8_t output[1271];
    assert(ht40_decode(samples, 1271, 0, output) != SOFT_VALID);
    assert(ht40_decode(samples, 1271, 1, output) != SOFT_VALID);
    assert(ht40_decode(samples, 1271, 2, output) == SOFT_ERROR);
    assert(ht40_decode(samples, 55, 0, output) == SOFT_ERROR);
    assert(ht40_decode(samples, 1272, 0, output) == SOFT_ERROR);
    return 0;
}
