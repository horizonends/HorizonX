// SPDX-License-Identifier: MIT
// Run with python3 tests/run-xbox-info.py. No Xbox or SDL installation required.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char UCHAR;
typedef unsigned long ULONG, *PULONG;
typedef uint32_t DWORD;
typedef uint64_t ULONGLONG;
typedef struct { ULONG Length, TotalPhysicalPages, AvailablePages; } MM_STATISTICS;
#define PAGE_SIZE 4096
#define FALSE 0
#define STATUS_SUCCESS 0
#define NANOPRINTF_IMPLEMENTATION
#define NANOPRINTF_SNPRINTF_SAFE_TRIM_STRING_ON_OVERFLOW
#include "../src/libs/nanoprintf/nanoprintf.h"
#define lv_snprintf npf_snprintf
static DWORD KeTickCount;
static ULONGLONG mock_cycles;
#define __rdtsc() mock_cycles
static struct { bool use_fahrenheit; } dash_settings;
static struct netif *netif_default;
#define netif_is_up(n) 0
#define netif_is_link_up(n) 0
#define ip4addr_ntoa_r(...) ((void)0)
#define platform_get_iso8601_time(out) ((void)0)

static const char *smc;
static int pos, fail_at, encoder, probes, resets;
static bool sensor_ok, fallback_ok, ram_ok;

static int HalWriteSMBusValue(int addr, int reg, int word, ULONG value)
{
    assert(addr == 0x20 && reg == 1 && !word && !value);
    resets++;
    pos = 0;
    return fail_at == 0 ? -1 : STATUS_SUCCESS;
}

static int HalReadSMBusValue(int addr, int reg, int word, ULONG *value)
{
    assert(!word && (uintptr_t)value % _Alignof(ULONG) == 0);
    if (addr == 0x20 && reg == 1)
    {
        assert(pos < 3);
        if (fail_at == pos + 1) return -1;
        *value = 0xffffff00u | (UCHAR)smc[pos++];
    }
    else if (addr == 0x98 || addr == 0x20)
    {
        if (!(addr == 0x98 ? sensor_ok : fallback_ok)) return -1;
        *value = reg == 1 || reg == 9 ? 50 : 30;
    }
    else
    {
        assert(reg == 0 && (addr == 0xd4 || addr == 0xe0 || addr == 0x8a));
        probes++;
        if (addr != encoder) return -1;
        *value = 0;
    }
    return STATUS_SUCCESS;
}

static int MmQueryStatistics(MM_STATISTICS *stats)
{
    assert(stats->Length == sizeof(*stats));
    if (!ram_ok) return -1;
    stats->TotalPhysicalPages = 16384;
    stats->AvailablePages = 4096;
    return STATUS_SUCCESS;
}

#include "../src/platform/xbox/xbox_info.h"

static void test_board(char **args)
{
    smc = args[1];
    for (fail_at = 0; fail_at <= 3; ++fail_at)
    {
        assert(!strcmp(xbox_get_verion(), "Unknown"));
        assert(pos == (fail_at ? fail_at - 1 : 0));
    }
    assert(!strcmp(get_encoder_str(), "Unknown"));
    if (!strcmp(smc, "P11")) assert(!strcmp(xbox_get_verion(), "Unknown"));
    encoder = (int)strtol(args[2], NULL, 16);
    assert(!strcmp(xbox_get_verion(), args[3]));
    assert(!strcmp(get_encoder_str(), args[4]));
    int reads = resets + probes;
    assert(!strcmp(xbox_get_verion(), args[3]));
    assert(!strcmp(get_encoder_str(), args[4]));
    if (strcmp(args[3], "Unknown")) assert(reads == resets + probes);
}

static void test_clocks(void)
{
    DWORD ticks = 0;
    ULONGLONG previous = 0;
    KeTickCount = UINT32_MAX - 1;
    mock_cycles = 100;
    assert(!xbox_get_cpu_frequency(&previous, &ticks));
    mock_cycles += 123;
    assert(!xbox_get_cpu_frequency(&previous, &ticks));
    KeTickCount += 2;
    mock_cycles += 1466000;
    assert(xbox_get_cpu_frequency(&previous, &ticks) == 733000);
    for (unsigned p = 0; p < 8; ++p)
        for (unsigned n = 0; n < 256; ++n)
            for (unsigned m = 0; m < 256; ++m)
            {
                ULONG reg = (p << 16) | (n << 8) | m;
                ULONG mhz = m ? (16667u * n) / (1u << p) / m / 1000 : 0;
                assert(xbox_gpu_mhz(reg) == mhz);
            }
}

int main(int argc, char **argv)
{
    if (argc == 5)
    {
        test_board(argv);
        return 0;
    }
    assert(argc == 1);
    assert(!strcmp(game_region_str(0), "Unknown"));
    assert(!strcmp(game_region_str(0x40), "Unknown"));
    assert(!strcmp(game_region_str(0x80000007), "North America/JAP/EU/AU/DEBUG"));
    assert(!strcmp(game_region_str(1), "North America"));
    assert(!strcmp(video_region_str(0), "Unknown"));
    assert(!strcmp(xbox_get_ram_usage(), "--"));
    ram_ok = true;
    assert(!strcmp(xbox_get_ram_usage(), "48/64"));

    ULONG cpu = 0, mb = 0;
    UCHAR unit = 0;
    sensor_ok = true;
    xbox_get_temps(&cpu, &mb, &unit);
    assert(cpu == 50 && mb == 30 && unit == 'C');
    sensor_ok = false;
    fallback_ok = dash_settings.use_fahrenheit = true;
    xbox_get_temps(&cpu, &mb, &unit);
    assert(cpu == 122 && mb == 86 && unit == 'F');
    fallback_ok = false;
    xbox_get_temps(&cpu, &mb, &unit);
    assert(!unit && cpu == 122 && mb == 86);
    test_clocks();
    puts("Passed region, memory, temperature, CPU sampling and 524288 GPU clock cases");
    return 0;
}
