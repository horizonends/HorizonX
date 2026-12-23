/*
 * ftps_file.c
 *
 *  Created on: Feb 18, 2020
 *      Author: Sander
 */

#include "ftp.h"
#include "ftp_file.h"
#include "ftp_server.h"
#include <fileapi.h>
#include <windef.h>
#include <winbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <handleapi.h>
#include <processthreadsapi.h>
#include <synchapi.h>

#include <nxdk/mount.h>

#ifndef INVALID_HANDLE_VALUE
#define INVALID_HANDLE_VALUE ((HANDLE) (LONG_PTR)-1)
#endif

#ifdef NXDK
#include <xboxkrnl/xboxkrnl.h>
static const char root_drives[][3] = {"/C", "/D", "/E", "/F", "/G", "/R", "/S", "/V", "/W", "/A", "/B", "/P", "/X", "/Y", "/Z"};
static int root_index;
#define FILE_DBG(...)
#else
#include <timezoneapi.h>
#define FILE_DBG(...)
#endif

static char *get_win_path(const char *in, char* out)
{
	memset(out, 0, _MAX_LFN);
	strcpy(out, in);

	// Replace "/" with "\"
	char *sep = strchr(out, '/');
	while (sep)
	{
		*sep = '\\';
		sep = strchr(out, '/');
	}

#ifdef NXDK
	// Replace \E\ with "E:\" etc.
	if (out[0] == '\\' && out[1] != '\0')
	{
		out[0] = out[1];
		out[1] = ':';
		out[2] = '\\';
	}
#endif
	return out;
}

#ifdef FTP_CUSTOM_ROOT_PATH
static int is_root_path(const char *path)
{
	int cnt = sizeof(root_drives) / sizeof(root_drives[0]);
	for (int i = 0; i < cnt; i++)
	{
		if (strcmp(path, root_drives[i]) == 0)
		{
			return 1;
		}
	}
	return 0;
}
#endif

static uint8_t win_to_ftps_attr(DWORD attr)
{
	uint8_t fattrib = 0;
	fattrib |= (attr & FILE_ATTRIBUTE_DIRECTORY) ? AM_DIR : 0;
	fattrib |= (attr & FILE_ATTRIBUTE_HIDDEN)    ? AM_HID : 0;
	fattrib |= (attr & FILE_ATTRIBUTE_ARCHIVE)   ? AM_ARC : 0;
	fattrib |= (attr & FILE_ATTRIBUTE_SYSTEM)    ? AM_SYS : 0;
	fattrib |= (attr & FILE_ATTRIBUTE_READONLY)  ? AM_RDO : 0;
	return fattrib;
}

static void win_to_ftps_time(FILETIME filetime, uint16_t *fdate, uint16_t *ftime)
{
	uint16_t year, month, day, h, m, s;
// Ref http://elm-chan.org/fsw/ff/doc/sfileinfo.html
#ifdef NXDK
	TIME_FIELDS ft;
	RtlTimeToTimeFields((PLARGE_INTEGER)&filetime, &ft);
	year = ((ft.Year - 1980) << 9) & 0xFE00;
	month = (ft.Month << 5) & 0x01E0;
	day = ft.Day & 0x001F;
	h = (ft.Hour << 11) & 0xF800;
	m = (ft.Minute << 5) & 0x07E0;
	s = (ft.Second / 2) & 0x001F;
#else
	SYSTEMTIME st;
	FileTimeToSystemTime(&filetime, &st);
	year = ((st.wYear - 1980) << 9) & 0xFE00;
	month = (st.wMonth << 5) & 0x01E0;
	day = st.wDay & 0x001F;
	h = (st.wHour << 11) & 0xF800;
	m = (st.wMinute << 5) & 0x07E0;
	s = (st.wSecond / 2) & 0x001F;
#endif
	*fdate = year | month | day;
	*ftime = h | m | s;
}

FRESULT ftps_f_stat(const char *path, FILINFO *nfo)
{
	// Ref http://elm-chan.org/fsw/ff/doc/stat.html
	char win_path[_MAX_LFN];
	char *p = get_win_path(path, win_path);
	WIN32_FILE_ATTRIBUTE_DATA data;

#ifdef FTP_CUSTOM_ROOT_PATH
	if (is_root_path(path))
	{
		nfo->fattrib = AM_DIR;
		nfo->fsize = 0;

		// Create default year and time for root dirs
		nfo->fdate = 20 << 9; //Year 2000
		nfo->fdate |= 1 << 5; //Jan
		nfo->fdate |= 1 << 0; //1st
		nfo->ftime = 0;
		return FR_OK;
	}
#endif

	// Read size and time in the same successful query. UINT32_MAX is a
	// legal FATX length, so a length alone cannot signal a failed query.
	if (!GetFileAttributesExA(p, GetFileExInfoStandard, &data))
		return FR_NO_FILE;
	if (data.nFileSizeHigh != 0)
		return FR_FILE_TOO_LARGE;
	nfo->fattrib = win_to_ftps_attr(data.dwFileAttributes);
	nfo->fsize = data.nFileSizeLow;
	win_to_ftps_time(data.ftLastWriteTime, &nfo->fdate, &nfo->ftime);
	return FR_OK;
}

FRESULT ftps_f_opendir(DIR *dp, const char *path)
{
	char *p = NULL;
	dp->h = INVALID_HANDLE_VALUE;
	FILE_DBG("Opening directory %s\n", path);

// If a custom root path is defined, we return the custom directory
#ifdef FTP_CUSTOM_ROOT_PATH
	//FTP client is request the root directory listing
	if (strcmp(path, "/") == 0 || strcmp(path, "\\") == 0)
	{
		root_index = 0;
		strcpy(dp->path, "root");
		return FR_OK;
	}
#endif

	p = get_win_path(path, dp->path);

	// Check that the directory exists
	DWORD res = GetFileAttributesA(dp->path);
	if (res == INVALID_FILE_ATTRIBUTES)
	{
		FILE_DBG("Could not find %s\n", dp->path);
		return FR_NO_PATH;
	}

	// Add \\* to the end of the path in preparation for searching
	int len = strlen(dp->path);
	if (dp->path[len - 1] == '\\')
	{
		dp->path[len + 0] = '*';
		dp->path[len + 1] = '\0';
	}
	else
	{
		dp->path[len + 0] = '\\';
		dp->path[len + 1] = '*';
		dp->path[len + 2] = '\0';
	}
	FILE_DBG("Search path is %s\n", dp->path);
	return FR_OK;
}

FRESULT ftps_f_readdir(DIR *dp, FILINFO *nfo)
{
	WIN32_FIND_DATA findFileData;
	FILE_DBG("Looking for files in %s\n", dp->path);

#ifdef FTP_CUSTOM_ROOT_PATH
	if (strcmp(dp->path, "root") == 0)
	{
		// null terminate the filename in case we don't find anything
		nfo->fname[0] = '\0';

		for(; root_index < (sizeof(root_drives) / sizeof(root_drives[0])); root_index++)
		{
			if(!nxIsDriveMounted(root_drives[root_index][1]))
				continue;

			nfo->fname[0] = root_drives[root_index][1];
			nfo->fname[1] = '\0';
			nfo->fattrib = AM_DIR;

			// Create default year and time for root dirs
			nfo->fdate = 20 << 9; //Year 2000
			nfo->fdate |= 1 << 5; //Jan
			nfo->fdate |= 1 << 0; //1st
			nfo->ftime = 0;

			// Break out of the loop once we find a valid drive
			break;
		}

		// Increment the root index for the next call
		root_index++;

		return FR_OK;
	}
#endif

	if (dp->h == INVALID_HANDLE_VALUE)
	{
		dp->h = FindFirstFile(dp->path, &findFileData);
		if (dp->h == INVALID_HANDLE_VALUE)
		{
			FILE_DBG("First file. No files found\n");
			nfo->fname[0] = '\0';
			return FR_OK;
		}
	}
	else
	{
		if (FindNextFile(dp->h, &findFileData) == 0)
		{
			FILE_DBG("No more files\n");
			nfo->fname[0] = '\0';
			CloseHandle(dp->h);
			return FR_OK;
		}
	}

	// Populate the file info struct
	strncpy(nfo->fname, findFileData.cFileName, _MAX_LFN);
	nfo->fattrib = win_to_ftps_attr(findFileData.dwFileAttributes);
	nfo->fsize = findFileData.nFileSizeLow;
	win_to_ftps_time(findFileData.ftLastWriteTime, &nfo->fdate, &nfo->ftime);
	FILE_DBG("Found %s in %s\n", nfo->fname, dp->path);
	return FR_OK;
}

FRESULT ftps_f_unlink(const char *path)
{
	char win_path[_MAX_LFN];
	char *p = get_win_path(path, win_path);
	FILE_DBG("Deleting %s\n", path);
	DWORD attr = GetFileAttributesA(p);
	if (attr & FILE_ATTRIBUTE_DIRECTORY)
	{
		RemoveDirectory(p);
	}
	else
	{
		DeleteFile(p);
	}
	return FR_OK;
}

typedef struct async_writer_mbox_item {
	FIL *fp;
	void *write_buffer;
} async_writer_mbox_item_t;
static HANDLE async_writer_semaphore;
// Each client can have at most one queued write.
static async_writer_mbox_item_t async_writer_mbox[FTP_NBR_CLIENTS];
static size_t async_writer_mbox_tail;
static SRWLOCK async_writer_lock = SRWLOCK_INIT;

static BOOL write_block(FIL *fp, const void *buffer, DWORD size)
{
	DWORD written;
	return WriteFile(fp->h, buffer, size, &written, NULL) && written == size;
}

static DWORD WINAPI async_writer_thread(LPVOID lpThreadParameter)
{
	size_t head = 0;
	while (1)
	{
		WaitForSingleObject(async_writer_semaphore, INFINITE);
		async_writer_mbox_item_t item = async_writer_mbox[head];
		head = (head + 1) % FTP_NBR_CLIENTS;
		item.fp->write_failed = !write_block(item.fp, item.write_buffer, FILE_CACHE_SIZE);
		SetEvent(item.fp->write_complete);
	}
	return 0;
}

static BOOL start_writer(void)
{
	AcquireSRWLockExclusive(&async_writer_lock);
	if (!async_writer_semaphore)
	{
		async_writer_semaphore = CreateSemaphore(NULL, 0, FTP_NBR_CLIENTS, NULL);
		if (async_writer_semaphore)
		{
			HANDLE thread = CreateThread(NULL, 0, async_writer_thread, NULL, 0, NULL);
			if (thread)
				CloseHandle(thread);
			else
			{
				CloseHandle(async_writer_semaphore);
				async_writer_semaphore = NULL;
			}
		}
	}
	BOOL started = async_writer_semaphore != NULL;
	ReleaseSRWLockExclusive(&async_writer_lock);
	return started;
}

static BOOL wait_for_write(FIL *fp)
{
	if (fp->write_pending)
	{
		if (WaitForSingleObject(fp->write_complete, INFINITE) != WAIT_OBJECT_0)
			return FALSE;
		fp->write_pending = FALSE;
	}
	return !fp->write_failed;
}

FRESULT ftps_f_open(FIL *fp, const char *path, uint8_t mode)
{
	DWORD access = (mode & FA_READ) ? GENERIC_READ : 0;
	DWORD disposition = (mode & FA_CREATE_ALWAYS) ? CREATE_ALWAYS : OPEN_EXISTING;
	DWORD flags = FILE_ATTRIBUTE_NORMAL;
	memset(fp, 0, sizeof(FIL));

	if (mode & FA_WRITE)
	{
		if (!start_writer())
			return FR_NOT_READY;
		fp->write_complete = CreateEvent(NULL, FALSE, FALSE, NULL);
		if (!fp->write_complete)
			return FR_NOT_READY;
		// Allow a byte-exact final write. Sector padding can take a legal
		// FATX file past UINT32_MAX before it can be truncated.
		access |= GENERIC_WRITE | DELETE;
	}
	else
	{
		flags |= FILE_FLAG_NO_BUFFERING;
	}

	get_win_path(path, fp->path);
	FILE_DBG("Opening %s\n", fp->path);
	fp->h = CreateFileA(fp->path, access, FILE_SHARE_READ, NULL, disposition, flags, NULL);
	if (fp->h == INVALID_HANDLE_VALUE)
	{
		if (fp->write_complete)
			CloseHandle(fp->write_complete);
		return FR_NO_FILE;
	}
	return FR_OK;
}

size_t ftps_f_size(FIL *fp)
{
	LARGE_INTEGER size;
	return GetFileSizeEx(fp->h, &size) ? size.LowPart : 0;
}

FRESULT ftps_f_close(FIL *fp)
{
	FRESULT res = FR_OK;
	if (fp->write_complete)
	{
		if (!wait_for_write(fp))
			res = FR_DISK_ERR;

		if (fp->upload_bytes > UINT32_MAX)
		{
			// Discard this specific partial upload, even if the path is reused.
			FILE_DISPOSITION_INFO disposition = { TRUE };
			if (!SetFileInformationByHandle(fp->h, FileDispositionInfo, &disposition, sizeof(disposition)))
				res = FR_DISK_ERR;
		}
		else if (res == FR_OK && fp->bytes_cached &&
		         !write_block(fp, fp->cache_buf[fp->cache_index], fp->bytes_cached))
		{
			res = FR_DISK_ERR;
		}
		CloseHandle(fp->write_complete);
	}
	if (!CloseHandle(fp->h))
		res = FR_DISK_ERR;
	return res;
}

FRESULT ftps_f_write(FIL *fp, struct pbuf *p)
{
	// Count the whole packet before copying it, including data still queued
	// or cached. Only the receiving thread updates this 64-bit counter.
	fp->upload_bytes += p->tot_len;
	if (fp->upload_bytes > UINT32_MAX)
		return FR_FILE_TOO_LARGE;

	uint32_t space = FILE_CACHE_SIZE - fp->bytes_cached;
	uint16_t len = p->tot_len < space ? p->tot_len : space;
	if (pbuf_copy_partial(p, fp->cache_buf[fp->cache_index] + fp->bytes_cached, len, 0) != len)
		return FR_INT_ERR;
	fp->bytes_cached += len;
	if (fp->bytes_cached == FILE_CACHE_SIZE)
	{
		if (!wait_for_write(fp))
			return FR_DISK_ERR;

		// Publish a complete entry before another client can signal the writer.
		AcquireSRWLockExclusive(&async_writer_lock);
		async_writer_mbox_item_t *item = &async_writer_mbox[async_writer_mbox_tail];
		item->fp = fp;
		item->write_buffer = fp->cache_buf[fp->cache_index];
		BOOL queued = ReleaseSemaphore(async_writer_semaphore, 1, NULL);
		if (queued)
			async_writer_mbox_tail = (async_writer_mbox_tail + 1) % FTP_NBR_CLIENTS;
		ReleaseSRWLockExclusive(&async_writer_lock);
		if (!queued)
		{
			fp->write_failed = TRUE;
			return FR_DISK_ERR;
		}
		fp->write_pending = TRUE;

		fp->cache_index ^= 1;
		fp->bytes_cached = 0;
		uint16_t remaining = p->tot_len - len;
		if (remaining && pbuf_copy_partial(p, fp->cache_buf[fp->cache_index], remaining, len) != remaining)
			return FR_INT_ERR;
		fp->bytes_cached = remaining;
	}
	return FR_OK;
}

FRESULT ftps_f_read(FIL *fp, void *buffer, uint32_t len, uint32_t *read, uint32_t position)
{
	HANDLE hfile = fp->h;
	SetFilePointer(hfile, position, NULL, FILE_BEGIN);
	return (ReadFile(hfile, (LPVOID)buffer, len, (LPDWORD)read, NULL)) ? FR_OK : FR_INVALID_PARAMETER;
}

FRESULT ftps_f_mkdir(const char *path)
{
	char win_path[_MAX_LFN];
	get_win_path(path, win_path);
	FILE_DBG("Creating dir %s\n", win_path);
	BOOL res = CreateDirectoryA(win_path, NULL);
	FILE_DBG("%s path: %s; success: %d\n", __FUNCTION__, win_path, res != 0);
	return (res) ? FR_OK : FR_INVALID_PARAMETER;
}

FRESULT ftps_f_rename(const char *from, const char *to)
{
	char win_from[_MAX_LFN];
	char win_to[_MAX_LFN];
	get_win_path(from, win_from);
	get_win_path(to, win_to);
	return (MoveFile(win_from, win_to)) ? FR_OK : FR_INVALID_PARAMETER;
}

FRESULT ftps_f_utime(const char *path, const FILINFO *fno)
{
	// http://elm-chan.org/fsw/ff/doc/utime.html
	FILE_DBG("%s: NOT IMPLEMENTED\n", __FUNCTION__);
	return FR_OK;
}

FRESULT ftps_f_getfree(const char *path, uint32_t *nclst, void *fs)
{
	// Not implemented
	FILE_DBG("%s: NOT IMPLEMENTED\n", __FUNCTION__);
	return FR_OK;
}
