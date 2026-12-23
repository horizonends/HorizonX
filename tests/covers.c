// SPDX-License-Identifier: MIT
#include "../src/dash_cover.c"

int main(void)
{
    char id[16];
    assert(parse_cover_id("[{\"CoverID\":\"10\",\"Official\":\"0\"},"
                          "{\"CoverID\":\"11\",\"Official\":\"1\"}]", id, sizeof(id)));
    assert(!strcmp(id, "11"));
    assert(parse_cover_id("{\"Covers\":[{\"Official\":1,\"CoverID\":10},"
                          "{\"CoverID\":\"11\",\"Official\":\"0\"}]}", id, sizeof(id)));
    assert(!strcmp(id, "10"));
    assert(parse_cover_id("[{\"CoverID\":12},{\"CoverID\":13}]", id, sizeof(id)));
    assert(!strcmp(id, "12"));
    assert(!parse_cover_id("[{\"CoverID\":\"1x\"}]", id, sizeof(id)));
    assert(!parse_cover_id("[{\"CoverID\":\"123\"}]", id, 3));
    assert(!parse_cover_id("{\"CoverID\":\"42\"", id, sizeof(id)));

    mark_failed("ABCD1234");
    assert(retry_later("ABCD1234"));
    assert(!retry_later("ABCD4321"));
    failures[0].when -= COVER_RETRY_MS;
    assert(!retry_later("ABCD1234"));
    puts("Cover preference, invalid metadata and per-title retry checks passed");
}
