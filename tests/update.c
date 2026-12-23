// SPDX-License-Identifier: MIT
// Exercise the updater's private operations without contacting a server or
// touching the running program. run-linux.py supplies an isolated directory.
#include "../src/dash_update.c"
#include "../src/dash_https.c"
#include <unistd.h>

#define ASSET "https://github.com/horizonends/HorizonX/releases/download/v9/SodiumX-v9.xbe"
#define SHA "f8c6fde1fb45a476f936702c7c65e8693196ead5c049a6413e522d122318949a"
static const char *response;
static bool fail_install, fail_rollback;

int br_sslio_read(br_sslio_context *ctx, void *out, size_t size)
{
    (void)ctx;
    size_t n = strlen(response);
    if (!n) return -1;
    if (n > size) n = size;
    memcpy(out, response, n);
    response += n;
    return (int)n;
}

bool __wrap_dash_fs_running_path(char *path, size_t len)
{
    assert(len > strlen("default.xbe"));
    strcpy(path, "default.xbe");
    return true;
}

int __real_MoveFileA(const char *, const char *);
int __wrap_MoveFileA(const char *src, const char *dst)
{
    if (fail_install && strstr(src, ".update")) return 0;
    if (fail_rollback && strstr(src, ".bak")) return 0;
    return __real_MoveFileA(src, dst);
}

static void create(const char *path, size_t size)
{
    unsigned char data[8192] = "XBEH";
    FILE *fp = fopen(path, "wb");
    assert(fp && size <= sizeof(data) && fwrite(data, 1, size, fp) == size && !fclose(fp));
}

static void check_size(const char *path, long size)
{
    FILE *fp = fopen(path, "rb");
    assert(fp && !fseek(fp, 0, SEEK_END) && ftell(fp) == size && !fclose(fp));
}

static void check_response(const char *body, long len, int chunked, bool expected)
{
    body_sink_t sink = { .max_bytes = 8192 };
    tls_session_t tls = {0};
    response = body;
    assert(!!read_body(&tls, &sink, len, chunked) == expected);
    free(sink.mem);
}

int main(void)
{
    check_response("XBEH", -1, 0, false);
    check_response("XBEH", 5, 0, false);
    check_response("XBEH", 4, 0, true);
    check_response("4\r\nXBEH\r\n0\r\n", -1, 1, false);
    check_response("4\r\nXBEH\r\n0\r\n\r\n", -1, 1, true);
    check_response("4\r\nXBEH\r\n0\r\n\r\n", 4, 1, false);
    assert(sqlite3_initialize() == SQLITE_OK);
    release_t release;
    assert(!parse_release("{", &release));
    assert(parse_release("{\"tag_name\":\"v9\",\"assets\":[]}", &release) && !release.size);
    assert(parse_release("{\"name\":null,\"tag_name\":\"v9\",\"assets\":["
        "{\"name\":\"SodiumX-v9.iso\",\"size\":12345},"
        "{\"name\":\"SodiumX-v9.xbe\",\"uploader\":{\"name\":\"Alice\",\"size\":0},"
        "\"browser_download_url\":\"" ASSET "\",\"size\":8192,\"digest\":\"sha256:" SHA "\"},"
        "{\"name\":\"HorizonX.xbe\",\"size\":65536}]}", &release));
    assert(!strcmp(release.url, ASSET) && release.size == 8192 && !strcmp(release.sha256, SHA));

    create("default.xbe", 512);
    create("default.xbe.bak", 256);
    update_paths_t paths;
    char err[512];
    assert(update_paths(&paths) && !strcmp(paths.backup, "default.xbe.bak.1"));
    create(paths.staging, 4096);
    assert(!replace_running_dashboard(&paths, &release, 4096, err, sizeof(err)));
    assert(!replace_running_dashboard(&paths, &release, 8192, err, sizeof(err)));
    check_size(paths.running, 512);
    check_size("default.xbe.bak", 256);
    create(paths.staging, 8192);
    release.sha256[0] = 'z';
    assert(!replace_running_dashboard(&paths, &release, 8192, err, sizeof(err)));
    strcpy(release.sha256, SHA);
    fail_install = true;
    assert(!replace_running_dashboard(&paths, &release, 8192, err, sizeof(err)));
    assert(strstr(err, "restored") && !dash_fs_exists(paths.backup));
    check_size(paths.running, 512);
    fail_rollback = true;
    assert(!replace_running_dashboard(&paths, &release, 8192, err, sizeof(err)));
    assert(strstr(err, paths.backup) && !dash_fs_exists(paths.running));
    check_size(paths.backup, 512);
    fail_install = fail_rollback = false;
    assert(MoveFileA(paths.backup, paths.running));
    assert(replace_running_dashboard(&paths, &release, 8192, err, sizeof(err)));
    check_size(paths.running, 8192);
    check_size(paths.backup, 512);
    check_size("default.xbe.bak", 256);
    puts("Update framing, verification, replacement and rollback checks passed");
    return 0;
}
