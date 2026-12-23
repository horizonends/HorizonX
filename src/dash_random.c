// SPDX-License-Identifier: MIT
// Pick a visible library title and offer to launch it.

#include "sodiumx.h"
#include "dash_random.h"

#define RANDOM_MAX_TITLES 512

typedef struct {
    char title[MAX_META_LEN];
    char path[DASH_MAX_PATH];
} random_pick_t;

static random_pick_t picks[RANDOM_MAX_TITLES];
static int pick_count;
static char chosen_path[DASH_MAX_PATH];
static unsigned random_state;

static unsigned random_next(void)
{
    if (random_state == 0)
        random_state = (unsigned)lv_tick_get() | 1u;
    random_state = random_state * 1664525u + 1013904223u;
    return random_state;
}

static int collect_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)param;
    (void)azColName;
    if (argc < 2 || argv == NULL || argv[0] == NULL || argv[1] == NULL)
        return 0;
    if (pick_count >= RANDOM_MAX_TITLES)
        return 0;
    if (strlen(argv[1]) <= 3)
        return 0;
    if (dash_hidden_contains(argv[1]))
        return 0;
    if (!dash_launcher_is_launchable(argv[1]))
        return 0;

    strncpy(picks[pick_count].title, argv[0], MAX_META_LEN - 1);
    picks[pick_count].title[MAX_META_LEN - 1] = '\0';
    strncpy(picks[pick_count].path, argv[1], DASH_MAX_PATH - 1);
    picks[pick_count].path[DASH_MAX_PATH - 1] = '\0';
    pick_count++;
    return 0;
}

static void collect_page(const char *page)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    pick_count = 0;
    if (page == NULL || page[0] == '\0')
        return;

    if (strcmp(page, "Recent") == 0)
    {
        lv_snprintf(cmd, sizeof(cmd), SQL_TITLE_GET_RECENT,
                    SQL_TITLE_NAME "," SQL_TITLE_LAUNCH_PATH,
                    dash_settings.earliest_recent_date, dash_settings.max_recent_items);
    }
    else if (strcmp(page, "Favorites") == 0)
    {
        lv_snprintf(cmd, sizeof(cmd),
                    "SELECT t.%s, t.%s FROM %s t "
                    "INNER JOIN favorites f ON t.%s = f.launch_path "
                    "WHERE t.%s != \"__RECENT__\" "
                    "GROUP BY t.%s ORDER BY f.starred_at DESC",
                    SQL_TITLE_NAME, SQL_TITLE_LAUNCH_PATH,
                    SQL_TITLES_NAME, SQL_TITLE_LAUNCH_PATH, SQL_TITLE_PAGE,
                    SQL_TITLE_LAUNCH_PATH);
    }
    else
    {
        lv_snprintf(cmd, sizeof(cmd),
                    "SELECT %s, %s FROM %s WHERE %s = \"%s\"",
                    SQL_TITLE_NAME, SQL_TITLE_LAUNCH_PATH, SQL_TITLES_NAME,
                    SQL_TITLE_PAGE, page);
    }
    db_command_with_callback(cmd, collect_cb, NULL);
}

static void random_launch(void *param)
{
    (void)param;
    if (chosen_path[0])
        dash_launcher_go(chosen_path);
}

static void show_empty(void)
{
    lv_obj_t *window = container_open();
    lv_obj_t *label = lv_label_create(window);
    lv_label_set_text(label, dash_tr("random.empty"));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, 480);
}

void dash_random_open(void)
{
    const char *page = dash_scroller_get_current_title();
    char confirm[MAX_META_LEN + 32];
    int index;

    collect_page(page);
    if (pick_count == 0 && (page == NULL || strcmp(page, "Games") != 0))
        collect_page("Games");

    if (pick_count == 0)
    {
        show_empty();
        return;
    }

    index = (int)(random_next() % (unsigned)pick_count);
    strncpy(chosen_path, picks[index].path, sizeof(chosen_path) - 1);
    chosen_path[sizeof(chosen_path) - 1] = '\0';
    lv_snprintf(confirm, sizeof(confirm), "%s \"%s\"", dash_tr("random.launch"), picks[index].title);
    confirmbox_open(confirm, random_launch, NULL);
}
