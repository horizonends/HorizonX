// SPDX-License-Identifier: MIT
// Exercise SMB transfer and cache handling with fragmented, scripted replies.
#define NANOPRINTF_IMPLEMENTATION
#include "../src/dash_smb.c"

static uint8_t replies[4096];
static size_t pos, total;

ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags)
{
    assert(!flags && (fd == 1 || fd == 2));
    if (fd == 2)
    {
        assert(total + len <= sizeof(replies));
        memcpy(replies + total, buf, len);
        total += len;
    }
    return len;
}

ssize_t __wrap_recv(int fd, void *buf, size_t len, int flags)
{
    assert(fd == 1 && !flags && pos < total);
    if (len > 7) len = 7;
    assert(pos + len <= total);
    memcpy(buf, replies + pos, len);
    pos += len;
    return len;
}

static void send_reply(int peer, uint8_t *data, size_t size)
{
    smb_conn_t sender = {.fd = peer};
    assert(smb_send_packet(&sender, data, size));
}

static void listing(int peer, bool first, bool last, const char *name)
{
    uint8_t data[320] = {0};
    size_t len = strlen(name);
    data[32] = 10;
    wr16(data + 35, 94 + 2 * len);
    wr16(data + 39, first ? 10 : 8);
    wr16(data + 41, 56);
    wr16(data + 45, 94 + 2 * len);
    wr16(data + 47, 68);
    wr16(data + 56, 7);
    wr16(data + (first ? 58 : 56), 1);
    wr16(data + (first ? 60 : 58), last);
    wr32(data + 68 + 40, 3);
    wr32(data + 68 + 60, 2 * len);
    put_unicode(data + 68 + 94, name);
    send_reply(peer, data, 68 + 94 + 2 * len);
}

static void file_data(int peer, bool short_read)
{
    uint8_t reply[80] = {0};
    wr16(reply + 37, 1);
    send_reply(peer, reply, 64); /* open */
    wr16(reply + 43, short_read ? 2 : 3);
    wr16(reply + 45, 64);
    memcpy(reply + 64, "abc", 3);
    send_reply(peer, reply, 67);
    if (short_read)
    {
        wr16(reply + 43, 0);
        send_reply(peer, reply, 64); /* early EOF */
    }
    send_reply(peer, reply, 32); /* close */
}

int main(void)
{
    int peer = 2;
    smb_conn_t conn = {.fd = 1};
    copying = true;
    assert(dash_smb_is_cache_path("./smb/Game/default.xbe"));
    assert(!dash_smb_is_cache_path("./smb-backup/Game/default.xbe"));
    assert(!dash_smb_is_cache_path(NULL));

    FILE *index = tmpfile();
    assert(index);
    listing(peer, true, false, "default.xbe");
    file_data(peer, false);
    listing(peer, false, true, "level.dat");
    file_data(peer, true);
    assert(!copy_remote_tree(&conn, "\\Game", "Game", index, 0));
    assert(dash_fs_matches_size("Game/default.xbe", 3));
    rewind(index);
    assert(!cache_complete(index, "Game/default.xbe"));
    assert(!fclose(index));

    index = tmpfile();
    assert(index);
    listing(peer, true, false, "default.xbe");
    file_data(peer, false);
    listing(peer, false, true, "level.dat");
    file_data(peer, false);
    assert(copy_remote_tree(&conn, "\\Game", "Game", index, 0));
    uint16_t end = 0;
    assert(fwrite(&end, sizeof(end), 1, index) == 1);
    rewind(index);
    assert(cache_complete(index, "Game/default.xbe"));
    rewind(index);
    assert(!cache_complete(index, "Game/missing.iso"));
    assert(!unlink("Game/level.dat"));
    rewind(index);
    assert(!cache_complete(index, "Game/default.xbe"));
    assert(!fclose(index));

    index = tmpfile();
    assert(index);
    listing(peer, true, true, "../outside");
    assert(!copy_remote_tree(&conn, "\\Game", "Game", index, 0));
    assert(!fclose(index));
    assert(pos == total);
    puts("Network copy, paging, incomplete cache and retry checks passed");
}
