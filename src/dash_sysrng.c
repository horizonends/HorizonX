// SPDX-License-Identifier: MIT
// Xbox entropy for BearSSL. The console has no /dev/urandom or CryptoAPI.

#include <bearssl.h>
#include <xboxkrnl/xboxkrnl.h>
#include <string.h>

static int seeder_xbox(const br_prng_class **ctx)
{
    unsigned char sample[64];
    unsigned char digest[32];
    br_sha256_context sha;
    ULONGLONG counter;
    LARGE_INTEGER now;
    int i;

    memset(sample, 0, sizeof(sample));
    for (i = 0; i < 4; i++)
    {
        KeQuerySystemTime(&now);
        counter = KeQueryPerformanceCounter();
        memcpy(sample + i * 16, &now, sizeof(now) < 8 ? sizeof(now) : 8);
        memcpy(sample + i * 16 + 8, &counter, sizeof(counter));
    }

    br_sha256_init(&sha);
    br_sha256_update(&sha, sample, sizeof(sample));
    br_sha256_out(&sha, digest);
    (*ctx)->update(ctx, digest, sizeof(digest));
    return 1;
}

br_prng_seeder br_prng_seeder_system(const char **name)
{
    if (name != NULL)
        *name = "xbox";
    return &seeder_xbox;
}
