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
    { "set.title", { "SETTINGS", "PARAMETRES", "EINSTELLUNGEN", "AJUSTES" } },
    { "set.nav_backup", { "Backup", "Sauvegarde", "Sicherung", "Copia" } },
    { "set.about", { "About", "A propos", "Info", "Acerca de" } },
    { "set.test", { "Test field", "Champ de test", "Testfeld", "Campo de prueba" } },
    { "set.test_desc", { "Editable text input (press A to edit).", "Appuyez sur A pour modifier le texte.", "Mit A den Text bearbeiten.", "Pulsa A para editar el texto." } },
    { "set.background", { "Animated background", "Fond anime", "Animierter Hintergrund", "Fondo animado" } },
    { "set.background_desc", { "GPU-rendered ambient gradient under the rail.", "Degrade de couleurs sous le rail.", "Farbverlauf unter der Leiste.", "Degradado bajo el carril." } },
    { "set.blur", { "Backdrop blur", "Fond flou", "Hintergrund weichzeichnen", "Fondo difuminado" } },
    { "set.blur_desc", { "Use selected game's boxart as a blurred backdrop.", "Utiliser la jaquette du jeu en fond flou.", "Spielcover als unscharfen Hintergrund verwenden.", "Usar la portada del juego como fondo difuminado." } },
    { "set.parallax", { "Tile parallax", "Parallaxe des tuiles", "Kachelparallaxe", "Paralaje de fichas" } },
    { "set.parallax_desc", { "Subtle depth on the focused tile.", "Donner du relief a la tuile choisie.", "Der markierten Kachel Tiefe verleihen.", "Dar profundidad a la ficha seleccionada." } },
    { "set.grain", { "Film grain", "Grain de film", "Filmkorn", "Grano de pelicula" } },
    { "set.grain_desc", { "Overlay noise for texture.", "Ajouter une texture granuleuse.", "Leichtes Bildrauschen einblenden.", "Superponer una textura granulada." } },
    { "set.vsync", { "Disable VSync", "Desactiver la VSync", "VSync deaktivieren", "Desactivar VSync" } },
    { "set.vsync_desc", { "Unlocks frame rate. May cause tearing.", "Frequence libre, avec risque de dechirures.", "Hebt das Bildratenlimit auf. Bildrisse sind moeglich.", "Libera los FPS. Puede provocar cortes de imagen." } },
    { "set.view_desc", { "Rail stays the default. Grid and list scan a large library faster.", "Le rail est la vue par defaut. La grille et la liste facilitent la navigation.", "Die Leiste ist Standard. Raster und Liste helfen bei grossen Sammlungen.", "El carril es la vista inicial. La cuadricula y la lista facilitan la busqueda." } },
    { "set.theme_desc", { "Drop a folder with theme.toml into the HorizonX themes directory.", "Placer le dossier contenant theme.toml dans le dossier themes de HorizonX.", "Ordner mit theme.toml im Verzeichnis themes von HorizonX ablegen.", "Coloca la carpeta con theme.toml en el directorio themes de HorizonX." } },
    { "set.wallpaper_desc", { "Show wallpaper.jpg from the theme folder or the HorizonX data folder.", "Afficher wallpaper.jpg du theme ou des donnees de HorizonX.", "wallpaper.jpg aus dem Design- oder Datenordner anzeigen.", "Mostrar wallpaper.jpg del tema o de la carpeta de datos de HorizonX." } },
    { "set.network_desc", { "IP configuration and FTP server.", "Configuration IP et serveur FTP.", "IP-Konfiguration und FTP-Server.", "Configuracion IP y servidor FTP." } },
    { "set.connected", { "Connected", "Connecte", "Verbunden", "Conectado" } },
    { "set.static", { "Static", "Fixe", "Statisch", "Estatica" } },
    { "set.disconnected", { "Disconnected", "Deconnecte", "Getrennt", "Desconectado" } },
    { "set.status", { "Status", "Etat", "Status", "Estado" } },
    { "set.dhcp_desc", { "Automatic IP assignment from router.", "Adresse IP attribuee par le routeur.", "IP-Adresse automatisch vom Router beziehen.", "Obtener una IP automatica del router." } },
    { "set.ip", { "IP Address", "Adresse IP", "IP-Adresse", "Direccion IP" } },
    { "set.mask", { "Subnet Mask", "Masque de sous-reseau", "Subnetzmaske", "Mascara de subred" } },
    { "set.gateway", { "Gateway", "Passerelle", "Gateway", "Puerta de enlace" } },
    { "set.dns", { "Custom DNS", "DNS personnalise", "Eigene DNS-Server", "DNS personalizado" } },
    { "set.dns_desc", { "Override automatic DNS servers.", "Remplacer les serveurs DNS automatiques.", "Automatische DNS-Server ersetzen.", "Sustituir los servidores DNS automaticos." } },
    { "set.apply", { "Apply Network Settings", "Appliquer les reglages", "Netzwerk anwenden", "Aplicar ajustes de red" } },
    { "set.apply_desc", { "Save and apply changes now.", "Enregistrer et appliquer maintenant.", "Jetzt speichern und anwenden.", "Guardar y aplicar cambios ahora." } },
    { "set.speed", { "Link Speed", "Debit", "Verbindungstempo", "Velocidad de enlace" } },
    { "set.audio_desc", { "Sound configuration.", "Reglages audio.", "Toneinstellungen.", "Configuracion del sonido." } },
    { "set.ui_volume", { "UI volume", "Volume des menus", "Menulautstaerke", "Volumen del menu" } },
    { "set.ui_volume_desc", { "Used when UI sound effects are enabled.", "Volume des sons des menus.", "Lautstaerke der Menutoene.", "Volumen de los efectos de sonido del menu." } },
    { "set.music_desc", { "Play horizonx.wav from the focused game folder. Off until you enable it.", "Lire horizonx.wav du jeu choisi. Desactive par defaut.", "horizonx.wav des markierten Spiels abspielen. Standardmaessig aus.", "Reproducir horizonx.wav del juego seleccionado. Desactivado por defecto." } },
    { "set.music_volume", { "Music volume", "Volume de la musique", "Musiklautstaerke", "Volumen de la musica" } },
    { "set.music_volume_desc", { "Separate from UI sound volume.", "Independant du volume des menus.", "Unabhaengig von den Menutoenen.", "Independiente del volumen del menu." } },
    { "set.system_desc", { "Dashboard behavior.", "Fonctionnement du tableau de bord.", "Verhalten des Dashboards.", "Comportamiento del panel." } },
    { "set.default_page", { "Default page", "Page par defaut", "Startseite", "Pagina inicial" } },
    { "set.fps", { "FPS overlay", "Compteur FPS", "FPS-Anzeige", "Contador de FPS" } },
    { "set.fps_desc", { "Developer readout in status bar.", "Afficher les FPS dans la barre d'etat.", "Bildrate in der Statusleiste anzeigen.", "Mostrar los FPS en la barra de estado." } },
    { "set.hints", { "Controller hints", "Aide manette", "Tastenhinweise", "Ayuda del mando" } },
    { "set.hints_desc", { "Bottom bar A/B/X/Y prompts.", "Afficher les touches A/B/X/Y en bas.", "A/B/X/Y in der unteren Leiste anzeigen.", "Mostrar las teclas A/B/X/Y en la barra inferior." } },
    { "set.dvd", { "Autolaunch DVD", "Lancement auto du DVD", "DVD automatisch starten", "Iniciar DVD automaticamente" } },
    { "set.fahrenheit", { "Fahrenheit display", "Affichage Fahrenheit", "Temperatur in Fahrenheit", "Temperatura en Fahrenheit" } },
    { "set.hidden_desc", { "Include games hidden from the library.", "Afficher aussi les jeux masques.", "Ausgeblendete Spiele mit anzeigen.", "Incluir los juegos ocultos de la biblioteca." } },
    { "set.parental_desc", { "Set or change the password used to unlock games and Settings.", "Definir ou modifier le mot de passe des jeux et des parametres.", "Passwort fuer Spiele und Einstellungen festlegen oder aendern.", "Definir o cambiar la clave de los juegos y ajustes." } },
    { "set.backup_desc", { "Back up game saves to a remote server.", "Copier les sauvegardes sur un serveur distant.", "Spielstaende auf einem Server sichern.", "Copiar partidas guardadas a un servidor remoto." } },
    { "set.server", { "Server", "Serveur", "Server", "Servidor" } },
    { "set.unset", { "Not configured", "Non configure", "Nicht eingerichtet", "Sin configurar" } },
    { "set.port", { "Port", "Port", "Port", "Puerto" } },
    { "set.on_start", { "Backup on startup", "Copie au demarrage", "Beim Start sichern", "Copia al iniciar" } },
    { "set.on_start_desc", { "Run backup when dashboard starts.", "Sauvegarder au demarrage du tableau de bord.", "Beim Start des Dashboards sichern.", "Hacer una copia al iniciar el panel." } },
    { "set.on_launch", { "Backup before launch", "Copie avant lancement", "Vor Spielstart sichern", "Copia antes de jugar" } },
    { "set.on_launch_desc", { "Back up saves before launching a game.", "Sauvegarder avant de lancer un jeu.", "Spielstaende vor dem Spielstart sichern.", "Copiar las partidas antes de iniciar un juego." } },
    { "set.last_backup", { "Last backup", "Derniere copie", "Letzte Sicherung", "Ultima copia" } },
    { "set.never", { "Never run", "Jamais", "Noch nicht ausgefuehrt", "Nunca" } },
    { "set.hardware", { "Hardware", "Materiel", "Hardware", "Hardware" } },
    { "set.hardware_desc", { "Console hardware information.", "Materiel de la console.", "Hardware der Konsole.", "Informacion del hardware de la consola." } },
    { "set.kernel", { "Kernel", "Noyau", "Kernel", "Nucleo" } },
    { "set.console", { "Console Version", "Version de la console", "Konsolenversion", "Version de la consola" } },
    { "set.encoder", { "Video Encoder", "Encodeur video", "Video-Encoder", "Codificador de video" } },
    { "set.video_region", { "Video Region", "Region video", "Videoregion", "Region de video" } },
    { "set.game_region", { "Game Region", "Region des jeux", "Spielregion", "Region de juegos" } },
    { "set.serial", { "Serial", "Numero de serie", "Seriennummer", "Numero de serie" } },
    { "set.mac", { "MAC Address", "Adresse MAC", "MAC-Adresse", "Direccion MAC" } },
    { "set.about_desc", { "A minimal, GPU-accelerated dashboard.", "Un tableau de bord leger avec acceleration GPU.", "Ein schlankes Dashboard mit GPU-Beschleunigung.", "Un panel ligero con aceleracion por GPU." } },
    { "set.version", { "Version", "Version", "Version", "Version" } },
    { "set.renderer", { "Renderer", "Rendu", "Grafikausgabe", "Motor grafico" } },
    { "set.ui", { "UI Framework", "Interface", "UI-Bibliothek", "Interfaz" } },
    { "set.license", { "License", "Licence", "Lizenz", "Licencia" } },
    { "set.ftp_desc", { "Port 21 " LV_SYMBOL_DUMMY " user: xbox " LV_SYMBOL_DUMMY " pass: xbox", "Port 21, utilisateur xbox, mot de passe xbox", "Port 21, Benutzer xbox, Passwort xbox", "Puerto 21, usuario xbox, clave xbox" } },
    { "set.smb_server", { "SMB server", "Serveur SMB", "SMB-Server", "Servidor SMB" } },
    { "set.smb_server_desc", { "PC or NAS address for the network library.", "Adresse du PC ou NAS de la bibliotheque.", "Adresse des PCs oder NAS mit der Bibliothek.", "Direccion del PC o NAS de la biblioteca." } },
    { "set.smb_share", { "SMB share", "Partage SMB", "SMB-Freigabe", "Recurso SMB" } },
    { "set.smb_share_desc", { "Share name that holds the game folders.", "Nom du partage contenant les jeux.", "Name der Freigabe mit den Spielordnern.", "Nombre del recurso que contiene los juegos." } },
    { "set.smb_user", { "SMB user", "Utilisateur SMB", "SMB-Benutzer", "Usuario SMB" } },
    { "set.smb_user_desc", { "Leave blank for a guest share.", "Laisser vide pour un acces invite.", "Fuer Gastzugriff leer lassen.", "Dejar en blanco para acceso de invitado." } },
    { "set.smb_password", { "SMB password", "Mot de passe SMB", "SMB-Passwort", "Clave SMB" } },
    { "set.smb_password_desc", { "Enter a replacement password or confirm an empty entry to clear it.", "Saisir un nouveau mot de passe ou valider un champ vide pour le supprimer.", "Neues Passwort eingeben oder zum Loeschen das leere Feld bestaetigen.", "Escribe una nueva clave o confirma el campo vacio para borrarla." } },
    { "set.covers_desc", { "Download missing cover art when the console is online.", "Telecharger les jaquettes manquantes en ligne.", "Fehlende Cover bei bestehender Verbindung laden.", "Descargar las portadas que faltan al estar en linea." } },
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
