// SPDX-License-Identifier: MIT
// Hidden library titles. Hiding only updates the database; game folders
// and saves stay on disk.

#include "sodiumx.h"
#include "dash_hidden.h"

#define SQL_HIDDEN_CREATE \
    "CREATE TABLE IF NOT EXISTS hidden (" \
    "launch_path TEXT PRIMARY KEY," \
    "hidden_at TEXT)"

#define SQL_HIDDEN_PREFS_CREATE \
    "CREATE TABLE IF NOT EXISTS hidden_prefs (" \
    "id INTEGER PRIMARY KEY CHECK (id = 1)," \
    "show_hidden INTEGER)"

static bool show_hidden_games = false;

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

static int hidden_exists_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)argc;
    (void)azColName;
    int *found = param;
    if (argv && argv[0])
        *found = 1;
    return 0;
}

static int hidden_prefs_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)param;
    (void)argc;
    (void)azColName;
    if (argv && argv[0])
        show_hidden_games = (atoi(argv[0]) != 0);
    return 0;
}

void dash_hidden_init(void)
{
    db_command_with_callback(SQL_HIDDEN_CREATE, NULL, NULL);
    db_command_with_callback(SQL_HIDDEN_PREFS_CREATE, NULL, NULL);
    db_command_with_callback("INSERT OR IGNORE INTO hidden_prefs (id, show_hidden) VALUES (1, 0)",
                             NULL, NULL);
    db_command_with_callback("SELECT show_hidden FROM hidden_prefs WHERE id = 1",
                             hidden_prefs_cb, NULL);
}

bool dash_hidden_contains(const char *launch_path)
{
    char escaped[DASH_MAX_PATH * 2];
    char cmd[SQL_MAX_COMMAND_LEN];
    int found = 0;

    if (launch_path == NULL || launch_path[0] == '\0')
        return false;

    sql_escape(launch_path, escaped, sizeof(escaped));
    lv_snprintf(cmd, sizeof(cmd),
                "SELECT launch_path FROM hidden WHERE launch_path = \"%s\" LIMIT 1",
                escaped);
    db_command_with_callback(cmd, hidden_exists_cb, &found);
    return found != 0;
}

void dash_hidden_hide(const char *launch_path)
{
    char escaped[DASH_MAX_PATH * 2];
    char cmd[SQL_MAX_COMMAND_LEN];
    char time_str[20];

    if (launch_path == NULL || launch_path[0] == '\0')
        return;
    if (dash_hidden_contains(launch_path))
        return;

    sql_escape(launch_path, escaped, sizeof(escaped));
    platform_get_iso8601_time(time_str);
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO hidden (launch_path, hidden_at) VALUES (\"%s\", \"%s\")",
                escaped, time_str);
    db_command_with_callback(cmd, NULL, NULL);
}

void dash_hidden_unhide(const char *launch_path)
{
    char escaped[DASH_MAX_PATH * 2];
    char cmd[SQL_MAX_COMMAND_LEN];

    if (launch_path == NULL || launch_path[0] == '\0')
        return;

    sql_escape(launch_path, escaped, sizeof(escaped));
    lv_snprintf(cmd, sizeof(cmd),
                "DELETE FROM hidden WHERE launch_path = \"%s\"", escaped);
    db_command_with_callback(cmd, NULL, NULL);
}

bool dash_hidden_toggle(const char *launch_path)
{
    if (dash_hidden_contains(launch_path))
    {
        dash_hidden_unhide(launch_path);
        return false;
    }
    dash_hidden_hide(launch_path);
    return true;
}

bool dash_hidden_show_hidden(void)
{
    return show_hidden_games;
}

bool *dash_hidden_show_hidden_ptr(void)
{
    return &show_hidden_games;
}

void dash_hidden_set_show_hidden(bool show)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    show_hidden_games = show;
    lv_snprintf(cmd, sizeof(cmd),
                "UPDATE hidden_prefs SET show_hidden = %d WHERE id = 1",
                show ? 1 : 0);
    db_command_with_callback(cmd, NULL, NULL);
}
