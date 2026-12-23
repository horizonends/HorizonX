// SPDX-License-Identifier: MIT
// Exercise the real query builder and row callback without starting LVGL.
#include "../src/dash_scroller.c"

dash_settings_t dash_settings;
static sqlite3 *library;

static void execute(const char *sql)
{
    assert(sqlite3_exec(library, sql, NULL, NULL, NULL) == SQLITE_OK);
}

static void add_title(const char *title, const char *path, const char *page)
{
    sqlite3_stmt *stmt = NULL;
    assert(sqlite3_prepare_v2(library, SQL_TITLE_INSERT, -1, &stmt, NULL) == SQLITE_OK);
    assert(sqlite3_bind_parameter_count(stmt) == SQL_TITLE_INSERT_CNT);
    const char *values[] = {"1234ABCD", title, path, page, "", "", "", "", "2008-01-01", "0"};
    assert(sizeof(values) / sizeof(*values) == SQL_TITLE_INSERT_CNT);
    for (int i = 0; i < SQL_TITLE_INSERT_CNT; ++i)
        assert(sqlite3_bind_text(stmt, i + 1, values[i], -1, SQLITE_STATIC) == SQLITE_OK);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    assert(sqlite3_finalize(stmt) == SQLITE_OK);
}

static void query(const char *page, const char *filter, bool include_hidden)
{
    discard_scan();
    strcpy(scan.filter, filter);
    scan.show_hidden = include_hidden;
    build_page_query(&scan, page);
    assert(sqlite3_exec(library, scan.query, item_scan_callback, &scan, NULL) == SQLITE_OK);
    assert(!scan.failed);
}

int main(void)
{
    assert(sqlite3_initialize() == SQLITE_OK);
    assert(sqlite3_open(":memory:", &library) == SQLITE_OK);
    execute(SQL_TITLE_CREATE_TABLE);
    execute("CREATE TABLE favorites (launch_path TEXT PRIMARY KEY, starred_at TEXT);"
            "CREATE TABLE hidden (launch_path TEXT PRIMARY KEY);"
            "INSERT INTO favorites VALUES ('Games/A/default.xbe', '2'), ('Extra/B/disc.iso', '1');");
    add_title("Old A", "Games/A/default.xbe", "__RECENT__");
    add_title("A", "Games/A/default.xbe", "Games");
    add_title("Duplicate", "Games/A/default.xbe", "Another");
    add_title("Browser only", "Extra/B/disc.iso", "__RECENT__");
    query("Favorites", "", false);
    assert(scan.head && !strcmp(scan.head->title, "A") && scan.head->favorite);
    assert(scan.head->next == scan.tail && !strcmp(scan.tail->title, "Browser only"));
    int previous = scan.head->db_id;
    execute("DELETE FROM xbox_titles WHERE page IN ('Games', 'Another')");
    query("Favorites", "", false);
    assert(scan.head && !strcmp(scan.head->title, "Old A"));
    add_title("New A", "Games/A/default.xbe", "Games");
    query("Favorites", "nEw", false);
    assert(scan.head && scan.head == scan.tail && scan.head->db_id != previous);
    assert(!strcmp(scan.head->title, "New A"));
    execute("INSERT INTO hidden VALUES ('Games/A/default.xbe')");
    query("Games", "", false);
    assert(!scan.head);
    query("Games", "", true);
    assert(scan.head && scan.head->hidden && scan.head->favorite);
    query("Favorites", "", false);
    assert(scan.head && scan.head == scan.tail && !strcmp(scan.head->title, "Browser only"));
    query("Favorites", "no matches", true);
    assert(!scan.head);
    add_title("Custom page", "Apps/F/default.xbe", "Player's Apps");
    query("Player's Apps", "", false);
    assert(scan.head && !strcmp(scan.head->title, "Custom page"));
    discard_scan();
    assert(sqlite3_close(library) == SQLITE_OK);
    puts("Library queries, Recent fallback, unique IDs, filtering and hidden titles passed");
    return 0;
}
