// SPDX-License-Identifier: MIT
// English is the default. Missing translations fall back to English.

#include "sodiumx.h"
#include "dash_lang.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    const char *key;
    const char *text[4];
} lang_row_t;

static const char *lang_labels[] = { "English", "Francais", "Deutsch", "Espanol" };
static uint8_t lang_index;

static const lang_row_t lang_rows[] = {
    { "menu.system", { "System Information", "Informations systeme", "Systeminformationen", "Informacion del sistema" } },
    { "menu.search", { "Search Library", "Rechercher la bibliotheque", "Bibliothek suchen", "Buscar en la biblioteca" } },
    { "menu.random", { "Random Game", "Jeu au hasard", "Zufallsspiel", "Juego al azar" } },
    { "set.covers", { "Download cover art", "Telecharger les jaquettes", "Cover laden", "Descargar caratulas" } },
    { "menu.files", { "File Manager", "Gestionnaire de fichiers", "Dateimanager", "Administrador de archivos" } },
    { "menu.updates", { "Check for Updates", "Verifier les mises a jour", "Nach Updates suchen", "Buscar actualizaciones" } },
    { "menu.rescan", { "Rescan Library", "Rescanner la bibliotheque", "Bibliothek neu einlesen", "Volver a escanear" } },
    { "menu.msdash", { "Launch MS Dashboard", "Lancer le dashboard MS", "MS-Dashboard starten", "Abrir el dashboard de MS" } },
    { "menu.dvd", { "Launch DVD", "Lancer le DVD", "DVD starten", "Iniciar DVD" } },
    { "menu.utilities", { "Utilities", "Utilitaires", "Dienstprogramme", "Utilidades" } },
    { "menu.settings", { "Settings", "Parametres", "Einstellungen", "Ajustes" } },
    { "menu.about", { "About SodiumX", "A propos de SodiumX", "Uber SodiumX", "Acerca de SodiumX" } },
    { "menu.reboot", { "Reboot", "Redemarrer", "Neustart", "Reiniciar" } },
    { "menu.shutdown", { "Shutdown", "Eteindre", "Ausschalten", "Apagar" } },
    { "menu.title", { "Main Menu", "Menu principal", "Hauptmenu", "Menu principal" } },
    { "ctx.saves", { "Manage Save Backups", "Gerer les sauvegardes", "Spielstande sichern", "Gestionar copias" } },
    { "ctx.fav_add", { "Add to Favorites", "Ajouter aux favoris", "Zu Favoriten", "Anadir a favoritos" } },
    { "ctx.fav_remove", { "Remove from Favorites", "Retirer des favoris", "Aus Favoriten entfernen", "Quitar de favoritos" } },
    { "ctx.hide", { "Hide Game", "Masquer le jeu", "Spiel ausblenden", "Ocultar juego" } },
    { "ctx.unhide", { "Unhide Game", "Afficher le jeu", "Spiel einblenden", "Mostrar juego" } },
    { "ctx.lock", { "Lock Game", "Verrouiller le jeu", "Spiel sperren", "Bloquear juego" } },
    { "ctx.unlock", { "Unlock Game", "Deverrouiller le jeu", "Spiel entsperren", "Desbloquear juego" } },
    { "set.display", { "Display", "Affichage", "Anzeige", "Pantalla" } },
    { "set.display_sub", { "How SodiumX renders to your TV.", "Affichage sur le televiseur.", "Darstellung auf dem Fernseher.", "Como se muestra en el televisor." } },
    { "set.network", { "Network", "Reseau", "Netzwerk", "Red" } },
    { "set.audio", { "Audio", "Audio", "Audio", "Audio" } },
    { "set.system", { "System", "Systeme", "System", "Sistema" } },
    { "set.backup", { "Save Backup", "Sauvegarde", "Spielstand-Backup", "Copia de partidas" } },
    { "set.language", { "Language", "Langue", "Sprache", "Idioma" } },
    { "set.language_desc", { "Menu, settings, and context text.", "Texte des menus et des reglages.", "Texte fur Menus und Einstellungen.", "Texto de menus y ajustes." } },
    { "set.library_view", { "Library view", "Vue de la bibliotheque", "Bibliotheksansicht", "Vista de biblioteca" } },
    { "set.theme", { "Theme", "Theme", "Thema", "Tema" } },
    { "set.wallpaper", { "Custom wallpaper", "Fond d ecran", "Eigenes Hintergrundbild", "Fondo personalizado" } },
    { "set.ui_sounds", { "UI sound effects", "Sons de l interface", "UI-Tone", "Sonidos de la interfaz" } },
    { "set.music", { "Background Music", "Musique de fond", "Hintergrundmusik", "Musica de fondo" } },
    { "set.hidden", { "Show Hidden Games", "Afficher les jeux masques", "Ausgeblendete Spiele zeigen", "Mostrar juegos ocultos" } },
    { "set.parental", { "Parental password", "Mot de passe parental", "Jugendschutz-Passwort", "Contrasena parental" } },
    { "set.ftp", { "FTP Server", "Serveur FTP", "FTP-Server", "Servidor FTP" } },
    { "view.rail", { "Rail", "Rail", "Leiste", "Carril" } },
    { "view.grid", { "Grid", "Grille", "Raster", "Cuadricula" } },
    { "view.list", { "List", "Liste", "Liste", "Lista" } },
    { "random.launch", { "Launch", "Lancer", "Starten", "Iniciar" } },
    { "random.empty", { "No games available to pick.", "Aucun jeu disponible.", "Keine Spiele verfugbar.", "No hay juegos disponibles." } },
};


static int pref_cb(void *param, int argc, char **argv, char **azColName)
{
    (void)azColName;
    char *dst = param;
    if (argc > 0 && argv && argv[0] && dst)
    {
        strncpy(dst, argv[0], 7);
        dst[7] = '\0';
    }
    return 0;
}

void dash_lang_init(void)
{
    char value[8];
    db_command_with_callback(
        "CREATE TABLE IF NOT EXISTS horizonx_prefs (key TEXT PRIMARY KEY, value TEXT)",
        NULL, NULL);
    value[0] = '\0';
    db_command_with_callback("SELECT value FROM horizonx_prefs WHERE key = \"language\"",
                             pref_cb, value);
    lang_index = 0;
    if (value[0])
    {
        int idx = atoi(value);
        if (idx >= 0 && idx < dash_lang_count())
            lang_index = (uint8_t)idx;
    }
}

const char *dash_tr(const char *key)
{
    if (key == NULL)
        return "";
    for (size_t i = 0; i < sizeof(lang_rows) / sizeof(lang_rows[0]); i++)
    {
        if (strcmp(lang_rows[i].key, key) == 0)
        {
            const char *text = lang_rows[i].text[lang_index];
            if (text && text[0])
                return text;
            return lang_rows[i].text[0];
        }
    }
    return key;
}

int dash_lang_count(void)
{
    return 4;
}

const char *dash_lang_label(int index)
{
    if (index < 0 || index >= dash_lang_count())
        return lang_labels[0];
    return lang_labels[index];
}

uint8_t *dash_lang_index_ptr(void)
{
    return &lang_index;
}

void dash_lang_save(void)
{
    char cmd[SQL_MAX_COMMAND_LEN];
    char value[4];
    if (lang_index >= (uint8_t)dash_lang_count())
        lang_index = 0;
    lv_snprintf(value, sizeof(value), "%u", (unsigned)lang_index);
    lv_snprintf(cmd, sizeof(cmd),
                "INSERT OR REPLACE INTO horizonx_prefs (key, value) VALUES (\"language\", \"%s\")",
                value);
    db_command_with_callback(cmd, NULL, NULL);
}
