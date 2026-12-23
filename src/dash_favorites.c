// SPDX-License-Identifier: MIT
// Favorites shortlist for HorizonX. Stored by launch path so a library
// rescan does not lose stars.

#include "sodiumx.h"
#include "dash_favorites.h"

#define SQL_FAVORITES_CREATE \
    "CREATE TABLE IF NOT EXISTS favorites (" \
    "launch_path TEXT PRIMARY KEY," \
    "starred_at TEXT)"

static void sql_escape(const char *in, char *out, size_t out_len)
{
    size_t j = 0;
    if (out_len == 0) return;
    for (; in && *in && j + 2 < out_len; in++)
    {
        if (*in == '"')
        {
            out[j++] = '"';
            out[j++] = '"';
        }
        else
        {
            out[j++] = *in;
        }
    }
    out[j] = '\0';
}

static int favorites_exists_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)argc;
    (void)azColName;
    int *found = param;
    if (argv && argv[0])
        *found = 1;
    return 0;
}

void dash_favorites_init(void)
{
    db_command_with_callback(SQL_FAVORITES_CREATE, NULL, NULL);
}

bool dash_favorites_contains(const char *launch_path)
{
    char escaped[DASH_MAX_PATH * 2];
    char cmd[SQL_MAX_COMMAND_LEN];
    int found = 0;

    if (launch_path == NULL || launch_path[0] == '\0')
        return false;

    sql_escape(launch_path, escaped, sizeof(escaped));
    lv_snprintf(cmd, sizeof(cmd),
                "SELECT launch_path FROM favorites WHERE launch_path = \"%s\" LIMIT 1",
                escaped);
    db_command_with_callback(cmd, favorites_exists_cb, &found);
    return found != 0;
}

bool dash_favorites_toggle(const char *launch_path)
{
    char escaped[DASH_MAX_PATH * 2];
    char cmd[SQL_MAX_COMMAND_LEN];
    char time_str[20];

    if (launch_path == NULL || launch_path[0] == '\0')
        return false;

    sql_escape(launch_path, escaped, sizeof(escaped));
    if (dash_favorites_contains(launch_path))
    {
        lv_snprintf(cmd, sizeof(cmd),
                    "DELETE FROM favorites WHERE launch_path = \"%s\"", escaped);
        db_command_with_callback(cmd, NULL, NULL);
        return false;
    }

    platform_get_iso8601_time(time_str);
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO favorites (launch_path, starred_at) VALUES (\"%s\", \"%s\")",
                escaped, time_str);
    db_command_with_callback(cmd, NULL, NULL);
    return true;
}
