#include <windows.h>
#include <xboxkrnl/xboxkrnl.h>
#include <hal/xbox.h>
#include <lvgl.h>
#include "sodiumx.h"

static const char *video_region_str(unsigned int code)
{
    switch (code)
    {
    case 0x00400100:
        return "NTSC-M";
    case 0x00400200:
        return "NTSC-J";
    case 0x00800300:
        return "PAL-I";
    case 0x00400400:
        return "PAL-M";
    default:
        return "Unknown";
    }
}

static const char *game_region_str(unsigned int code)
{
    static char out[256];
    const char *reg0 = "", *reg1 = "", *reg2 = "", *reg3 = "";
    if (code & 0x00000001)
        reg0 = "North America/";
    if (code & 0x00000002)
        reg1 = "JAP/";
    if (code & 0x00000004)
        reg2 = "EU/AU/";
    if (code & 0x80000000)
        reg3 = "DEBUG/";
    lv_snprintf(out, sizeof(out), "%s%s%s%s", reg0, reg1, reg2, reg3);
    size_t len = strlen(out);
    if (!len) return "Unknown";
    out[len - 1] = '\0'; // Remove the trailing slash
    return out;
}

enum xbox_encoder
{
    ENCODER_UNKNOWN, ENCODER_FOCUS, ENCODER_XCALIBUR, ENCODER_CONEXANT
};

static enum xbox_encoder xbox_get_encoder(void)
{
    static enum xbox_encoder encoder = ENCODER_UNKNOWN;
    ULONG value;
    if (encoder != ENCODER_UNKNOWN) return encoder;

    if (HalReadSMBusValue(0xd4, 0x00, FALSE, &value) == STATUS_SUCCESS)
        encoder = ENCODER_FOCUS;
    else if (HalReadSMBusValue(0xe0, 0x00, FALSE, &value) == STATUS_SUCCESS)
        encoder = ENCODER_XCALIBUR;
    else if (HalReadSMBusValue(0x8a, 0x00, FALSE, &value) == STATUS_SUCCESS)
        encoder = ENCODER_CONEXANT;
    return encoder;
}

static const char *get_encoder_str(void)
{
    switch (xbox_get_encoder())
    {
    case ENCODER_FOCUS: return "Focus FS454";
    case ENCODER_XCALIBUR: return "Microsoft Xcalibur";
    case ENCODER_CONEXANT: return "Conexant CX25871";
    default: return "Unknown";
    }
}

static const char *xbox_get_verion(void)
{
    static const char *version;
    if (version) return version;

    // The SMC cycles through three bytes. Restart after any failed read.
    char ver[4] = {0};
    if (HalWriteSMBusValue(0x20, 0x01, FALSE, 0) != STATUS_SUCCESS)
        return "Unknown";
    for (unsigned int i = 0; i < 3; ++i)
    {
        ULONG value = 0;
        if (HalReadSMBusValue(0x20, 0x01, FALSE, &value) != STATUS_SUCCESS)
            return "Unknown";
        ver[i] = (char)(value & 0xff);
    }

    if (strchr(ver, 'D') != NULL)
        version = "DEVKIT or DEBUGKIT";
    else if (!strcmp(ver, "B11"))
        version = "DEBUGKIT Green";
    else if (!strcmp(ver, "P01"))
        version = "v1.0";
    else if (!strcmp(ver, "P05"))
        version = "v1.1";
    else if (!strcmp(ver, "P11"))
    {
        // A failed Focus probe alone cannot identify a Conexant board.
        switch (xbox_get_encoder())
        {
        case ENCODER_FOCUS: version = "v1.4"; break;
        case ENCODER_CONEXANT: version = "v1.2/v1.3"; break;
        default: return "Unknown";
        }
    }
    else if (!strcmp(ver, "P2L"))
        version = "v1.6";
    return version ? version : "Unknown";
}

static const char *tray_state_str(ULONG tray_state)
{
    switch (tray_state & 0x70)
    {
    case 0x00:
        return "Closed";
    case 0x10:
        return "Open";
    case 0x20:
        return "Unloading";
    case 0x30:
        return "Opening";
    case 0x40:
        return "No Media";
    case 0x50:
        return "Closing";
    case 0x60:
        return "Media Detected";
    default:
        return "Unknown State";
    }
}

static const char *xbox_get_date_time()
{
    static char datetime[20];
    platform_get_iso8601_time(datetime);
    return datetime;
}

static const char *xbox_get_ram_usage()
{
    static char ram_usage[8];
    ULONG mem_size, mem_used;
    MM_STATISTICS MemoryStatistics;
    MemoryStatistics.Length = sizeof(MM_STATISTICS);
    if (MmQueryStatistics(&MemoryStatistics) != STATUS_SUCCESS)
        return "--";
    mem_size = (MemoryStatistics.TotalPhysicalPages * PAGE_SIZE) / 1024U / 1024U;
    mem_used = mem_size - ((MemoryStatistics.AvailablePages * PAGE_SIZE) / 1024U / 1024U);

    lv_snprintf(ram_usage, sizeof(ram_usage), "%lu/%lu", mem_used, mem_size);
    return ram_usage;
}

static void xbox_get_temps(PULONG cpu, PULONG mb, UCHAR *unit)
{
    ULONG raw_cpu = 0, raw_mb = 0;
    if (HalReadSMBusValue(0x98, 0x01, FALSE, &raw_cpu) != STATUS_SUCCESS ||
        HalReadSMBusValue(0x98, 0x00, FALSE, &raw_mb) != STATUS_SUCCESS)
    {
        // Some boards provide these readings through the SMC instead.
        if (HalReadSMBusValue(0x20, 0x09, FALSE, &raw_cpu) != STATUS_SUCCESS ||
            HalReadSMBusValue(0x20, 0x0A, FALSE, &raw_mb) != STATUS_SUCCESS)
        {
            *unit = 0;
            return;
        }
    }
    *cpu = raw_cpu;
    *mb = raw_mb;
    if (dash_settings.use_fahrenheit)
    {
        *cpu = (ULONG)(((float)*cpu * 1.8f) + 32);
        *mb = (ULONG)(((float)*mb * 1.8f) + 32);
        *unit = 'F';
    }
    else
    {
        *unit = 'C';
    }
}

static ULONG xbox_get_cpu_frequency(ULONGLONG *f_rdtsc, DWORD *f_ticks)
{
    ULONGLONG cycles = __rdtsc();
    DWORD ticks = KeTickCount;
    DWORD elapsed = ticks - *f_ticks;
    ULONG frequency = 0;

    if (elapsed && *f_rdtsc && cycles > *f_rdtsc)
        frequency = (ULONG)((cycles - *f_rdtsc) / elapsed);
    *f_rdtsc = cycles;
    *f_ticks = ticks;
    return frequency;
}

static ULONG xbox_gpu_mhz(ULONG nvclk_reg)
{
    ULONG m = nvclk_reg & 0xff;
    ULONG n = (nvclk_reg >> 8) & 0xff;
    ULONG p = (nvclk_reg >> 16) & 7;
    if (!m || !n) return 0;
    return (16667u * n) / (m * (1u << p) * 1000u);
}

static ULONG xbox_get_gpu_frequency(void)
{
    return xbox_gpu_mhz(*(volatile ULONG *)0xFD680500);
}

static const char *xbox_get_ip_address()
{
    const char *no_ip = "0.0.0.0";
    static char ip[32];
    struct netif* netif = netif_default;
    if (netif == NULL || !netif_is_up(netif ) || !netif_is_link_up(netif))
    {
        return no_ip;
    }
    ip4addr_ntoa_r(netif_ip4_addr(netif), ip, sizeof(ip));
    return ip;
}
