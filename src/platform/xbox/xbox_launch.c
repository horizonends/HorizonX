// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2023 Ryzee119

#include "sodiumx.h"
#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>
#include <stdbool.h>
#include <string.h>

static bool symbolicLinkToXboxPath(const CHAR *driveLetter, INT driveLength, PCHAR fullPath, INT maximumLength)
{
    NTSTATUS status;
    HANDLE symbolicLinkHandle;
    OBJECT_ATTRIBUTES symbolicLinkObject;
    CHAR symbolicLinkBuffer[MAX_PATH];

    // Path needs to be the the format "\??\X:" where X is the driveLetter
    strcpy(&symbolicLinkBuffer[0], "\\??\\");
    strncpy(&symbolicLinkBuffer[4], driveLetter, driveLength);
    strcpy(&symbolicLinkBuffer[4 + driveLength], ":");

    OBJECT_STRING symbolicLinkString = {
        .Length = strlen(symbolicLinkBuffer),
        .MaximumLength = MAX_PATH,
        .Buffer = symbolicLinkBuffer
    };

    OBJECT_STRING fullPathObject = {
        .Length = 0,
        .MaximumLength = maximumLength - 1,
        .Buffer = fullPath
    };

    InitializeObjectAttributes(&symbolicLinkObject, &symbolicLinkString, OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = NtOpenSymbolicLinkObject(&symbolicLinkHandle, &symbolicLinkObject);
    if (!NT_SUCCESS(status))
    {
        return false;
    }

    status = NtQuerySymbolicLinkObject(symbolicLinkHandle, &fullPathObject, NULL);
    NtClose(symbolicLinkHandle);
    if (!NT_SUCCESS(status))
    {
        return false;
    }

    // The returned string isn't terminated.
    fullPath[fullPathObject.Length] = '\0';
    return true;
}

/**
 * Converts a DOS-style path (eg. "c:/foo/bar.txt") to a XBOX-style
 * path (eg. "\Device\Harddisk0\Partition2\foo\bar.txt").
**/
int XboxGetFullLaunchPath(const char *input, char *output)
{
    const char *driveLetter = NULL;
    const char *pathStart = NULL;

    int inputPathLen = strlen(input);
    if (inputPathLen == 0 || inputPathLen >= MAX_PATH)
    {
        return ERROR_BAD_PATHNAME;
    }

    // If the input path is already in 'Xbox format', copy it directly and leave
    if (memcmp(input, "\\Device\\", (inputPathLen < 8) ? inputPathLen : 8) == 0) {
        strcpy(output, input);
        return STATUS_SUCCESS;
    }

    // Get C:\foo\bar.txt from a path with prefixes like \\??\\C:\foo\bar.txt
    const char *drivePathStart = strncmp(input, "\\??\\", 4) ? input : input + 4;
    // Get :\foo\bar.text from C:\foo\bar.txt
    const char *driveSeparator = strchr(drivePathStart, ':');

    output[0] = '\0';

    // If the path has a ':', we assume "driveLetter:\pathStart"
    if (driveSeparator) {
        driveLetter = drivePathStart;
        if (driveSeparator != drivePathStart + 1) return ERROR_BAD_PATHNAME;
        pathStart = driveSeparator + 1;
        while (*pathStart == '\\' || *pathStart == '/') ++pathStart;
    } else {
        pathStart = drivePathStart;
    }

    // At this point pathStart should look like "foo\bar.txt"
    // The variable driveLetter will contain the symbolically linked partition string unless we
    // were supplied a relative path. If we were supplied a relative path, determine the currently running xbe directory
    // and use this path to prefix. If that fails, we fallback to CdRom0.
    if (driveLetter != NULL) {
        int driveLetterLen = driveSeparator - drivePathStart;
        if (symbolicLinkToXboxPath(driveLetter, driveLetterLen, output, MAX_PATH) == false)
        {
            // Not mounted or invalid drive letter
            return ERROR_INVALID_DRIVE;
        }
    // Path didnt have a ":" so it doesnt have a driveLetter. Fallback to relative path processing
    } else {
        nxGetCurrentXbeNtPath(output);
        // nxGetCurrentXbeNtPath returns \Device\*\foo\bar.xbe. So drop the last file name to get \Device\*\foo\
        // First check for the last \. If that fails try a /.
        char *lastSlash = NULL;
        if (lastSlash == NULL) {
            lastSlash = strrchr(output, '\\');
        }
        if (lastSlash == NULL) {
            lastSlash = strrchr(output, '/');
        }
        if (lastSlash) {
            lastSlash[1] = '\0';
        }
        // If it couldn't find a slash, something is wrong. Fallback to the CdRom0 path.
        else
        {
            strcpy(output, "\\Device\\CdRom0\\");
        }
    }

    // Make sure the prefix ends in a backslash
    size_t endOfPrefix = strlen(output);
    if (endOfPrefix == 0 || endOfPrefix + 1 + (pathStart ? strlen(pathStart) : 0) >= MAX_PATH)
        return ERROR_BAD_PATHNAME;
    if (output[endOfPrefix - 1] != '\\' && output[endOfPrefix - 1] != '/')
    {
        output[endOfPrefix++] = '\\';
    }

    output[endOfPrefix] = '\0';
    // If we have a path, put it back
    if (pathStart)
    {
        strcpy(&output[endOfPrefix], pathStart);
    }

    // Replace any remaining forward slashes with backslashes
    char *slash = strchr(output, '/');
    while (slash)
    {
        *slash = '\\';
        slash = strchr(slash + 1, '/');
    }

    return STATUS_SUCCESS;
}

#define VIRTUAL_ATTACH 0x1EE7CD01
#define VIRTUAL_DETACH 0x1EE7CD02

#define VIRTUAL_ATTACH_CERBIOS 0xCE52B01
#define VIRTUAL_DETACH_CERBIOS 0xCE52B02

// DASH_MAX_IMAGE_SLICES + 1 is a compatibility extension required for some kernels
typedef struct attach_slice_data {
    uint32_t num_slices;
    ANSI_STRING slice_files[DASH_MAX_IMAGE_SLICES + 1];
} attach_slice_data_t;

typedef struct _ATTACH_SLICE_DATA_CERBIOS {
    uint8_t num_slices;
    uint8_t DeviceType;
    uint8_t Reserved1;
    uint8_t Reserved2;
    ANSI_STRING slice_files[DASH_MAX_IMAGE_SLICES];
    ANSI_STRING mount_point;
} attach_slice_data_cerbios_t;

uint32_t platform_iso_supported()
{
    uint32_t support_flags = 0;

    OBJECT_ATTRIBUTES obj_attr;
    IO_STATUS_BLOCK io_status;
    HANDLE handle;
    NTSTATUS status;
    ANSI_STRING cerb_dev;
    ANSI_STRING other_dev;
    RtlInitAnsiString(&other_dev, "\\Device\\CdRom1");
    RtlInitAnsiString(&cerb_dev, "\\Device\\Virtual0\\Image0");

    // Check if CCI is supported
    InitializeObjectAttributes(&obj_attr, &cerb_dev, OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = NtOpenFile(&handle, GENERIC_READ | SYNCHRONIZE, &obj_attr, &io_status, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(status))
    {
        support_flags |= PLATFORM_XBOX_CCI_SUPPORTED;
        NtClose(handle);
    }

    // Check if CSO is supported
    // How?

    // Check if ISO is supported
    InitializeObjectAttributes(&obj_attr, &other_dev, OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = NtOpenFile(&handle, GENERIC_READ | SYNCHRONIZE, &obj_attr, &io_status, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(status))
    {
        support_flags |= PLATFORM_XBOX_ISO_SUPPORTED;
        support_flags |= PLATFORM_XBOX_CSO_SUPPORTED; //Assume CISO is too for now
        NtClose(handle);
    }

    return support_flags;
}

void platform_launch_iso(const char *path)
{
    dash_image_part_t parts[DASH_MAX_IMAGE_SLICES];
    unsigned num_slices = dash_launcher_image_parts(path, parts);
    if (!num_slices) return;
    ANSI_STRING dev_name;
    attach_slice_data_cerbios_t slices_cerbios = {0};
    attach_slice_data_t slices = {0};

    const char *separator = strrchr(path, '\\');
    if (!separator || strlen(path) >= MAX_PATH)
        return;
    const char *selected_name = separator + 1;
    const char *matching_ext = strrchr(selected_name, '.');
    if (!matching_ext)
        return;

    char xbox_path[MAX_PATH];
    char sym_path[MAX_PATH];
    size_t directory_len = selected_name - path;
    if (directory_len + 2 > sizeof(sym_path))
        return;
    memcpy(sym_path, path, directory_len);
    sym_path[directory_len] = '\0';
    if (XboxGetFullLaunchPath(sym_path, xbox_path) != STATUS_SUCCESS)
        return;
    char names[DASH_MAX_IMAGE_SLICES][MAX_PATH];
    ANSI_STRING slice_files[DASH_MAX_IMAGE_SLICES] = {0};
    for (unsigned i = 0; i < num_slices; ++i)
    {
        if (strlen(xbox_path) + strlen(parts[i].name) >= sizeof(names[i])) return;
        strcpy(names[i], xbox_path);
        strcat(names[i], parts[i].name);
        RtlInitAnsiString(&slice_files[i], names[i]);
    }

    // CerBios has special handling of CCI images
    bool is_cci = strcasecmp(".cci", matching_ext) == 0;
    if (XboxKrnlVersion.Build >= 8008 && is_cci)
    {
        slices_cerbios.DeviceType = (is_cci) ? 0x64 : 0x44; // Means CCI or normal ISO
        slices_cerbios.num_slices = num_slices;
        RtlInitAnsiString(&slices_cerbios.mount_point, "\\Device\\CdRom0");
        RtlInitAnsiString(&dev_name, "\\Device\\Virtual0\\Image0");
        lv_memcpy(slices_cerbios.slice_files, slice_files, sizeof(slice_files));
    }
    else
    {
        slices.num_slices = num_slices;
        RtlInitAnsiString(&dev_name, "\\Device\\CdRom1");
        lv_memcpy(slices.slice_files, slice_files, sizeof(slice_files));
    }

    OBJECT_ATTRIBUTES obj_attr;
    InitializeObjectAttributes(&obj_attr, &dev_name, OBJ_CASE_INSENSITIVE, NULL, NULL);

    HANDLE handle;
    IO_STATUS_BLOCK io_status;

    NTSTATUS status = NtOpenFile(&handle, GENERIC_READ | SYNCHRONIZE, &obj_attr, &io_status, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(status))
    {
        DbgPrint("ERROR: Could not open %s\n", dev_name.Buffer);
        return;
    }
    if (XboxKrnlVersion.Build >= 8008 && is_cci)
    {
        NtDeviceIoControlFile(handle, NULL, NULL, NULL, &io_status, VIRTUAL_DETACH_CERBIOS, NULL, 0, NULL, 0);
        NtDeviceIoControlFile(handle, NULL, NULL, NULL, &io_status, VIRTUAL_ATTACH_CERBIOS, &slices_cerbios, sizeof(attach_slice_data_cerbios_t), NULL, 0);
    }
    else
    {
        NtDeviceIoControlFile(handle, NULL, NULL, NULL, &io_status, VIRTUAL_DETACH, NULL, 0, NULL, 0);
        NtDeviceIoControlFile(handle, NULL, NULL, NULL, &io_status, VIRTUAL_ATTACH, &slices, sizeof(attach_slice_data_t), NULL, 0);
    }

    // If the user did a quick reboot, or somehow got back to us make sure we can use the volume again
    IoDismountVolumeByName(&dev_name);
    NtClose(handle);
}
