// SPDX-License-Identifier: MIT
// Run the actual FTP handlers on a loopback socket. The test runner supplies
// both ends of the control connection and an isolated working directory.
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include <arpa/inet.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// SDK stand-ins for a single client and small synchronous fixture uploads.
typedef FILE *HANDLE;
typedef int BOOL, SRWLOCK, sys_thread_t, err_t;
typedef uint32_t DWORD, *LPDWORD, FILETIME, ip_addr_t;
typedef uint64_t ULONGLONG;
typedef void *LPVOID;
typedef union { int64_t QuadPart; uint32_t LowPart; } LARGE_INTEGER;
typedef struct { LARGE_INTEGER EndOfFile; } FILE_END_OF_FILE_INFO;
typedef struct { BOOL DeleteFile; } FILE_DISPOSITION_INFO;
typedef struct { int wYear, wMonth, wDay, wHour, wMinute, wSecond; } SYSTEMTIME;
typedef struct {
    DWORD dwFileAttributes, nFileSizeHigh, nFileSizeLow, ftLastWriteTime;
    char cFileName[256];
} WIN32_FIND_DATA, WIN32_FILE_ATTRIBUTE_DATA;
enum {
    FALSE, TRUE, FILE_ATTRIBUTE_DIRECTORY, FILE_ATTRIBUTE_HIDDEN, FILE_ATTRIBUTE_ARCHIVE,
    FILE_ATTRIBUTE_SYSTEM, FILE_ATTRIBUTE_READONLY, GENERIC_READ, GENERIC_WRITE, DELETE,
    CREATE_ALWAYS, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, FILE_FLAG_NO_BUFFERING,
    TCP_MSS = 1460, ERR_OK = 0, ERR_CLSD = -1, ERR_TIMEOUT = -2, WAIT_OBJECT_0 = 0
};
#define WINAPI
#define INVALID_HANDLE_VALUE NULL
#define INVALID_FILE_SIZE UINT32_MAX
#define INVALID_FILE_ATTRIBUTES UINT32_MAX
#define SRWLOCK_INIT 0
#define AcquireSRWLockExclusive(...) ((void)0)
#define ReleaseSRWLockExclusive(...) ((void)0)
#define CreateSemaphore(...) stderr
#define CreateThread(...) stderr
#define CreateEvent(...) stderr
#define WaitForSingleObject(...) WAIT_OBJECT_0
#define SetEvent(...) ((void)0)
#define ReleaseSemaphore(...) (abort(), FALSE)
static bool CloseHandle(HANDLE h) { return !h || h == stderr || fclose(h) == 0; }
#define FindFirstFile(...) NULL
#define FindNextFile(...) FALSE
#define RemoveDirectory(...) ((void)0)
#define DeleteFile(...) ((void)0)
#define CreateDirectoryA(...) FALSE
#define MoveFile(...) FALSE
#define FileTimeToSystemTime(t,s) (*(s) = (SYSTEMTIME){2000,1,1,0,0,0})
#define GetFileTime(...) FALSE
#define GetFileAttributesA(p) (access(local_name(p), F_OK) ? INVALID_FILE_ATTRIBUTES : 0)
#define CreateFileA(p,a,b,c,mode,d,e) fopen(local_name(p), (mode) == CREATE_ALWAYS ? "wb" : "rb")
#define GetFileSize(h,p) file_size(h)
#define GetFileSizeEx(h,s) ((s)->QuadPart = file_size(h), TRUE)
#define GetFileAttributesExA(p,k,d) file_info(p,d)
#define WriteFile(h,b,n,w,o) ((*(w) = fwrite(b,1,n,h)) == (n))
#define SetFileInformationByHandle(h,t,s,n) set_size(h,(void *)(s))
#define FILE_BEGIN SEEK_SET
#define SetFilePointer(h,p,high,m) seek_file(h,(int32_t)(p))
#define SetFilePointerEx(h,p,out,m) seek_file(h,(p).QuadPart)
#define ReadFile(h,b,n,r,o) read_file(h,b,n,r)

static const char *local_name(const char *path)
{
    assert(*path == '\\' && path[1] && path[1] != '.' && !strpbrk(path + 1, "/\\"));
    return path + 1;
}

static uint32_t file_size(FILE *file)
{
    struct stat st;
    assert(fstat(fileno(file), &st) == 0 && st.st_size <= UINT32_MAX);
    return st.st_size;
}

static bool file_info(const char *path, WIN32_FILE_ATTRIBUTE_DATA *info)
{
    struct stat st;
    if (stat(local_name(path), &st)) return false;
    *info = (WIN32_FILE_ATTRIBUTE_DATA){.nFileSizeLow = st.st_size};
    return true;
}

static bool set_size(FILE *file, FILE_END_OF_FILE_INFO *size)
{
    return fflush(file) == 0 && ftruncate(fileno(file), size->EndOfFile.QuadPart) == 0;
}

// Model unbuffered reads. A rejected seek leaves the file cursor unchanged.
static bool seek_file(FILE *file, int64_t offset)
{
    return offset >= 0 && offset % 4096 == 0 && !getenv("FAIL_SEEK")
           && fseeko(file, offset, SEEK_SET) == 0;
}

static bool read_file(FILE *file, void *buf, DWORD length, DWORD *count)
{
    assert((uintptr_t)buf % 4096 == 0 && length % 4096 == 0);
    *count = getenv("SHORT_FILE") ? 0 : fread(buf, 1, length, file);
    return !ferror(file);
}

struct netconn { int fd; };
struct netbuf { char line[512]; };
struct pbuf { uint16_t tot_len; char bytes[4096]; };
#include "ftp.h"

static ftp_data_t session;
static struct netconn control = {STDOUT_FILENO}, listener, data;
static uint16_t passive_port;
#undef FTP_DATA_PORT
#define FTP_DATA_PORT (passive_port - session.data_port_incremented)
#define IP_ADDR4(ip,a,b,c,d) (*(ip) = htonl(INADDR_LOOPBACK))
#define ip_addr_get_ip4_u32(ip) htonl(INADDR_LOOPBACK)
#define netconn_addr(...) ((void)0)
#define netconn_peer(...) ((void)0)
#define netconn_new(type) (&listener)
#define netconn_bind(c,ip,port) bind_local(c)
#define netconn_listen(c) listen((c)->fd, 1)
#define netconn_connect(...) ERR_CLSD
#define netconn_close(c) close((c)->fd)
#define netconn_delete(...) ((void)0)
#define netbuf_delete(...) ((void)0)
#define pbuf_free(...) ((void)0)
#define pbuf_copy_partial(p,d,n,i) (memcpy(d,(p)->bytes+(i),n), (n))

static int bind_local(struct netconn *conn)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof(addr);
    conn->fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(conn->fd >= 0 && bind(conn->fd, (void *)&addr, n) == 0);
    assert(getsockname(conn->fd, (void *)&addr, &n) == 0);
    session.data_port = passive_port = ntohs(addr.sin_port);
    return ERR_OK;
}

static int netconn_accept(struct netconn *conn, struct netconn **out)
{
    data.fd = accept(conn->fd, NULL, NULL);
    assert(data.fd >= 0);
    *out = &data;
    return ERR_OK;
}

static int netconn_recv(struct netconn *conn, struct netbuf **out)
{
    static struct netbuf input;
    *out = &input;
    return fgets(input.line, sizeof(input.line), stdin) ? ERR_OK : ERR_CLSD;
}

static void netbuf_data(struct netbuf *input, void **buf, uint16_t *length)
{
    *buf = input->line;
    *length = strlen(input->line);
}

static int netconn_recv_tcp_pbuf(struct netconn *conn, struct pbuf **out)
{
    static struct pbuf packet;
    ssize_t n = read(conn->fd, packet.bytes, sizeof(packet.bytes));
    assert(n >= 0);
    packet.tot_len = n;
    *out = &packet;
    return n ? ERR_OK : ERR_CLSD;
}

static int netconn_write(struct netconn *conn, const void *buf, size_t n, int flags)
{
    return send(conn->fd, buf, n, MSG_NOSIGNAL) == (ssize_t)n ? ERR_OK : ERR_CLSD;
}

#define NETCONN_COPY 0
#include "ftp_file.c"
#include "ftp_server.c"

int main(void)
{
    ftp_set_username("fixture");
    ftp_set_password("fixture");
    ftp_service(&control, &session);
    return 0;
}
