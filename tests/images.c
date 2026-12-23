// SPDX-License-Identifier: MIT
#include "../src/dash_database.c"
#include <stdio.h>
#include <unistd.h>

static void add(const char *path)
{
    FILE *fp = fopen(path, "wb");
    assert(fp && !fclose(fp));
}

static void metadata(void)
{
    char xml[] = "<game><averylongtagnamewithmorethanthirtytwocharacters>extra</averylongtagnamewithmorethanthirtytwocharacters>"
                 "<title>Halo 2</title><titleid>4D530064</titleid></game>";
    sxml_t parser;
    sxmltok_t tokens[32];
    sxml_init(&parser);
    assert(sxml_parse(&parser, xml, strlen(xml), tokens, 32) == SXML_SUCCESS);
    char name[6] = "xxxxx";
    name[5] = '!';
    assert(get_xml_str(xml, tokens, parser.ntokens, "title", name, 5));
    assert(!strcmp(name, "Halo") && name[5] == '!');
    assert(!get_xml_str(xml, tokens, parser.ntokens, "rating", name, 5));
    assert(!get_xml_str(xml, tokens, parser.ntokens, "title", name, 0));
    char id[9], date[11];
    assert(get_xml_str(xml, tokens, parser.ntokens, "titleid", id, sizeof(id)));
    assert(!strcmp(id, "4D530064"));
    convert_xml_date_to_iso8601("9 Nov 2004", date);
    assert(!strcmp(date, "2004-11-09"));
    convert_xml_date_to_iso8601("", date);
    assert(!date[0]);
    convert_xml_date_to_iso8601("10 ??? 2005", date);
    assert(!date[0]);
}

int main(void)
{
    metadata();
    char path[DASH_MAX_PATH];
    dash_image_part_t parts[DASH_MAX_IMAGE_SLICES];
    assert(dash_fs_mkdir("game"));
    add("game/Example.10.iso");
    add("game/Example.2.ISO");
    add("game/Example.1.iso");
    add("game/Example.1.cci");
    add("game/Example.1.cso");
    add("game/Example.iso");
    add("game/Bonus.iso");
    assert(dash_fs_mkdir("game/Example.4.iso"));
    assert(find_folder_disc_image("game", path, sizeof(path)) && !strcmp(path, "game/Bonus.iso"));
    assert(dash_launcher_image_parts(path, parts) == 1 && !strcmp(parts[0].name, "Bonus.iso"));
    assert(dash_launcher_image_parts("game/Example.iso", parts) == 1);
    assert(dash_launcher_image_parts("game/Example.1.cci", parts) == 1);
    assert(dash_launcher_image_parts("game/Example.1.cso", parts) == 1);
    assert(dash_launcher_image_parts("game/Example.5.iso", parts) == 0);
    assert(dash_launcher_image_parts("game\\Example.1.iso", parts) == 3);
    assert(!strcmp(parts[0].name, "Example.1.iso"));
    assert(!strcmp(parts[1].name, "Example.2.ISO"));
    assert(!strcmp(parts[2].name, "Example.10.iso"));
    assert(!unlink("game/Bonus.iso") && !unlink("game/Example.iso"));
    assert(!unlink("game/Example.1.cci") && !unlink("game/Example.1.cso"));
    assert(find_folder_disc_image("game", path, sizeof(path)) && !strcmp(path, "game/Example.1.iso"));
    bool disc_only;
    assert(find_launch_file("game", path, sizeof(path), &disc_only) && disc_only);
    assert(!strcmp(path, "game/Example.1.iso"));
    char title[MAX_META_LEN], id[MAX_META_LEN];
    assert(dash_launcher_is_iso(path, title, id) && !strcmp(title, "Example") && strlen(id) == 8);
    add("game/default.xbe");
    assert(find_launch_file("game", path, sizeof(path), &disc_only) && !disc_only);
    assert(!strcmp(path, "game/default.xbe"));
    assert(!find_launch_file("game", path, 8, &disc_only));
    assert(!unlink("game/default.xbe"));
    assert(find_launch_file("game", path, sizeof(path), &disc_only) && disc_only);
    add("game/Example.01.iso");
    assert(!dash_launcher_image_parts(path, parts));
    assert(!unlink("game/Example.01.iso"));
    for (int i = 5; i <= 9; ++i)
    {
        char name[40];
        snprintf(name, sizeof(name), "game/Example.%d.iso", i);
        add(name);
    }
    assert(dash_launcher_image_parts(path, parts) == DASH_MAX_IMAGE_SLICES);
    add("game/Example.11.iso");
    assert(!dash_launcher_image_parts(path, parts));
    assert(dash_launcher_image_slice("game.999999999999999999999.iso") < 0);
    puts("Disc image discovery, selection, ordering and capacity checks passed");
    return 0;
}
