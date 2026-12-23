// SPDX-License-Identifier: MIT
// Minimal SMB1 client for listing and reading a game share.
// A missing share times out and reports an error instead of hanging.

#include "sodiumx.h"
#include "dash_smb.h"
#include "dash_fileops.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifndef NXDK
#include <signal.h>
#endif
#include <stdint.h>
#ifndef NXDK
#include <sys/stat.h>
#endif

#ifdef NXDK
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <lwip/inet.h>
#define smb_close lwip_close
#define smb_recv lwip_recv
#define smb_send lwip_send
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define smb_close close
#define smb_recv recv
#define smb_send send
#endif

#define SMB_BUF_SIZE DASH_SMB_BUF_SIZE
#define SMB_TIMEOUT_SEC 4
#define SMB_MAX_PACKET 4356
#define SMB_CACHE_NAME "smb"

/* Scanner and copier share one SMB connection. Only the workers take this
 * mutex, and each uses a snapshot of the last saved settings. */
static SDL_mutex *smb_lock;
static SDL_SpinLock settings_lock;
typedef struct {
    char server[SMB_BUF_SIZE], share[SMB_BUF_SIZE];
    char user[SMB_BUF_SIZE], password[SMB_BUF_SIZE];
} smb_config_t;
static smb_config_t edited, saved, active;
static char smb_status[96];
static SDL_atomic_t copy_cancelled;
static bool copying;

static bool begin_operation(bool launch)
{
    if (!smb_lock || SDL_LockMutex(smb_lock) != 0) return false;
    SDL_AtomicLock(&settings_lock);
    active = saved;
    SDL_AtomicUnlock(&settings_lock);
    copying = launch;
    return true;
}

static void end_operation(void)
{
    memset(&active, 0, sizeof(active));
    SDL_UnlockMutex(smb_lock);
}

static bool cancelled(void)
{
    return copying && SDL_AtomicGet(&copy_cancelled);
}

typedef struct {
    int fd;
    uint16_t uid;
    uint16_t tid;
    uint16_t mid;
    uint32_t session_key;
    bool unicode;
} smb_conn_t;

typedef struct {
    char name[64];
    bool is_dir;
    uint32_t size;
} smb_dirent_t;

static void set_status(const char *text)
{
    SDL_AtomicLock(&settings_lock);
    strncpy(smb_status, text ? text : "", sizeof(smb_status) - 1);
    smb_status[sizeof(smb_status) - 1] = '\0';
    SDL_AtomicUnlock(&settings_lock);
}

static const char *data_root(void)
{
#ifdef NXDK
    return "E:\\UDATA\\SodiumX";
#else
    return ".";
#endif
}

static void cache_root(char *out, size_t out_len)
{
    lv_snprintf(out, out_len, "%s%c%s", data_root(), DASH_PATH_SEPARATOR, SMB_CACHE_NAME);
}

static int pref_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], SMB_BUF_SIZE - 1);
        dst[SMB_BUF_SIZE - 1] = '\0';
    }
    return 0;
}

static void pref_load(const char *key, char *dst)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    dst[0] = '\0';
    lv_snprintf(cmd, sizeof(cmd), "SELECT value FROM horizonx_prefs WHERE key = \"%s\"", key);
    db_command_with_callback(cmd, pref_cb, dst);
}

static bool pref_save(const char *key, const char *value)
{
    char previous[SMB_BUF_SIZE];
    pref_load(key, previous);
    bool changed = strcmp(previous, value) != 0;
    memset(previous, 0, sizeof(previous));
    if (changed)
    {
        /* Bound values stay out of the SQL diagnostic log. */
        db_insert("INSERT OR REPLACE INTO horizonx_prefs (key, value) VALUES (?, ?)",
                  2, "%s,%s", key, value);
    }
    return changed;
}

void dash_smb_init(void)
{
#ifndef NXDK
    signal(SIGPIPE, SIG_IGN);
#endif
    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);
    pref_load("smb_server", edited.server);
    pref_load("smb_share", edited.share);
    pref_load("smb_user", edited.user);
    pref_load("smb_password", edited.password);
    saved = edited;
    if (!smb_lock) smb_lock = SDL_CreateMutex();
    set_status("");
}

bool dash_smb_save(void)
{
    bool changed = pref_save("smb_server", edited.server);
    changed |= pref_save("smb_share", edited.share);
    changed |= pref_save("smb_user", edited.user);
    changed |= pref_save("smb_password", edited.password);
    SDL_AtomicLock(&settings_lock);
    saved = edited;
    SDL_AtomicUnlock(&settings_lock);
    return changed;
}

char *dash_smb_server_buf(void) { return edited.server; }
char *dash_smb_share_buf(void) { return edited.share; }
char *dash_smb_user_buf(void) { return edited.user; }
char *dash_smb_password_buf(void) { return edited.password; }
int dash_smb_buf_size(void) { return SMB_BUF_SIZE; }
const char *dash_smb_status(void)
{
    static char text[sizeof(smb_status)];
    SDL_AtomicLock(&settings_lock);
    memcpy(text, smb_status, sizeof(text));
    SDL_AtomicUnlock(&settings_lock);
    return text;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static bool send_all(int fd, const uint8_t *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len)
    {
        int n = smb_send(fd, buf + sent, len - sent, 0);
        if (n <= 0)
            return false;
        sent += (size_t)n;
    }
    return true;
}

static bool recv_all(int fd, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len)
    {
        int n = smb_recv(fd, buf + got, len - got, 0);
        if (n <= 0)
            return false;
        got += (size_t)n;
    }
    return true;
}

static bool smb_send_packet(smb_conn_t *c, const uint8_t *smb, size_t len)
{
    uint8_t hdr[4];
    hdr[0] = 0;
    hdr[1] = (uint8_t)((len >> 16) & 0xFF);
    hdr[2] = (uint8_t)((len >> 8) & 0xFF);
    hdr[3] = (uint8_t)(len & 0xFF);
    return send_all(c->fd, hdr, 4) && send_all(c->fd, smb, len);
}

static bool smb_recv_packet(smb_conn_t *c, uint8_t *smb, size_t *len)
{
    uint8_t hdr[4];
    uint32_t n;
    if (!recv_all(c->fd, hdr, 4))
        return false;
    n = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
    if (n < 32 || n > SMB_MAX_PACKET)
        return false;
    if (!recv_all(c->fd, smb, n))
        return false;
    *len = n;
    return true;
}

static void smb_header(smb_conn_t *c, uint8_t *pkt, uint8_t cmd, uint16_t flags2)
{
    memset(pkt, 0, 32);
    pkt[0] = 0xFF; pkt[1] = 'S'; pkt[2] = 'M'; pkt[3] = 'B';
    pkt[4] = cmd;
    pkt[9] = 0x18; /* case insensitive + canonical */
    wr16(pkt + 10, flags2);
    wr16(pkt + 24, c->tid);
    wr16(pkt + 26, 0xFEFF);
    wr16(pkt + 28, c->uid);
    wr16(pkt + 30, ++c->mid);
}

static int smb_connect_tcp(const char *host)
{
    struct hostent *he;
    struct sockaddr_in addr;
    int fd;
    int flags;
    fd_set wfds;
    struct timeval tv;
    int err = 0;
    socklen_t errlen = sizeof(err);

    he = gethostbyname(host);
    if (he == NULL || he->h_addr_list == NULL || he->h_addr_list[0] == NULL)
        return -1;

    fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

#ifdef NXDK
    {
        int timeout = SMB_TIMEOUT_SEC * 1000;
        lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    }
#else
    {
        struct timeval timeout;
        timeout.tv_sec = SMB_TIMEOUT_SEC;
        timeout.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#endif

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(445);
    memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
    {
#ifndef NXDK
        if (errno != EINPROGRESS)
        {
            smb_close(fd);
            return -1;
        }
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        tv.tv_sec = SMB_TIMEOUT_SEC;
        tv.tv_usec = 0;
        if (select(fd + 1, NULL, &wfds, NULL, &tv) <= 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errlen) != 0 || err != 0)
        {
            smb_close(fd);
            return -1;
        }
#else
        smb_close(fd);
        return -1;
#endif
    }
#ifndef NXDK
    /* connect() can finish immediately on a local server; always leave the socket blocking. */
    fcntl(fd, F_SETFL, flags);
#endif
    return fd;
}

static size_t put_unicode(uint8_t *dst, const char *src)
{
    size_t n = 0;
    while (*src)
    {
        dst[n++] = (uint8_t)*src++;
        dst[n++] = 0;
    }
    dst[n++] = 0;
    dst[n++] = 0;
    return n;
}

static void unicode_to_ascii(char *dst, size_t dst_len, const uint8_t *src, size_t bytes)
{
    size_t i, o = 0;
    for (i = 0; i + 1 < bytes && o + 1 < dst_len; i += 2)
    {
        if (src[i] == 0 && src[i + 1] == 0)
            break;
        dst[o++] = (src[i + 1] == 0 && src[i] >= 32 && src[i] < 127) ? (char)src[i] : '_';
    }
    dst[o] = '\0';
}

/* Compact MD4 for NTLM. */
static void md4(const uint8_t *msg, size_t len, uint8_t out[16])
{
    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    uint8_t block[64];
    size_t i, off = 0;
    uint64_t bits = (uint64_t)len * 8;
    int first = 1;

    while (first || off < len || (off == len && (len % 64) != 56))
    {
        size_t chunk = 0;
        uint32_t x[16], a, b, c, d;
        memset(block, 0, 64);
        if (off < len)
        {
            chunk = len - off;
            if (chunk > 64) chunk = 64;
            memcpy(block, msg + off, chunk);
            off += chunk;
        }
        if (chunk < 64)
        {
            if (chunk < 56 || first == 0 || off < len)
            {
                if (off >= len && (len % 64) < 56)
                    block[chunk] = 0x80;
                else if (off >= len && (len % 64) >= 56 && chunk == 0)
                    block[0] = 0; /* padding continuation */
                else if (chunk < 56)
                    block[chunk] = 0x80;
            }
            if ((off >= len) && ((len % 64) < 56 || chunk == 0))
            {
                if ((len % 64) >= 56 && chunk != 0)
                {
                    /* need extra block */
                }
                else
                {
                    for (i = 0; i < 8; i++)
                        block[56 + i] = (uint8_t)(bits >> (8 * i));
                    first = 0;
                    off = len + 1;
                }
            }
        }
        if (chunk == 64)
            first = 1;
        for (i = 0; i < 16; i++)
            x[i] = rd32(block + i * 4);
        a = a0; b = b0; c = c0; d = d0;
#define F(x,y,z) (((x)&(y)) | ((~(x))&(z)))
#define G(x,y,z) (((x)&(y)) | ((x)&(z)) | ((y)&(z)))
#define H(x,y,z) ((x)^(y)^(z))
#define ROL(v,s) (((v)<<(s)) | ((v)>>(32-(s))))
#define STEP(f,a,b,c,d,x,s) a = ROL(a + f(b,c,d) + x, s)
        STEP(F,a,b,c,d,x[0],3); STEP(F,d,a,b,c,x[1],7); STEP(F,c,d,a,b,x[2],11); STEP(F,b,c,d,a,x[3],19);
        STEP(F,a,b,c,d,x[4],3); STEP(F,d,a,b,c,x[5],7); STEP(F,c,d,a,b,x[6],11); STEP(F,b,c,d,a,x[7],19);
        STEP(F,a,b,c,d,x[8],3); STEP(F,d,a,b,c,x[9],7); STEP(F,c,d,a,b,x[10],11); STEP(F,b,c,d,a,x[11],19);
        STEP(F,a,b,c,d,x[12],3); STEP(F,d,a,b,c,x[13],7); STEP(F,c,d,a,b,x[14],11); STEP(F,b,c,d,a,x[15],19);
        STEP(G,a,b,c,d,x[0]+0x5a827999,3); STEP(G,d,a,b,c,x[4]+0x5a827999,5); STEP(G,c,d,a,b,x[8]+0x5a827999,9); STEP(G,b,c,d,a,x[12]+0x5a827999,13);
        STEP(G,a,b,c,d,x[1]+0x5a827999,3); STEP(G,d,a,b,c,x[5]+0x5a827999,5); STEP(G,c,d,a,b,x[9]+0x5a827999,9); STEP(G,b,c,d,a,x[13]+0x5a827999,13);
        STEP(G,a,b,c,d,x[2]+0x5a827999,3); STEP(G,d,a,b,c,x[6]+0x5a827999,5); STEP(G,c,d,a,b,x[10]+0x5a827999,9); STEP(G,b,c,d,a,x[14]+0x5a827999,13);
        STEP(G,a,b,c,d,x[3]+0x5a827999,3); STEP(G,d,a,b,c,x[7]+0x5a827999,5); STEP(G,c,d,a,b,x[11]+0x5a827999,9); STEP(G,b,c,d,a,x[15]+0x5a827999,13);
        STEP(H,a,b,c,d,x[0]+0x6ed9eba1,3); STEP(H,d,a,b,c,x[8]+0x6ed9eba1,9); STEP(H,c,d,a,b,x[4]+0x6ed9eba1,11); STEP(H,b,c,d,a,x[12]+0x6ed9eba1,15);
        STEP(H,a,b,c,d,x[2]+0x6ed9eba1,3); STEP(H,d,a,b,c,x[10]+0x6ed9eba1,9); STEP(H,c,d,a,b,x[6]+0x6ed9eba1,11); STEP(H,b,c,d,a,x[14]+0x6ed9eba1,15);
        STEP(H,a,b,c,d,x[1]+0x6ed9eba1,3); STEP(H,d,a,b,c,x[9]+0x6ed9eba1,9); STEP(H,c,d,a,b,x[5]+0x6ed9eba1,11); STEP(H,b,c,d,a,x[13]+0x6ed9eba1,15);
        STEP(H,a,b,c,d,x[3]+0x6ed9eba1,3); STEP(H,d,a,b,c,x[11]+0x6ed9eba1,9); STEP(H,c,d,a,b,x[7]+0x6ed9eba1,11); STEP(H,b,c,d,a,x[15]+0x6ed9eba1,15);
#undef STEP
#undef ROL
#undef H
#undef G
#undef F
        a0 += a; b0 += b; c0 += c; d0 += d;
        if (off > len && ((len % 64) < 56 || chunk == 0))
            break;
        if (chunk < 64 && (len % 64) >= 56 && chunk != 0)
        {
            /* second padding block handled by loop */
            first = 0;
        }
        if (chunk < 64 && (len % 64) < 56)
            break;
        if (off > len)
            break;
    }
    wr32(out, a0); wr32(out + 4, b0); wr32(out + 8, c0); wr32(out + 12, d0);
}

/* The MD4 helper above is easy to get wrong for padding. Use a simpler
 * two-block implementation that covers passwords up to 27 UTF-16 chars. */
static void md4_short(const uint8_t *msg, size_t len, uint8_t out[16])
{
    uint8_t block[128];
    size_t total;
    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    int blocks, bi;

    memset(block, 0, sizeof(block));
    memcpy(block, msg, len);
    block[len] = 0x80;
    total = (len < 56) ? 64 : 128;
    {
        uint64_t bits = (uint64_t)len * 8;
        for (int i = 0; i < 8; i++)
            block[total - 8 + i] = (uint8_t)(bits >> (8 * i));
    }
    blocks = (int)(total / 64);
    for (bi = 0; bi < blocks; bi++)
    {
        uint32_t x[16], a = a0, b = b0, c = c0, d = d0;
        int i;
        for (i = 0; i < 16; i++)
            x[i] = rd32(block + bi * 64 + i * 4);
#define F(x,y,z) (((x)&(y)) | ((~(x))&(z)))
#define G(x,y,z) (((x)&(y)) | ((x)&(z)) | ((y)&(z)))
#define H(x,y,z) ((x)^(y)^(z))
#define ROL(v,s) (((v)<<(s)) | ((v)>>(32-(s))))
#define R1(a,b,c,d,k,s) a = ROL(a + F(b,c,d) + x[k], s)
#define R2(a,b,c,d,k,s) a = ROL(a + G(b,c,d) + x[k] + 0x5a827999, s)
#define R3(a,b,c,d,k,s) a = ROL(a + H(b,c,d) + x[k] + 0x6ed9eba1, s)
        R1(a,b,c,d,0,3); R1(d,a,b,c,1,7); R1(c,d,a,b,2,11); R1(b,c,d,a,3,19);
        R1(a,b,c,d,4,3); R1(d,a,b,c,5,7); R1(c,d,a,b,6,11); R1(b,c,d,a,7,19);
        R1(a,b,c,d,8,3); R1(d,a,b,c,9,7); R1(c,d,a,b,10,11); R1(b,c,d,a,11,19);
        R1(a,b,c,d,12,3); R1(d,a,b,c,13,7); R1(c,d,a,b,14,11); R1(b,c,d,a,15,19);
        R2(a,b,c,d,0,3); R2(d,a,b,c,4,5); R2(c,d,a,b,8,9); R2(b,c,d,a,12,13);
        R2(a,b,c,d,1,3); R2(d,a,b,c,5,5); R2(c,d,a,b,9,9); R2(b,c,d,a,13,13);
        R2(a,b,c,d,2,3); R2(d,a,b,c,6,5); R2(c,d,a,b,10,9); R2(b,c,d,a,14,13);
        R2(a,b,c,d,3,3); R2(d,a,b,c,7,5); R2(c,d,a,b,11,9); R2(b,c,d,a,15,13);
        R3(a,b,c,d,0,3); R3(d,a,b,c,8,9); R3(c,d,a,b,4,11); R3(b,c,d,a,12,15);
        R3(a,b,c,d,2,3); R3(d,a,b,c,10,9); R3(c,d,a,b,6,11); R3(b,c,d,a,14,15);
        R3(a,b,c,d,1,3); R3(d,a,b,c,9,9); R3(c,d,a,b,5,11); R3(b,c,d,a,13,15);
        R3(a,b,c,d,3,3); R3(d,a,b,c,11,9); R3(c,d,a,b,7,11); R3(b,c,d,a,15,15);
#undef R3
#undef R2
#undef R1
#undef ROL
#undef H
#undef G
#undef F
        a0 += a; b0 += b; c0 += c; d0 += d;
    }
    wr32(out, a0); wr32(out + 4, b0); wr32(out + 8, c0); wr32(out + 12, d0);
}

static void des_key_setup(const uint8_t key[7], uint8_t out[8])
{
    out[0] = key[0] & 0xFE;
    out[1] = (uint8_t)(((key[0] << 7) | (key[1] >> 1)) & 0xFE);
    out[2] = (uint8_t)(((key[1] << 6) | (key[2] >> 2)) & 0xFE);
    out[3] = (uint8_t)(((key[2] << 5) | (key[3] >> 3)) & 0xFE);
    out[4] = (uint8_t)(((key[3] << 4) | (key[4] >> 4)) & 0xFE);
    out[5] = (uint8_t)(((key[4] << 3) | (key[5] >> 5)) & 0xFE);
    out[6] = (uint8_t)(((key[5] << 2) | (key[6] >> 6)) & 0xFE);
    out[7] = (uint8_t)((key[6] << 1) & 0xFE);
}

/* Minimal DES encrypt for NTLM. Tables omitted in favor of a compact impl. */
static void des_encrypt(const uint8_t key[8], const uint8_t in[8], uint8_t out[8])
{
    /* Use a tiny software DES. This is the standard NTLM 7-byte key path. */
    static const uint8_t ip[64] = {
        58,50,42,34,26,18,10,2,60,52,44,36,28,20,12,4,
        62,54,46,38,30,22,14,6,64,56,48,40,32,24,16,8,
        57,49,41,33,25,17,9,1,59,51,43,35,27,19,11,3,
        61,53,45,37,29,21,13,5,63,55,47,39,31,23,15,7};
    static const uint8_t fp[64] = {
        40,8,48,16,56,24,64,32,39,7,47,15,55,23,63,31,
        38,6,46,14,54,22,62,30,37,5,45,13,53,21,61,29,
        36,4,44,12,52,20,60,28,35,3,43,11,51,19,59,27,
        34,2,42,10,50,18,58,26,33,1,41,9,49,17,57,25};
    static const uint8_t pc1[56] = {
        57,49,41,33,25,17,9,1,58,50,42,34,26,18,10,2,59,51,43,35,27,19,11,3,60,52,44,36,
        63,55,47,39,31,23,15,7,62,54,46,38,30,22,14,6,61,53,45,37,29,21,13,5,28,20,12,4};
    static const uint8_t pc2[48] = {
        14,17,11,24,1,5,3,28,15,6,21,10,23,19,12,4,26,8,16,7,27,20,13,2,
        41,52,31,37,47,55,30,40,51,45,33,48,44,49,39,56,34,53,46,42,50,36,29,32};
    static const uint8_t shifts[16] = {1,1,2,2,2,2,2,2,1,2,2,2,2,2,2,1};
    static const uint8_t e[48] = {
        32,1,2,3,4,5,4,5,6,7,8,9,8,9,10,11,12,13,12,13,14,15,16,17,
        16,17,18,19,20,21,20,21,22,23,24,25,24,25,26,27,28,29,28,29,30,31,32,1};
    static const uint8_t p[32] = {
        16,7,20,21,29,12,28,17,1,15,23,26,5,18,31,10,2,8,24,14,32,27,3,9,19,13,30,6,22,11,4,25};
    static const uint8_t sbox[8][64] = {
        {14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7,0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0,15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13},
        {15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10,3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15,13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9},
        {10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8,13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7,1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12},
        {7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15,13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4,3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14},
        {2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9,14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14,11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3},
        {12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11,10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6,4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13},
        {4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1,13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2,6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12},
        {13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7,1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8,2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}};
    uint8_t bits[64], keybits[64], cd[56], sub[16][48], l[32], r[32], er[48], se[32], tmp[32];
    int i, round, b;

    for (i = 0; i < 64; i++)
    {
        bits[i] = (in[(ip[i] - 1) / 8] >> (7 - ((ip[i] - 1) % 8))) & 1;
        keybits[i] = (key[(i) / 8] >> (7 - (i % 8))) & 1;
    }
    for (i = 0; i < 56; i++)
        cd[i] = keybits[pc1[i] - 1];
    for (round = 0; round < 16; round++)
    {
        uint8_t c[28], d[28];
        memcpy(c, cd, 28); memcpy(d, cd + 28, 28);
        for (i = 0; i < shifts[round]; i++)
        {
            uint8_t tc = c[0], td = d[0];
            memmove(c, c + 1, 27); c[27] = tc;
            memmove(d, d + 1, 27); d[27] = td;
        }
        memcpy(cd, c, 28); memcpy(cd + 28, d, 28);
        for (i = 0; i < 48; i++)
            sub[round][i] = cd[pc2[i] - 1];
    }
    memcpy(l, bits, 32); memcpy(r, bits + 32, 32);
    for (round = 0; round < 16; round++)
    {
        for (i = 0; i < 48; i++)
            er[i] = r[e[i] - 1] ^ sub[round][i];
        for (b = 0; b < 8; b++)
        {
            int row = (er[b * 6] << 1) | er[b * 6 + 5];
            int col = (er[b * 6 + 1] << 3) | (er[b * 6 + 2] << 2) | (er[b * 6 + 3] << 1) | er[b * 6 + 4];
            uint8_t val = sbox[b][row * 16 + col];
            se[b * 4] = (val >> 3) & 1;
            se[b * 4 + 1] = (val >> 2) & 1;
            se[b * 4 + 2] = (val >> 1) & 1;
            se[b * 4 + 3] = val & 1;
        }
        for (i = 0; i < 32; i++)
            tmp[i] = l[i] ^ se[p[i] - 1];
        memcpy(l, r, 32);
        memcpy(r, tmp, 32);
    }
    memcpy(bits, r, 32); memcpy(bits + 32, l, 32);
    memset(out, 0, 8);
    for (i = 0; i < 64; i++)
        out[i / 8] |= bits[fp[i] - 1] << (7 - (i % 8));
}

static void ntlm_response(const char *password, const uint8_t challenge[8], uint8_t out[24])
{
    uint8_t uni[64];
    uint8_t hash[21];
    uint8_t key[8];
    size_t n = 0, i;
    memset(uni, 0, sizeof(uni));
    memset(hash, 0, sizeof(hash));
    for (i = 0; password[i] && n + 2 <= sizeof(uni); i++)
    {
        uni[n++] = (uint8_t)password[i];
        uni[n++] = 0;
    }
    md4_short(uni, n, hash);
    des_key_setup(hash, key); des_encrypt(key, challenge, out);
    des_key_setup(hash + 7, key); des_encrypt(key, challenge, out + 8);
    des_key_setup(hash + 14, key); des_encrypt(key, challenge, out + 16);
}

static bool smb_negotiate(smb_conn_t *c)
{
    uint8_t pkt[128];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    const char *dialect = "NT LM 0.12";
    size_t dlen = strlen(dialect) + 1;
    uint16_t bcc;

    smb_header(c, pkt, 0x72, 0xC853);
    pkt[32] = 0;
    bcc = (uint16_t)(dlen + 1);
    wr16(pkt + 33, bcc);
    pkt[35] = 0x02;
    memcpy(pkt + 36, dialect, dlen);
    if (!smb_send_packet(c, pkt, 36 + dlen) || !smb_recv_packet(c, resp, &resp_len))
        return false;
    if (resp_len < 35 || rd32(resp + 5) != 0)
        return false;
    c->unicode = (rd16(resp + 10) & 0x8000) != 0;
    if (resp[32] >= 17)
        c->session_key = rd32(resp + 32 + 1 + 12);
    return true;
}

static bool smb_session_plain(smb_conn_t *c)
{
    uint8_t pkt[512];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    size_t off = 32;
    size_t bcc_at;
    size_t start;
    const char *user = active.user[0] ? active.user : "GUEST";
    const char *pass = active.password;

    smb_header(c, pkt, 0x73, 0xC853);
    pkt[off++] = 13;
    pkt[off++] = 0xFF; pkt[off++] = 0;
    wr16(pkt + off, 0); off += 2;
    wr16(pkt + off, 4356); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr32(pkt + off, c->session_key); off += 4;
    wr16(pkt + off, (uint16_t)(strlen(pass) + 1)); off += 2;
    wr16(pkt + off, 0); off += 2;
    wr32(pkt + off, 0); off += 4;
    wr32(pkt + off, 0x00000054); off += 4;
    bcc_at = off; off += 2;
    start = off;
    memcpy(pkt + off, pass, strlen(pass) + 1); off += strlen(pass) + 1;
    memcpy(pkt + off, user, strlen(user) + 1); off += strlen(user) + 1;
    memcpy(pkt + off, "WORKGROUP", 10); off += 10;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    wr16(pkt + bcc_at, (uint16_t)(off - start));
    if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len))
        return false;
    if (rd32(resp + 5) != 0)
        return false;
    c->uid = rd16(resp + 28);
    return c->uid != 0;
}

static bool smb_session_ntlm(smb_conn_t *c)
{
    uint8_t pkt[512];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    uint8_t type1[32];
    uint8_t type3[128];
    uint8_t challenge[8];
    uint8_t ntlm[24];
    size_t off, start, bcc_at;
    const char *user = active.user[0] ? active.user : "GUEST";
    size_t user_len = strlen(user) * 2;
    size_t t3_len;

    memset(type1, 0, sizeof(type1));
    memcpy(type1, "NTLMSSP", 8);
    wr32(type1 + 8, 1);
    wr32(type1 + 12, 0x00008207);

    smb_header(c, pkt, 0x73, 0xC853);
    off = 32;
    pkt[off++] = 12;
    pkt[off++] = 0xFF; pkt[off++] = 0;
    wr16(pkt + off, 0); off += 2;
    wr16(pkt + off, 4356); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr32(pkt + off, c->session_key); off += 4;
    wr16(pkt + off, 32); off += 2;
    wr32(pkt + off, 0); off += 4;
    wr32(pkt + off, 0x80000054); off += 4;
    bcc_at = off; off += 2;
    start = off;
    memcpy(pkt + off, type1, 32); off += 32;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    wr16(pkt + bcc_at, (uint16_t)(off - start));
    if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len))
        return false;
    c->uid = rd16(resp + 28);
    if (resp_len < 40)
        return false;

    /* Find NTLMSSP challenge in the response. */
    {
        size_t i;
        int found = 0;
        for (i = 32; i + 32 < resp_len; i++)
        {
            if (memcmp(resp + i, "NTLMSSP", 8) == 0 && rd32(resp + i + 8) == 2)
            {
                memcpy(challenge, resp + i + 24, 8);
                found = 1;
                break;
            }
        }
        if (!found)
            return false;
    }

    ntlm_response(active.password, challenge, ntlm);
    memset(type3, 0, sizeof(type3));
    memcpy(type3, "NTLMSSP", 8);
    wr32(type3 + 8, 3);
    /* LM empty, NTLM at offset 64, user after that. */
    wr16(type3 + 12, 0); wr16(type3 + 14, 0); wr32(type3 + 16, 64);
    wr16(type3 + 20, 24); wr16(type3 + 22, 24); wr32(type3 + 24, 64);
    wr16(type3 + 28, 0); wr16(type3 + 30, 0); wr32(type3 + 32, 88);
    wr16(type3 + 36, (uint16_t)user_len); wr16(type3 + 38, (uint16_t)user_len); wr32(type3 + 40, 88);
    wr16(type3 + 44, 0); wr16(type3 + 46, 0); wr32(type3 + 48, 88 + (uint32_t)user_len);
    wr16(type3 + 52, 0); wr16(type3 + 54, 0); wr32(type3 + 56, 88 + (uint32_t)user_len);
    wr32(type3 + 60, 0x00008201);
    memcpy(type3 + 64, ntlm, 24);
    for (size_t i = 0; user[i]; i++)
    {
        type3[88 + i * 2] = (uint8_t)user[i];
        type3[88 + i * 2 + 1] = 0;
    }
    t3_len = 88 + user_len;

    smb_header(c, pkt, 0x73, 0xC853);
    off = 32;
    pkt[off++] = 12;
    pkt[off++] = 0xFF; pkt[off++] = 0;
    wr16(pkt + off, 0); off += 2;
    wr16(pkt + off, 4356); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr16(pkt + off, 1); off += 2;
    wr32(pkt + off, c->session_key); off += 4;
    wr16(pkt + off, (uint16_t)t3_len); off += 2;
    wr32(pkt + off, 0); off += 4;
    wr32(pkt + off, 0x80000054); off += 4;
    bcc_at = off; off += 2;
    start = off;
    memcpy(pkt + off, type3, t3_len); off += t3_len;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    memcpy(pkt + off, "HorizonX", 9); off += 9;
    wr16(pkt + bcc_at, (uint16_t)(off - start));
    if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len))
        return false;
    if (rd32(resp + 5) != 0)
        return false;
    c->uid = rd16(resp + 28);
    return true;
}

static bool smb_tree_connect(smb_conn_t *c)
{
    uint8_t pkt[512];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    char path[160];
    size_t off = 32, start, bcc_at, plen;

    lv_snprintf(path, sizeof(path), "\\\\%s\\%s", active.server, active.share);
    smb_header(c, pkt, 0x75, 0xC853);
    pkt[off++] = 4;
    pkt[off++] = 0xFF; pkt[off++] = 0;
    wr16(pkt + off, 0); off += 2;
    wr16(pkt + off, 0); off += 2;
    wr16(pkt + off, 1); off += 2; /* password length */
    bcc_at = off; off += 2;
    start = off;
    pkt[off++] = 0; /* empty password */
    plen = put_unicode(pkt + off, path); off += plen;
    memcpy(pkt + off, "?????", 6); off += 6;
    wr16(pkt + bcc_at, (uint16_t)(off - start));
    if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len))
        return false;
    if (rd32(resp + 5) != 0)
        return false;
    c->tid = rd16(resp + 24);
    return c->tid != 0;
}

static bool smb_open(smb_conn_t **out)
{
    static smb_conn_t conn;
    memset(&conn, 0, sizeof(conn));
    conn.fd = smb_connect_tcp(active.server);
    if (conn.fd < 0)
    {
        set_status("Could not reach the SMB server.");
        return false;
    }
    if (!smb_negotiate(&conn))
    {
        smb_close(conn.fd);
        set_status("The SMB server did not accept SMB1.");
        return false;
    }
    if (!smb_session_ntlm(&conn) && !smb_session_plain(&conn))
    {
        smb_close(conn.fd);
        set_status("SMB login failed.");
        return false;
    }
    if (!smb_tree_connect(&conn))
    {
        smb_close(conn.fd);
        set_status("Could not open the SMB share.");
        return false;
    }
    *out = &conn;
    set_status("");
    return true;
}

static void smb_disconnect(smb_conn_t *c)
{
    if (c && c->fd >= 0)
        smb_close(c->fd);
    if (c)
        c->fd = -1;
}

typedef struct {
    uint16_t sid;
    bool started, done;
} smb_search_t;

/* A short or failed enumeration must never look like an empty directory. */
static int smb_list_page(smb_conn_t *c, const char *path, smb_dirent_t *out,
                         int max_out, smb_search_t *search)
{
    uint8_t pkt[512];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    char pattern[192];
    int count = 0;
    bool first = !search->started;

    if (cancelled() || strlen(path) + 4 > sizeof(pattern)) return -1;
    if (path[0])
        lv_snprintf(pattern, sizeof(pattern), "\\%s\\*", path);
    else
        strcpy(pattern, "\\*");

    {
        size_t off, bcc_at, param_start, name_len;
        uint16_t param_count;

        smb_header(c, pkt, 0x32, 0xC853);
        off = 32;
        pkt[off++] = 15;          /* WordCount */
        wr16(pkt + off, 0); off += 2; /* TotalParameterCount, filled later */
        wr16(pkt + off, 0); off += 2; /* TotalDataCount */
        wr16(pkt + off, 10); off += 2; /* MaxParameterCount */
        wr16(pkt + off, 4096); off += 2; /* MaxDataCount */
        pkt[off++] = 0;           /* MaxSetupCount */
        pkt[off++] = 0;           /* Reserved */
        wr16(pkt + off, 0); off += 2; /* Flags */
        wr32(pkt + off, 0); off += 4; /* Timeout */
        wr16(pkt + off, 0); off += 2; /* Reserved2 */
        wr16(pkt + off, 0); off += 2; /* ParameterCount */
        wr16(pkt + off, 0); off += 2; /* ParameterOffset */
        wr16(pkt + off, 0); off += 2; /* DataCount */
        wr16(pkt + off, 0); off += 2; /* DataOffset */
        pkt[off++] = 1;           /* SetupCount */
        pkt[off++] = 0;           /* Reserved3 */
        wr16(pkt + off, first ? 0x0001 : 0x0002); off += 2;
        bcc_at = off; off += 2;
        if (off & 1)
            pkt[off++] = 0;       /* pad to word boundary */
        param_start = off;
        if (first)
        {
            wr16(pkt + off, 0x0016); off += 2;
            wr16(pkt + off, max_out); off += 2;
            wr16(pkt + off, 2); off += 2; /* close at end of search */
            wr16(pkt + off, 260); off += 2;
            wr32(pkt + off, 0); off += 4;
            name_len = put_unicode(pkt + off, pattern);
            off += name_len;
        }
        else
        {
            wr16(pkt + off, search->sid); off += 2;
            wr16(pkt + off, max_out); off += 2;
            wr16(pkt + off, 260); off += 2;
            wr32(pkt + off, 0); off += 4;
            wr16(pkt + off, 10); off += 2; /* continue from last, close at end */
            name_len = put_unicode(pkt + off, "");
            off += name_len;
        }
        param_count = (uint16_t)(off - param_start);
        wr16(pkt + 33, param_count);          /* TotalParameterCount */
        wr16(pkt + 33 + 18, param_count);     /* ParameterCount */
        wr16(pkt + 33 + 20, (uint16_t)param_start);
        wr16(pkt + bcc_at, (uint16_t)(off - (bcc_at + 2)));

        if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len))
            return -1;
    }
    if (rd32(resp + 5) == 0x80000006u || rd32(resp + 5) == 0xC000000Fu)
    {
        search->done = true; /* NO_MORE_FILES or NO_SUCH_FILE */
        return 0;
    }
    if (rd32(resp + 5) != 0 || resp_len < 55 || resp[32] < 10)
        return -1;

    uint16_t pcount = rd16(resp + 39), poff = rd16(resp + 41);
    uint16_t bytes = rd16(resp + 45), off = rd16(resp + 47);
    if (!poff || pcount < (first ? 10 : 8) || poff + pcount > resp_len ||
        bytes != rd16(resp + 35) || off + bytes > resp_len || (bytes && !off))
        return -1;
    if (first) search->sid = rd16(resp + poff);
    unsigned entries = rd16(resp + poff + (first ? 2 : 0));
    search->done = rd16(resp + poff + (first ? 4 : 2)) != 0;
    search->started = true;
    if (entries > (unsigned)max_out || (!entries && !search->done)) return -1;

    const uint8_t *data = resp + off;
    for (unsigned i = 0; i < entries; ++i)
    {
        if (bytes < 94) return -1;
        uint32_t next = rd32(data), len = rd32(data + 60);
        if (!len || (len & 1) || len > (unsigned)bytes - 94 || len / 2 >= sizeof(out->name) ||
            (i + 1 < entries && (next < 94 + len || next > bytes)))
            return -1;
        unicode_to_ascii(out[count].name, sizeof(out[count].name), data + 94, len);
        if (strcmp(out[count].name, ".") && strcmp(out[count].name, ".."))
        {
            out[count].is_dir = (rd32(data + 56) & 0x10) != 0;
            if (!out[count].is_dir && rd32(data + 44) != 0) return -1;
            out[count].size = rd32(data + 40);
            ++count;
        }
        if (i + 1 < entries)
        {
            data += next;
            bytes -= next;
        }
    }
    return count;
}

static int smb_list(smb_conn_t *c, const char *path, smb_dirent_t *out, int max_out)
{
    smb_search_t search = {0};
    int count = 0;
    while (!search.done && count < max_out)
    {
        int n = smb_list_page(c, path, out + count, LV_MIN(32, max_out - count), &search);
        if (n < 0) return -1;
        count += n;
    }
    return count;
}

static bool smb_read_file(smb_conn_t *c, const char *remote, const char *local, uint32_t max_bytes)
{
    uint8_t pkt[512];
    uint8_t resp[SMB_MAX_PACKET];
    size_t resp_len = 0;
    size_t off, start, bcc_at;
    uint16_t fid;
    FILE *fp;
    uint32_t offset = 0;

    smb_header(c, pkt, 0x2D, 0xC853);
    off = 32;
    pkt[off++] = 15;
    pkt[off++] = 0xFF; pkt[off++] = 0;
    wr16(pkt + off, 0); off += 2; /* AndXOffset */
    wr16(pkt + off, 0); off += 2; /* Flags */
    wr16(pkt + off, 0x0040); off += 2; /* AccessMode: read */
    wr16(pkt + off, 0); off += 2; /* SearchAttributes */
    wr16(pkt + off, 0); off += 2; /* FileAttributes */
    wr32(pkt + off, 0); off += 4; /* CreationTime */
    wr16(pkt + off, 0x0001); off += 2; /* OpenMode: open existing */
    wr32(pkt + off, 0); off += 4; /* AllocationSize */
    wr32(pkt + off, 0); off += 4; /* Timeout */
    wr32(pkt + off, 0); off += 4; /* Reserved */
    bcc_at = off; off += 2;
    start = off;
    pkt[off++] = 0x04; /* BufferFormat */
    if (off & 1)
        pkt[off++] = 0; /* Unicode name alignment */
    off += put_unicode(pkt + off, remote);
    wr16(pkt + bcc_at, (uint16_t)(off - start));
    if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len) || rd32(resp + 5) != 0)
        return false;
    if (resp_len < 39) return false;
    fid = rd16(resp + 32 + 1 + 4);

    fp = fopen(local, "wb");
    if (fp == NULL)
        return false;

    bool ok = true;
    while (offset < max_bytes && !cancelled())
    {
        uint16_t want = 4096;
        uint16_t got;
        uint16_t data_off;
        if (max_bytes - offset < want)
            want = (uint16_t)(max_bytes - offset);
        smb_header(c, pkt, 0x2E, 0xC853);
        off = 32;
        pkt[off++] = 10;
        pkt[off++] = 0xFF; pkt[off++] = 0;
        wr16(pkt + off, 0); off += 2;
        wr16(pkt + off, fid); off += 2;
        wr32(pkt + off, offset); off += 4;
        wr16(pkt + off, want); off += 2;
        wr16(pkt + off, want); off += 2;
        wr32(pkt + off, 0); off += 4;
        wr16(pkt + off, 0); off += 2;
        wr16(pkt + off, 0); off += 2; /* ByteCount */
        if (!smb_send_packet(c, pkt, off) || !smb_recv_packet(c, resp, &resp_len) ||
            rd32(resp + 5) != 0 || resp_len < 47)
        {
            /* Metadata reads are capped and may end on a block boundary. */
            ok = !copying && resp_len >= 32 && rd32(resp + 5) == 0xC0000011u;
            break;
        }
        got = rd16(resp + 43);
        data_off = rd16(resp + 45);
        if (!got) break;
        if (got > want || data_off + got > resp_len ||
            fwrite(resp + data_off, 1, got, fp) != got)
        {
            ok = false;
            break;
        }
        offset += got;
        if (got < want && !copying) break;
    }
    if (fclose(fp) != 0 || cancelled()) ok = false;

    smb_header(c, pkt, 0x04, 0xC853);
    off = 32;
    pkt[off++] = 3;
    wr16(pkt + off, fid); off += 2;
    wr32(pkt + off, 0); off += 4;
    wr16(pkt + off, 0); off += 2;
    return smb_send_packet(c, pkt, off) && smb_recv_packet(c, resp, &resp_len) &&
           ok && (copying ? offset == max_bytes : offset > 0);
}

static bool name_is_iso(const char *name)
{
    size_t n = strlen(name);
    if (n < 4)
        return false;
    return strcasecmp(name + n - 4, ".iso") == 0 ||
           strcasecmp(name + n - 4, ".cso") == 0 ||
           strcasecmp(name + n - 4, ".cci") == 0;
}

static void ensure_dir(const char *path)
{
#ifdef NXDK
    CreateDirectoryA(path, NULL);
#else
    mkdir(path, 0755);
#endif
}

static void insert_title(const char *title, const char *title_id, const char *launch,
                         const char *developer, const char *overview)
{
    db_insert(SQL_TITLE_INSERT, SQL_TITLE_INSERT_CNT, SQL_TITLE_INSERT_FORMAT,
              title_id && title_id[0] ? title_id : "00000000",
              title,
              launch,
              "Network",
              developer && developer[0] ? developer : "No Meta-Data",
              "No Meta-Data",
              "2000-01-01",
              overview && overview[0] ? overview : "No Meta-Data",
              "0",
              "0.0");
}

static void load_cached_xml(const char *xml_path, char *title, char *developer, char *overview)
{
    FILE *fp = fopen(xml_path, "rb");
    char *buf;
    long sz;
    if (fp == NULL)
        return;
    fseek(fp, 0, SEEK_END);
    sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024)
    {
        fclose(fp);
        return;
    }
    buf = malloc((size_t)sz + 1);
    if (buf == NULL)
    {
        fclose(fp);
        return;
    }
    if (fread(buf, 1, (size_t)sz, fp) == (size_t)sz)
    {
        char *p;
        buf[sz] = '\0';
        p = strstr(buf, "<title>");
        if (p && title[0] == '\0')
        {
            p += 7;
            sscanf(p, "%63[^<]", title);
        }
        p = strstr(buf, "<developer>");
        if (p)
        {
            p += 11;
            sscanf(p, "%63[^<]", developer);
        }
        p = strstr(buf, "<overview>");
        if (p)
        {
            p += 10;
            sscanf(p, "%255[^<]", overview);
        }
    }
    free(buf);
    fclose(fp);
}

static bool scan_share(void)
{
    smb_conn_t *conn = NULL;
    smb_dirent_t ents[64];
    int n, i;
    char root[DASH_MAX_PATH];
    char preview[DASH_MAX_PATH];

    db_command_with_callback("DELETE FROM xbox_titles WHERE page = \"Network\"", NULL, NULL);
    if (active.server[0] == '\0' || active.share[0] == '\0')
    {
        set_status("Set an SMB server and share in Settings.");
        return false;
    }
    if (!smb_open(&conn))
        return false;

    cache_root(root, sizeof(root));
    ensure_dir(data_root());
    ensure_dir(root);

    /* Never replace a complete executable with a capped metadata read. */
    lv_snprintf(preview, sizeof(preview), "%s%csmb-preview.dat", data_root(), DASH_PATH_SEPARATOR);
    n = smb_list(conn, "", ents, 64);
    if (n < 0)
    {
        smb_disconnect(conn);
        set_status("Could not list folders on the SMB share.");
        return false;
    }
    for (i = 0; i < n; i++)
    {
        char folder[DASH_MAX_PATH];
        char remote[192];
        char local[DASH_MAX_PATH];
        char launch[DASH_MAX_PATH];
        char title[MAX_META_LEN];
        char title_id[MAX_META_LEN];
        char developer[MAX_META_LEN];
        char overview[256];
        smb_dirent_t files[32];
        int fn, f;
        int found = 0;

        if (!ents[i].is_dir || !dash_fs_valid_name(ents[i].name))
            continue;
        lv_snprintf(folder, sizeof(folder), "%s%c%s", root, DASH_PATH_SEPARATOR, ents[i].name);
        ensure_dir(folder);
        title[0] = title_id[0] = developer[0] = overview[0] = '\0';
        lv_snprintf(title, sizeof(title), "%s", ents[i].name);

        lv_snprintf(remote, sizeof(remote), "\\%s\\default.xbe", ents[i].name);
        lv_snprintf(local, sizeof(local), "%s%cdefault.xbe", folder, DASH_PATH_SEPARATOR);
        if (smb_read_file(conn, remote, preview, 8 * 1024 * 1024))
        {
            db_xbe_parse(preview, ents[i].name, title, title_id);
            strncpy(launch, local, sizeof(launch) - 1);
            launch[sizeof(launch) - 1] = '\0';
            found = 1;
        }
        else
        {
            fn = smb_list(conn, ents[i].name, files, 32);
            for (f = 0; f < fn; f++)
            {
                if (!files[f].is_dir && dash_fs_valid_name(files[f].name) && name_is_iso(files[f].name))
                {
                    lv_snprintf(launch, sizeof(launch), "%s%c%s", folder, DASH_PATH_SEPARATOR, files[f].name);
                    found = 2;
                    break;
                }
            }
        }
        if (!found)
            continue;

        lv_snprintf(remote, sizeof(remote), "\\%s\\default.tbn", ents[i].name);
        lv_snprintf(local, sizeof(local), "%s%cdefault.tbn", folder, DASH_PATH_SEPARATOR);
        smb_read_file(conn, remote, local, 512 * 1024);

        lv_snprintf(remote, sizeof(remote), "\\%s\\_resources\\default.xml", ents[i].name);
        lv_snprintf(local, sizeof(local), "%s%cdefault.xml", folder, DASH_PATH_SEPARATOR);
        if (!smb_read_file(conn, remote, local, 64 * 1024))
        {
            lv_snprintf(remote, sizeof(remote), "\\%s\\default.xml", ents[i].name);
            smb_read_file(conn, remote, local, 64 * 1024);
        }
        load_cached_xml(local, title, developer, overview);

        insert_title(title, title_id, launch, developer, overview);
    }

    smb_disconnect(conn);
    remove(preview);
    if (n == 0)
        set_status("The SMB share has no game folders.");
    else
        set_status("");
    return true;
}

bool dash_smb_scan(void)
{
    if (!begin_operation(false)) return false;
    bool ok = scan_share();
    end_operation();
    return ok;
}

bool dash_smb_is_cache_path(const char *path)
{
    char root[DASH_MAX_PATH];
    if (path == NULL)
        return false;
    cache_root(root, sizeof(root));
    size_t n = strlen(root);
    return !SDL_strncasecmp(path, root, n) && (path[n] == '/' || path[n] == '\\');
}

/* Keep the index outside the share's file tree. Each record contains the
 * local path and expected size. A final zero length commits the whole tree. */
static bool cache_complete(FILE *index, const char *path)
{
    char file[DASH_MAX_PATH];
    bool found = false;
    uint16_t len;
    uint32_t size;
    while (!cancelled() && fread(&len, sizeof(len), 1, index) == 1)
    {
        if (!len) return found;
        if (len >= sizeof(file) || fread(file, 1, len, index) != len ||
            fread(&size, sizeof(size), 1, index) != 1)
            return false;
        file[len] = '\0';
        if (!dash_fs_matches_size(file, size)) return false;
        if (!strcmp(path, file)) found = true;
    }
    return false;
}

static bool copy_remote_tree(smb_conn_t *conn, const char *remote_dir,
                             const char *local_dir, FILE *index, unsigned depth)
{
    if (depth > 32 || !dash_fs_mkdir(local_dir)) return false;
    /* One bounded page per level, off the thread stack. */
    smb_dirent_t *ents = malloc(32 * sizeof(*ents));
    if (!ents) return false;
    smb_search_t search = {0};
    bool ok = true;
    while (ok && !search.done)
    {
        int n = smb_list_page(conn, remote_dir + 1, ents, 32, &search);
        if (n < 0 || cancelled()) ok = false;
        for (int i = 0; ok && i < n; ++i)
        {
            char remote[192], local[DASH_MAX_PATH];
            const char *name = ents[i].name;
            if (cancelled() || !dash_fs_valid_name(name) ||
                strlen(remote_dir) + strlen(name) + 2 > sizeof(remote) ||
                strlen(local_dir) + strlen(name) + 2 > sizeof(local))
            {
                ok = false;
                break;
            }
            lv_snprintf(remote, sizeof(remote), "%s\\%s", remote_dir, name);
            /* The scanner stores a canonical lowercase executable path. */
            if (depth == 0 && !strcasecmp(name, "default.xbe")) name = "default.xbe";
            lv_snprintf(local, sizeof(local), "%s%c%s", local_dir, DASH_PATH_SEPARATOR, name);
            if (ents[i].is_dir)
                ok = copy_remote_tree(conn, remote, local, index, depth + 1);
            else
            {
                uint16_t len = (uint16_t)strlen(local);
                uint32_t size = ents[i].size;
                ok = smb_read_file(conn, remote, local, size) &&
                     dash_fs_matches_size(local, size) &&
                     fwrite(&len, sizeof(len), 1, index) == 1 &&
                     fwrite(local, 1, len, index) == len &&
                     fwrite(&size, sizeof(size), 1, index) == 1;
            }
        }
    }
    free(ents);
    return ok;
}

static bool verify_index(const char *index_path, const char *key, const char *path)
{
    char previous[3 * SMB_BUF_SIZE + 12];
    size_t bytes = strlen(key) + 1;
    FILE *index = fopen(index_path, "rb");
    if (!index) return false;
    bool ok = bytes <= sizeof(previous) && fread(previous, 1, bytes, index) == bytes &&
              !memcmp(previous, key, bytes) && cache_complete(index, path);
    fclose(index);
    return ok;
}

static bool dash_smb_prepare_launch(const char *path, char *err, size_t err_len)
{
    char root[DASH_MAX_PATH], folder[64], remote[192], local[DASH_MAX_PATH];
    char index_dir[DASH_MAX_PATH], index_path[DASH_MAX_PATH];
    char key[3 * SMB_BUF_SIZE + 12];
    smb_conn_t *conn = NULL;
    if (!dash_smb_is_cache_path(path)) return true;
    cache_root(root, sizeof(root));
    const char *rel = path + strlen(root) + 1;
    const char *slash = strpbrk(rel, "/\\");
    lv_snprintf(err, err_len, "Could not copy the network game.");
    if (!slash || (size_t)(slash - rel) >= sizeof(folder) || !dash_fs_valid_name(slash + 1))
        return false;
    memcpy(folder, rel, slash - rel);
    folder[slash - rel] = '\0';
    if (!dash_fs_valid_name(folder) || !active.server[0] || !active.share[0])
        return false;

    lv_snprintf(local, sizeof(local), "%s%c%s", root, DASH_PATH_SEPARATOR, folder);
    lv_snprintf(remote, sizeof(remote), "\\%s", folder);
    lv_snprintf(index_dir, sizeof(index_dir), "%s%csmb-index", data_root(), DASH_PATH_SEPARATOR);
    lv_snprintf(index_path, sizeof(index_path), "%s%c%s", index_dir, DASH_PATH_SEPARATOR, folder);
    lv_snprintf(key, sizeof(key), "HX1\n%s\n%s\n%s\n", active.server, active.share, active.user);
    size_t bytes = strlen(key) + 1;
    if (verify_index(index_path, key, path)) return true;
    if (cancelled() || !dash_fs_mkdir(root) || !dash_fs_mkdir(index_dir)) return false;
    if (!smb_open(&conn))
    {
        lv_snprintf(err, err_len, "%s", smb_status);
        return false;
    }
    FILE *index = fopen(index_path, "wb");
    uint16_t end = 0;
    bool ok = index && fwrite(key, 1, bytes, index) == bytes &&
              copy_remote_tree(conn, remote, local, index, 0) && !cancelled() &&
              fwrite(&end, sizeof(end), 1, index) == 1;
    if (index && fclose(index)) ok = false;
    smb_disconnect(conn);
    if (ok) ok = verify_index(index_path, key, path);
    if (!ok) remove(index_path);
    return ok;
}

static struct {
    char path[DASH_MAX_PATH], error[128];
    int db_id;
    dash_smb_ready_t ready;
    SDL_Thread *thread;
    SDL_atomic_t done;
    bool ok;
    lv_obj_t *label;
    lv_timer_t *timer;
} smb_job;

static int prepare_thread(void *unused)
{
    (void)unused;
    if (begin_operation(true))
    {
        smb_job.ok = dash_smb_prepare_launch(smb_job.path, smb_job.error, sizeof(smb_job.error));
        end_operation();
    }
    SDL_AtomicSet(&smb_job.done, 1);
    return 0;
}

static void copy_closed(lv_event_t *event)
{
    (void)event;
    smb_job.label = NULL;
    SDL_AtomicSet(&copy_cancelled, 1);
}

static void copy_tick(lv_timer_t *timer)
{
    if (!SDL_AtomicGet(&smb_job.done)) return;
    SDL_WaitThread(smb_job.thread, NULL);
    smb_job.thread = NULL;
    lv_timer_del(timer);
    smb_job.timer = NULL;
    if (!smb_job.label) return; /* The user backed out while copying. */
    if (!smb_job.ok)
    {
        lv_label_set_text(smb_job.label, smb_job.error);
        return;
    }

    /* File parsing, BIOS checks, dialogs and history belong to the UI thread. */
    int key = LV_KEY_ESC;
    lv_event_send(lv_obj_get_parent(smb_job.label), LV_EVENT_KEY, &key);
    if (dash_launcher_is_launchable(smb_job.path))
        smb_job.ready(smb_job.path, smb_job.db_id);
    else if (!dash_focus_in_menu())
        lv_label_set_text(lv_label_create(container_open()), "The network game is not launchable.");
}

void dash_smb_launch(const char *path, int db_id, dash_smb_ready_t ready)
{
    if (smb_job.thread || smb_job.label || !ready || !dash_smb_is_cache_path(path) ||
        strlen(path) >= sizeof(smb_job.path))
        return;

    strcpy(smb_job.path, path);
    strcpy(smb_job.error, "Could not start the network copy.");
    smb_job.ready = ready;
    smb_job.db_id = db_id;
    smb_job.ok = false;
    SDL_AtomicSet(&copy_cancelled, 0);
    SDL_AtomicSet(&smb_job.done, 0);

    lv_obj_t *window = container_open();
    smb_job.label = lv_label_create(window);
    lv_obj_set_width(smb_job.label, 480);
    lv_label_set_long_mode(smb_job.label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(smb_job.label, "Preparing network game...  Back to cancel.");
    lv_obj_add_event_cb(window, copy_closed, LV_EVENT_DELETE, NULL);
    smb_job.timer = lv_timer_create(copy_tick, 50, NULL);
    if (smb_job.timer)
        smb_job.thread = SDL_CreateThreadWithStackSize(prepare_thread, "smb_copy", 128 * 1024, NULL);
    if (!smb_job.thread)
    {
        if (smb_job.timer) lv_timer_del(smb_job.timer);
        smb_job.timer = NULL;
        lv_label_set_text(smb_job.label, smb_job.error);
    }
}

void dash_smb_shutdown(void)
{
    SDL_AtomicSet(&copy_cancelled, 1);
    if (smb_job.timer) lv_timer_del(smb_job.timer);
    smb_job.timer = NULL;
    if (smb_job.thread) SDL_WaitThread(smb_job.thread, NULL);
    smb_job.thread = NULL;
    if (smb_lock) SDL_DestroyMutex(smb_lock);
    smb_lock = NULL;
}
