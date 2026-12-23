// SPDX-License-Identifier: MIT
// Minimal HTTPS client used by Check for Updates.
// TLS is BearSSL. Certificate checks use the roots in dash_update_roots.h.

#include "dash_https.h"
#include "dash_update_roots.h"

#include <bearssl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <ctype.h>

#ifdef NXDK
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <lwip/inet.h>
#define https_close lwip_close
#define https_recv lwip_recv
#define https_send lwip_send
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define https_close close
#define https_recv recv
#define https_send send
#endif

#define HTTPS_TIMEOUT_SEC 30
#define HTTPS_MAX_REDIRECTS 6
#define HTTPS_HEADER_MAX 8192
#define HTTPS_URL_MAX 4096
#define HTTPS_IOBUF_LEN BR_SSL_BUFSIZE_BIDI

typedef struct {
    int fd;
} sock_ctx_t;

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} blob_t;

typedef struct {
    unsigned char *dn;
    size_t dn_len;
    unsigned char *key;
    size_t key_len;
    br_x509_trust_anchor ta;
} loaded_ta_t;

static loaded_ta_t loaded_tas[8];
static size_t loaded_ta_count;
static int roots_ready;

static void set_err(char *err, size_t err_len, const char *msg)
{
    if (err == NULL || err_len == 0)
        return;
    strncpy(err, msg, err_len - 1);
    err[err_len - 1] = '\0';
}

static int wait_fd(int fd, int writing)
{
    fd_set set;
    struct timeval tv;
    int rc;

    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv.tv_sec = HTTPS_TIMEOUT_SEC;
    tv.tv_usec = 0;
    if (writing)
        rc = select(fd + 1, NULL, &set, NULL, &tv);
    else
        rc = select(fd + 1, &set, NULL, NULL, &tv);
    if (rc <= 0)
        return -1;
    return 0;
}

static int sock_read(void *ctx, unsigned char *buf, size_t len)
{
    sock_ctx_t *sc = ctx;
    for (;;)
    {
        int n;
        if (wait_fd(sc->fd, 0) != 0)
            return -1;
        n = (int)https_recv(sc->fd, buf, len, 0);
        if (n > 0)
            return n;
        if (n == 0)
            return -1;
#ifdef NXDK
        if (errno == EINTR || errno == EWOULDBLOCK || errno == EAGAIN)
            continue;
#else
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            continue;
#endif
        return -1;
    }
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len)
{
    sock_ctx_t *sc = ctx;
    for (;;)
    {
        int n;
        if (wait_fd(sc->fd, 1) != 0)
            return -1;
        n = (int)https_send(sc->fd, buf, len, 0);
        if (n > 0)
            return n;
        if (n == 0)
            return -1;
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            continue;
        return -1;
    }
}

static void dn_append(void *ctx, const void *buf, size_t len)
{
    blob_t *dn = ctx;
    unsigned char *grown;
    if (dn->len + len > dn->cap)
    {
        size_t cap = dn->cap ? dn->cap * 2 : 128;
        while (cap < dn->len + len)
            cap *= 2;
        grown = realloc(dn->data, cap);
        if (grown == NULL)
            return;
        dn->data = grown;
        dn->cap = cap;
    }
    memcpy(dn->data + dn->len, buf, len);
    dn->len += len;
}

static void pem_append(void *ctx, const void *buf, size_t len)
{
    dn_append(ctx, buf, len);
}

static int decode_pem_cert(const char *pem, blob_t *der)
{
    br_pem_decoder_context pc;
    const unsigned char *p = (const unsigned char *)pem;
    size_t left = strlen(pem);
    int in_cert = 0;

    memset(der, 0, sizeof(*der));
    br_pem_decoder_init(&pc);
    while (left > 0)
    {
        size_t n = br_pem_decoder_push(&pc, p, left);
        int ev;
        p += n;
        left -= n;
        ev = br_pem_decoder_event(&pc);
        if (ev == BR_PEM_BEGIN_OBJ)
        {
            const char *name = br_pem_decoder_name(&pc);
            in_cert = (name != NULL && strcmp(name, "CERTIFICATE") == 0);
            if (in_cert)
                br_pem_decoder_setdest(&pc, pem_append, der);
        }
        else if (ev == BR_PEM_END_OBJ)
        {
            if (in_cert && der->len > 0)
                return 1;
            in_cert = 0;
        }
        else if (ev == BR_PEM_ERROR)
        {
            return 0;
        }
        if (n == 0 && ev == 0)
            break;
    }
    return der->len > 0;
}

static int load_one_root(const char *pem)
{
    blob_t der;
    blob_t dn;
    br_x509_decoder_context dc;
    br_x509_pkey *pkey;
    loaded_ta_t *slot;
    unsigned char *key_copy = NULL;
    size_t key_len = 0;

    if (loaded_ta_count >= sizeof(loaded_tas) / sizeof(loaded_tas[0]))
        return 0;
    if (!decode_pem_cert(pem, &der))
    {
        free(der.data);
        return 0;
    }

    memset(&dn, 0, sizeof(dn));
    br_x509_decoder_init(&dc, dn_append, &dn);
    br_x509_decoder_push(&dc, der.data, der.len);
    free(der.data);
    pkey = br_x509_decoder_get_pkey(&dc);
    if (pkey == NULL || dn.data == NULL || dn.len == 0)
    {
        free(dn.data);
        return 0;
    }

    slot = &loaded_tas[loaded_ta_count];
    memset(slot, 0, sizeof(*slot));
    slot->dn = dn.data;
    slot->dn_len = dn.len;
    slot->ta.dn.data = slot->dn;
    slot->ta.dn.len = slot->dn_len;
    slot->ta.flags = BR_X509_TA_CA;
    slot->ta.pkey.key_type = pkey->key_type;

    if (pkey->key_type == BR_KEYTYPE_RSA)
    {
        key_len = pkey->key.rsa.nlen + pkey->key.rsa.elen;
        key_copy = malloc(key_len);
        if (key_copy == NULL)
        {
            free(dn.data);
            return 0;
        }
        memcpy(key_copy, pkey->key.rsa.n, pkey->key.rsa.nlen);
        memcpy(key_copy + pkey->key.rsa.nlen, pkey->key.rsa.e, pkey->key.rsa.elen);
        slot->ta.pkey.key.rsa.n = key_copy;
        slot->ta.pkey.key.rsa.nlen = pkey->key.rsa.nlen;
        slot->ta.pkey.key.rsa.e = key_copy + pkey->key.rsa.nlen;
        slot->ta.pkey.key.rsa.elen = pkey->key.rsa.elen;
    }
    else if (pkey->key_type == BR_KEYTYPE_EC)
    {
        key_len = pkey->key.ec.qlen;
        key_copy = malloc(key_len);
        if (key_copy == NULL)
        {
            free(dn.data);
            return 0;
        }
        memcpy(key_copy, pkey->key.ec.q, key_len);
        slot->ta.pkey.key.ec.curve = pkey->key.ec.curve;
        slot->ta.pkey.key.ec.q = key_copy;
        slot->ta.pkey.key.ec.qlen = key_len;
    }
    else
    {
        free(dn.data);
        return 0;
    }

    slot->key = key_copy;
    slot->key_len = key_len;
    loaded_ta_count++;
    return 1;
}

static int ensure_roots(char *err, size_t err_len)
{
    size_t i;
    if (roots_ready)
        return loaded_ta_count > 0;
    for (i = 0; i < DASH_UPDATE_ROOT_COUNT; i++)
        load_one_root(dash_update_root_pems[i]);
    roots_ready = 1;
    if (loaded_ta_count == 0)
    {
        set_err(err, err_len, "Update trust roots failed to load");
        return 0;
    }
    return 1;
}

static int parse_https_url(const char *url, char *host, size_t host_len,
                           char *path, size_t path_len, int *port)
{
    const char *p;
    const char *slash;
    const char *colon;
    size_t hlen;

    if (strpbrk(url, " \r\n\t") || strncmp(url, "https://", 8) != 0)
        return 0;
    p = url + 8;
    slash = strchr(p, '/');
    colon = strchr(p, ':');
    *port = 443;
    if (colon && (slash == NULL || colon < slash))
    {
        hlen = (size_t)(colon - p);
        *port = atoi(colon + 1);
    }
    else if (slash)
    {
        hlen = (size_t)(slash - p);
    }
    else
    {
        hlen = strlen(p);
    }
    if (hlen == 0 || hlen >= host_len)
        return 0;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    if (slash)
    {
        if (strlen(slash) >= path_len)
            return 0;
        strcpy(path, slash);
    }
    else
    {
        strcpy(path, "/");
    }
    return *port > 0;
}

static int resolve_connect(const char *host, int port, char *err, size_t err_len)
{
    struct hostent *he;
    struct sockaddr_in addr;
    int fd;
    int rc;

    he = gethostbyname(host);
    if (he == NULL || he->h_addr_list == NULL || he->h_addr_list[0] == NULL)
    {
        set_err(err, err_len, "Could not resolve the update server");
        return -1;
    }

    fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        set_err(err, err_len, "Could not open a network socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));

    rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0)
    {
        https_close(fd);
        set_err(err, err_len, "Could not connect to the update server");
        return -1;
    }
    return fd;
}

static void set_x509_time(br_x509_minimal_context *xc)
{
    time_t now = time(NULL);
    uint32_t days;
    uint32_t secs;
    if (now < 0)
        now = 0;
    days = (uint32_t)(now / 86400) + 719528;
    secs = (uint32_t)(now % 86400);
    br_x509_minimal_set_time(xc, days, secs);
}

typedef struct {
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_sslio_context ioc;
    sock_ctx_t sock;
    unsigned char *iobuf;
    br_x509_trust_anchor *tas;
} tls_session_t;

static int tls_open(tls_session_t *tls, int fd, const char *host, char *err, size_t err_len)
{
    size_t i;
    int engine_err;

    memset(tls, 0, sizeof(*tls));
    tls->iobuf = malloc(HTTPS_IOBUF_LEN);
    tls->tas = malloc(loaded_ta_count * sizeof(br_x509_trust_anchor));
    if (tls->iobuf == NULL || tls->tas == NULL)
    {
        free(tls->iobuf);
        free(tls->tas);
        set_err(err, err_len, "Not enough memory for the update check");
        return 0;
    }
    for (i = 0; i < loaded_ta_count; i++)
        tls->tas[i] = loaded_tas[i].ta;

    br_ssl_client_init_full(&tls->sc, &tls->xc, tls->tas, loaded_ta_count);
    set_x509_time(&tls->xc);
    br_ssl_engine_set_buffer(&tls->sc.eng, tls->iobuf, HTTPS_IOBUF_LEN, 1);
    if (br_ssl_client_reset(&tls->sc, host, 0) == 0)
    {
        set_err(err, err_len, "Could not start the secure update connection");
        free(tls->iobuf);
        free(tls->tas);
        return 0;
    }
    tls->sock.fd = fd;
    br_sslio_init(&tls->ioc, &tls->sc.eng, sock_read, &tls->sock, sock_write, &tls->sock);
    if (br_sslio_flush(&tls->ioc) != 0)
    {
        engine_err = br_ssl_engine_last_error(&tls->sc.eng);
        if (engine_err == BR_ERR_X509_TIME_UNKNOWN || engine_err == BR_ERR_X509_EXPIRED ||
            engine_err == BR_ERR_X509_NOT_TRUSTED || engine_err == BR_ERR_X509_BAD_SERVER_NAME)
            set_err(err, err_len, "The update server certificate was rejected");
        else
            set_err(err, err_len, "Secure connection to the update server failed");
        free(tls->iobuf);
        free(tls->tas);
        return 0;
    }
    return 1;
}

static void tls_close(tls_session_t *tls)
{
    /* Closing the socket is enough. br_sslio_close can spin if the peer
     * leaves the TLS session open after a Connection: close response. */
    if (tls->iobuf)
    {
        free(tls->iobuf);
        tls->iobuf = NULL;
    }
    free(tls->tas);
    tls->tas = NULL;
}

static int tls_write_all(tls_session_t *tls, const char *data, size_t len)
{
    if (br_sslio_write_all(&tls->ioc, data, len) != 0)
        return 0;
    return br_sslio_flush(&tls->ioc) == 0;
}

static int tls_read_byte(tls_session_t *tls, unsigned char *out)
{
    int n = br_sslio_read(&tls->ioc, out, 1);
    return n == 1;
}

/* Read a CRLF line. Returns length, or -1 on failure. */
static int tls_read_line(tls_session_t *tls, char *buf, size_t buf_len)
{
    size_t n = 0;
    while (n + 1 < buf_len)
    {
        unsigned char c;
        if (!tls_read_byte(tls, &c))
            return -1;
        if (c == '\n')
        {
            if (n > 0 && buf[n - 1] == '\r')
                n--;
            buf[n] = '\0';
            return (int)n;
        }
        buf[n++] = (char)c;
    }
    return -1;
}

static int field_eq(const char *line, const char *name, char terminator)
{
    size_t n = strlen(name);
    size_t i;
    for (i = 0; i < n; i++)
    {
        char a = line[i];
        char b = name[i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return 0;
    }
    return line[n] == terminator;
}

static const char *header_value(const char *line)
{
    const char *p = strchr(line, ':');
    if (p == NULL)
        return "";
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

typedef struct {
    FILE *fp;
    char *mem;
    size_t mem_len;
    size_t mem_cap;
    size_t max_bytes;
    size_t got;
    size_t total;
    dash_https_progress_cb progress;
    void *progress_user;
} body_sink_t;

static int sink_write(body_sink_t *sink, const unsigned char *data, size_t len)
{
    if (len > sink->max_bytes - sink->got)
        return 0;
    if (sink->fp)
    {
        if (fwrite(data, 1, len, sink->fp) != len)
            return 0;
    }
    else
    {
        if (sink->mem_len + len + 1 > sink->mem_cap)
        {
            size_t cap = sink->mem_cap ? sink->mem_cap * 2 : 4096;
            char *grown;
            while (cap < sink->mem_len + len + 1)
                cap *= 2;
            if (cap > sink->max_bytes + 1)
                cap = sink->max_bytes + 1;
            grown = realloc(sink->mem, cap);
            if (grown == NULL)
                return 0;
            sink->mem = grown;
            sink->mem_cap = cap;
        }
        memcpy(sink->mem + sink->mem_len, data, len);
        sink->mem_len += len;
        sink->mem[sink->mem_len] = '\0';
    }
    sink->got += len;
    if (sink->progress)
        sink->progress(sink->got, sink->total, sink->progress_user);
    return 1;
}

static int read_exact(tls_session_t *tls, body_sink_t *sink, size_t len)
{
    unsigned char buf[1024];
    while (len > 0)
    {
        size_t chunk = len > sizeof(buf) ? sizeof(buf) : len;
        int n = br_sslio_read(&tls->ioc, buf, chunk);
        if (n <= 0)
            return 0;
        if (!sink_write(sink, buf, (size_t)n))
            return 0;
        len -= (size_t)n;
    }
    return 1;
}

static int read_chunked(tls_session_t *tls, body_sink_t *sink)
{
    char line[64];
    for (;;)
    {
        unsigned long chunk;
        char *end = NULL;
        if (tls_read_line(tls, line, sizeof(line)) < 0)
            return 0;
        if (!isxdigit((unsigned char)line[0])) return 0;
        errno = 0;
        chunk = strtoul(line, &end, 16);
        if (errno || (*end && *end != ';') || chunk > sink->max_bytes - sink->got)
            return 0;
        if (!chunk)
        {
            int n;
            do { n = tls_read_line(tls, line, sizeof(line)); } while (n > 0);
            return n == 0;
        }
        if (!read_exact(tls, sink, (size_t)chunk) || tls_read_line(tls, line, sizeof(line)) != 0)
            return 0;
    }
}

/* A closed connection cannot prove the asset was complete. Accept only
 * a single, explicit framing mechanism and require its terminator. */
static int read_body(tls_session_t *tls, body_sink_t *sink, long content_length, int chunked)
{
    if (chunked) return content_length < 0 && read_chunked(tls, sink);
    if (content_length < 0 || (size_t)content_length > sink->max_bytes) return 0;
    sink->total = (size_t)content_length;
    return read_exact(tls, sink, sink->total);
}

static int clock_ready(char *err, size_t err_len)
{
    time_t now = time(NULL);
    /* 2024-01-01. TLS certificate dates cannot be checked before the clock is set. */
    if (now < 1704067200)
    {
        set_err(err, err_len, "Console clock is not set");
        return 0;
    }
    return 1;
}

static int do_request(const char *url, body_sink_t *sink, int *status_out,
                      char *redirect, size_t redirect_len, char *err, size_t err_len)
{
    char host[256];
    char path[HTTPS_URL_MAX];
    char req[HTTPS_URL_MAX + 512];
    char line[HTTPS_HEADER_MAX];
    int port = 443;
    int fd;
    int status = 0;
    long content_length = -1;
    int chunked = 0;
    tls_session_t tls;
    int ok = 0;

    redirect[0] = '\0';
    if (!parse_https_url(url, host, sizeof(host), path, sizeof(path), &port))
    {
        set_err(err, err_len, "Update URL is not HTTPS");
        return 0;
    }

    fd = resolve_connect(host, port, err, err_len);
    if (fd < 0)
        return 0;

    if (!tls_open(&tls, fd, host, err, err_len))
    {
        https_close(fd);
        return 0;
    }

    snprintf(req, sizeof(req),
             "GET %s HTTP/1.1\r\n"
             "Host: %s\r\n"
             "User-Agent: HorizonX\r\n"
             "Accept: */*\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host);
    if (!tls_write_all(&tls, req, strlen(req)))
    {
        set_err(err, err_len, "Could not send the update request");
        goto done;
    }

    if (tls_read_line(&tls, line, sizeof(line)) < 0)
    {
        set_err(err, err_len, "Update server closed the connection");
        goto done;
    }
    if (sscanf(line, "HTTP/%*s %d", &status) != 1)
    {
        set_err(err, err_len, "Update server returned a bad response");
        goto done;
    }

    for (;;)
    {
        int n = tls_read_line(&tls, line, sizeof(line));
        if (n < 0)
        {
            set_err(err, err_len, "Update response headers were incomplete");
            goto done;
        }
        if (n == 0)
            break;
        const char *value = header_value(line);
        if (field_eq(line, "Content-Length", ':'))
        {
            char *end;
            if (content_length >= 0 || !isdigit((unsigned char)*value)) goto bad_header;
            errno = 0;
            content_length = strtol(value, &end, 10);
            if (errno || *end || content_length < 0) goto bad_header;
        }
        else if (field_eq(line, "Transfer-Encoding", ':'))
        {
            if (chunked || !field_eq(value, "chunked", '\0')) goto bad_header;
            chunked = 1;
        }
        else if (field_eq(line, "Location", ':'))
        {
            if (strlen(value) >= redirect_len) goto bad_header;
            strcpy(redirect, value);
        }
    }

    *status_out = status;
    if (status >= 300 && status < 400 && redirect[0])
    {
        ok = 1;
        goto done;
    }

    ok = read_body(&tls, sink, content_length, chunked);
    if (!ok)
        set_err(err, err_len, "Incomplete or invalid update response");
    goto done;

bad_header:
    set_err(err, err_len, "Invalid update response header");
done:
    tls_close(&tls);
    https_close(fd);
    return ok;
}

static int resolve_redirect(const char *current, const char *location, char *out, size_t out_len)
{
    char host[256];
    char path[HTTPS_URL_MAX];
    int port = 443;

    if (strncmp(location, "https://", 8) == 0)
    {
        if (strlen(location) >= out_len)
            return 0;
        strcpy(out, location);
        return 1;
    }
    if (location[0] != '/')
        return 0;
    if (!parse_https_url(current, host, sizeof(host), path, sizeof(path), &port))
        return 0;
    int n = port == 443 ? snprintf(out, out_len, "https://%s%s", host, location)
                        : snprintf(out, out_len, "https://%s:%d%s", host, port, location);
    return n > 0 && (size_t)n < out_len;
}

static bool https_get(const char *url, body_sink_t *sink, int *status,
                      char *err, size_t err_len)
{
    char current[HTTPS_URL_MAX];
    char next[HTTPS_URL_MAX];
    char redirect[HTTPS_URL_MAX];
    int hop;

    if (!clock_ready(err, err_len) || !ensure_roots(err, err_len))
        return false;
    if (strlen(url) >= sizeof(current))
    {
        set_err(err, err_len, "Update URL is too long");
        return false;
    }
    strcpy(current, url);

    for (hop = 0; hop < HTTPS_MAX_REDIRECTS; hop++)
    {
        int code = 0;
        sink->got = 0;
        sink->mem_len = 0;
        if (sink->mem)
            sink->mem[0] = '\0';
        if (sink->fp)
        {
            if (fseek(sink->fp, 0, SEEK_SET) != 0)
            {
                set_err(err, err_len, "Could not write the update file");
                return false;
            }
        }
        if (!do_request(current, sink, &code, redirect, sizeof(redirect), err, err_len))
            return false;
        *status = code;
        if (code >= 300 && code < 400 && redirect[0])
        {
            if (!resolve_redirect(current, redirect, next, sizeof(next)))
            {
                set_err(err, err_len, "Update redirect was not HTTPS");
                return false;
            }
            strcpy(current, next);
            continue;
        }
        return true;
    }
    set_err(err, err_len, "Too many update redirects");
    return false;
}

bool dash_https_get_mem(const char *url, size_t max_bytes, dash_https_response_t *out,
                        char *err, size_t err_len)
{
    body_sink_t sink;
    int status = 0;

    memset(out, 0, sizeof(*out));
    memset(&sink, 0, sizeof(sink));
    sink.max_bytes = max_bytes;
    if (!https_get(url, &sink, &status, err, err_len))
    {
        free(sink.mem);
        return false;
    }
    out->status = status;
    out->body = sink.mem ? sink.mem : calloc(1, 1);
    out->body_len = sink.mem_len;
    return out->body != NULL;
}

bool dash_https_get_file(const char *url, const char *path, size_t max_bytes, size_t *written,
                         dash_https_progress_cb progress, void *progress_user,
                         char *err, size_t err_len)
{
    body_sink_t sink;
    int status = 0;
    FILE *fp;

    if (written)
        *written = 0;
    fp = fopen(path, "wb");
    if (fp == NULL)
    {
        set_err(err, err_len, "Could not create the update file");
        return false;
    }
    memset(&sink, 0, sizeof(sink));
    sink.fp = fp;
    sink.max_bytes = max_bytes;
    sink.progress = progress;
    sink.progress_user = progress_user;
    if (!https_get(url, &sink, &status, err, err_len))
    {
        fclose(fp);
        remove(path);
        return false;
    }
    int flushed = fflush(fp);
    if (fclose(fp) != 0 || flushed != 0)
    {
        remove(path);
        set_err(err, err_len, "Could not finish writing the update file");
        return false;
    }
    if (status != 200)
    {
        remove(path);
        set_err(err, err_len, "Update download was rejected");
        return false;
    }
    if (written)
        *written = sink.got;
    return true;
}

void dash_https_response_free(dash_https_response_t *resp)
{
    if (resp == NULL)
        return;
    free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
    resp->status = 0;
}
