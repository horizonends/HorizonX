// SPDX-License-Identifier: MIT
// Password-lock selected titles. A Settings unlock does not unlock launches.

#include "sodiumx.h"
#include "dash_parental.h"
#include <bearssl.h>

#include <stdio.h>
#include <stdlib.h>

#define PARENTAL_PASS_MAX 32

static char password_hash[65];
static char password_buf[PARENTAL_PASS_MAX];
static char challenge_buf[PARENTAL_PASS_MAX];
static void (*challenge_ok)(void);
static bool launch_pass;

static int hash_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], 64);
        dst[64] = '\0';
    }
    return 0;
}

static int lock_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    int *found = param;
    if (argc > 0 && argv && argv[0] && found)
        *found = 1;
    return 0;
}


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
            out[j++] = *in;
    }
    out[j] = '\0';
}

static void hash_password(const char *password, char *out_hex)
{
    br_sha256_context ctx;
    unsigned char digest[32];
    static const char *salt = "horizonx-parental";
    br_sha256_init(&ctx);
    br_sha256_update(&ctx, salt, strlen(salt));
    br_sha256_update(&ctx, password ? password : "", password ? strlen(password) : 0);
    br_sha256_out(&ctx, digest);
    for (int i = 0; i < 32; i++)
        sprintf(out_hex + i * 2, "%02x", digest[i]);
    out_hex[64] = '\0';
}

static void pref_set(const char *key, const char *value)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO horizonx_prefs (key, value) VALUES (\"%s\", \"%s\")",
                key, value ? value : "");
    db_command_with_callback(cmd, NULL, NULL);
}

static void show_message(const char *text)
{
    lv_obj_t *window = container_open();
    lv_obj_t *label = lv_label_create(window);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(label);
}

static void challenge_done(void)
{
    char hex[65];
    hash_password(challenge_buf, hex);
    challenge_buf[0] = '\0';
    if (password_hash[0] == '\0' || strcmp(hex, password_hash) != 0)
    {
        challenge_ok = NULL;
        show_message("Wrong password");
        return;
    }
    if (challenge_ok)
    {
        void (*cb)(void) = challenge_ok;
        challenge_ok = NULL;
        cb();
    }
}

void dash_parental_init(void)
{
    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);
    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS parental_locks (launch_path TEXT PRIMARY KEY)",
        NULL, NULL);
    password_hash[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"parental_hash\"",
                             hash_cb, password_hash);
    password_buf[0] = '\0';
    launch_pass = false;
}

bool dash_parental_has_password(void)
{
    return password_hash[0] != '\0';
}

bool dash_parental_is_locked(const char *launch_path)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    int found = 0;
    if (launch_path == NULL || launch_path[0] == '\0')
        return false;
    char escaped[DASH_MAX_PATH * 2];
    sql_escape(launch_path, escaped, sizeof(escaped));
    lv_snprintf(cmd, sizeof(cmd),
                "SELECT launch_path FROM parental_locks WHERE launch_path = \"%s\"",
                escaped);
    db_command_with_callback(cmd, lock_cb, &found);
    return found != 0;
}

void dash_parental_toggle(const char *launch_path)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    if (launch_path == NULL || launch_path[0] == '\0')
        return;
    char escaped[DASH_MAX_PATH * 2];
    sql_escape(launch_path, escaped, sizeof(escaped));
    if (dash_parental_is_locked(launch_path))
    {
        lv_snprintf(cmd, sizeof(cmd),
                    "DELETE FROM parental_locks WHERE launch_path = \"%s\"",
                    escaped);
    }
    else
    {
        lv_snprintf(cmd, sizeof(cmd),
                    "INSERT OR IGNORE INTO parental_locks (launch_path) VALUES (\"%s\")",
                    escaped);
    }
    db_command_with_callback(cmd, NULL, NULL);
}

void dash_parental_set_password(const char *password)
{
    if (password == NULL || password[0] == '\0')
        return;
    hash_password(password, password_hash);
    pref_set("parental_hash", password_hash);
}

char *dash_parental_password_buf(void)
{
    return password_buf;
}

int dash_parental_password_buf_size(void)
{
    return (int)sizeof(password_buf);
}

void dash_parental_commit_password(void)
{
    if (password_buf[0] == '\0')
        return;
    dash_parental_set_password(password_buf);
    password_buf[0] = '\0';
}

bool dash_parental_consume_launch_pass(void)
{
    bool pass = launch_pass;
    launch_pass = false;
    return pass;
}

void dash_parental_challenge(void (*on_ok)(void))
{
    challenge_ok = on_ok;
    challenge_buf[0] = '\0';
    dash_keyboard_open(challenge_buf, sizeof(challenge_buf), DASH_KB_MODE_FULL, challenge_done);
}

static void (*settings_open_cb)(void);

static void settings_unlocked(void)
{
    /* Settings unlock is only for this visit. Launches still ask. */
    if (settings_open_cb)
        settings_open_cb();
}

void dash_parental_guard_settings(void (*open_settings)(void))
{
    settings_open_cb = open_settings;
    if (!dash_parental_has_password())
    {
        open_settings();
        return;
    }
    dash_parental_challenge(settings_unlocked);
}

void dash_parental_allow_next_launch(void)
{
    launch_pass = true;
}
