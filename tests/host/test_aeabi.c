/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cortex-M0 division helpers compared to the host's 64-bit arithmetic. */
#include <stdint.h>
#include "check.h"

uint32_t __aeabi_uidiv(uint32_t n, uint32_t d);
uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d);
int32_t __aeabi_idiv(int32_t n, int32_t d);
uint64_t __aeabi_idivmod(int32_t n, int32_t d);

long long __aeabi_uread8(const void *address);
long long __aeabi_uwrite8(long long value, void *address);

static void pair(uint32_t n, uint32_t d)
{
    uint64_t u = __aeabi_uidivmod(n, d);
    CHECK_EQ_INT(__aeabi_uidiv(n, d), d ? n / d : UINT32_MAX);
    CHECK_EQ_INT((uint32_t)u, d ? n / d : UINT32_MAX);
    CHECK_EQ_INT(u >> 32, d ? n % d : n);
    if (!d) return;
    int32_t sn = (int32_t)n, sd = (int32_t)d;
    int32_t q = (int32_t)((int64_t)sn / sd), r = (int32_t)((int64_t)sn % sd);
    uint64_t s = __aeabi_idivmod(sn, sd);
    CHECK_EQ_INT(__aeabi_idiv(sn, sd), q);
    CHECK_EQ_INT((int32_t)(uint32_t)s, q);
    CHECK_EQ_INT((int32_t)(uint32_t)(s >> 32), r);
}

int main(void)
{
    _Alignas(8) unsigned char bytes[10] = { 0 };
    const long long value = 0x123456789abcdefLL;
    CHECK(__aeabi_uwrite8(value, bytes + 1) == value);
    CHECK(__aeabi_uread8(bytes + 1) == value);
    CHECK(bytes[0] == 0 && bytes[9] == 0);

    static const uint32_t edge[] = { 0, 1, 2, 3, 7, 65535, 65536, INT32_MAX,
                                     0x80000000u, 0xfffffffeu, UINT32_MAX };
    for (unsigned i = 0; i < sizeof edge / sizeof *edge; ++i)
        for (unsigned j = 0; j < sizeof edge / sizeof *edge; ++j) pair(edge[i], edge[j]);
    uint32_t seed = 42;
    for (int i = 0; i < 2048; ++i) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t n = seed;
        seed = seed * 1664525u + 1013904223u;
        pair(n, seed);
    }
    return check_summary("test_aeabi");
}
