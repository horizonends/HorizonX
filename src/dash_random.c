// SPDX-License-Identifier: MIT
// Pick a visible library title and offer to launch it.

#include "sodiumx.h"
#include "dash_random.h"

#include <stdlib.h>

static char chosen_title[MAX_META_LEN];
static char chosen_path[DASH_MAX_PATH];
static unsigned random_state;

static unsigned random_next(void)
{
    if (random_state == 0)
        random_state = (unsigned)lv_tick_get() | 1u;
    random_state = random_state * 1664525u + 1013904223u;
    return random_state;
}

static int read_pick(void *unused, int argc, char **argv, char **columns)
{
    (void)unused;
    (void)columns;
    if (argc == 2 && argv[0] && argv[1] && strlen(argv[1]) > 3 &&
        strlen(argv[1]) < sizeof(chosen_path))
    {
        lv_snprintf(chosen_title, sizeof(chosen_title), "%s", argv[0]);
        strcpy(chosen_path, argv[1]);
    }
    return 0;
}

static bool pick_visible_title(void)
{
    /* Shuffle visible indices without replacement. A normal pick needs just
     * one lookup, even for a large library. Skip missing and hidden titles. */
    int count = dash_scroller_get_item_count();
    chosen_path[0] = '\0';
    if (!count) return false;
    int *order = malloc(count * sizeof(*order));
    if (!order) return false;
    for (int i = 0; i < count; ++i) order[i] = i + 1;

    while (count > 0)
    {
        unsigned pick = random_next() % (unsigned)count;
        int id = dash_scroller_get_item_id(order[pick]);
        order[pick] = order[--count];
        if (id < 0) continue;
        char cmd[SQL_MAX_COMMAND_LEN];
        lv_snprintf(cmd, sizeof(cmd),
            "SELECT title,launch_path FROM " SQL_TITLES_NAME " t WHERE id=%d "
            "AND NOT EXISTS(SELECT 1 FROM hidden h WHERE h.launch_path=t.launch_path)", id);
        db_command_with_callback(cmd, read_pick, NULL);
        /* Remote titles become launchable only after the user confirms the copy. */
        if (chosen_path[0] && (dash_smb_is_cache_path(chosen_path) ||
                               dash_launcher_is_launchable(chosen_path))) break;
        chosen_path[0] = '\0';
    }
    free(order);
    return chosen_path[0] != '\0';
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
    char confirm[MAX_META_LEN + 32];
    if (!pick_visible_title())
    {
        show_empty();
        return;
    }
    lv_snprintf(confirm, sizeof(confirm), "%s \"%s\"", dash_tr("random.launch"), chosen_title);
    confirmbox_open(confirm, random_launch, NULL);
}
