#include <dirent.h>
#include <ncurses.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "protocol.h"
#include "ui_ncurses.h"

#define UI_MIN_ROWS 24
#define UI_MIN_COLS 80
#define UI_PATH_MAX 4096
#define UI_CHROME_ROWS 8
#define PAIR_TITLE 1
#define PAIR_LOCAL 2
#define PAIR_SERVER 3
#define PAIR_INFO 4

/** @brief Etat d'un panneau (local ou serveur). */
typedef struct {
    char path[UI_PATH_MAX];
    cli_entry_t *entries;
    uint32_t count;
    int cursor;
    int top;
    int is_local;
} panel_t;

static volatile sig_atomic_t g_stop = 0;
static int g_ui_active = 0;

/**
 * @brief Gestionnaire de SIGINT et SIGTERM : demande l'arret de la boucle.
 * @param sig Numero du signal (ignore).
 */
static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

/**
 * @brief Retourne l'attribut de couleur d'une paire, ou 0 sans couleurs.
 * @param pair Numero de la paire.
 * @return Attribut ncurses.
 */
static int color(int pair) {
    return has_colors() ? COLOR_PAIR(pair) : 0;
}

int ui_init(void) {
    struct sigaction sa;
    static int exit_hook = 0;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) != 0
        || sigaction(SIGTERM, &sa, NULL) != 0) {
        return -1;
    }
    if (initscr() == NULL) {
        return -1;
    }
    g_ui_active = 1;
    if (!exit_hook) {
        (void)atexit(ui_cleanup);
        exit_hook = 1;
    }
    cbreak();
    noecho();
    (void)curs_set(0);
    keypad(stdscr, TRUE);
    timeout(200);
    if (has_colors()) {
        start_color();
        init_pair(PAIR_TITLE, COLOR_YELLOW, COLOR_BLACK);
        init_pair(PAIR_LOCAL, COLOR_CYAN, COLOR_BLACK);
        init_pair(PAIR_SERVER, COLOR_MAGENTA, COLOR_BLACK);
        init_pair(PAIR_INFO, COLOR_GREEN, COLOR_BLACK);
    }
    return 0;
}

void ui_cleanup(void) {
    if (g_ui_active) {
        endwin();
        g_ui_active = 0;
    }
}

/**
 * @brief Compare deux entrees : dossiers d'abord, puis ordre alphabetique.
 * @param a Premiere entree.
 * @param b Seconde entree.
 * @return Valeur negative, nulle ou positive comme strcmp.
 */
static int compare_entries(const void *a, const void *b) {
    const cli_entry_t *first = a;
    const cli_entry_t *second = b;
    int first_dir = first->type == entry_dir;
    int second_dir = second->type == entry_dir;

    if (first_dir != second_dir) {
        return second_dir - first_dir;
    }
    return strcmp(first->name, second->name);
}

/**
 * @brief Lit un dossier local (sans . ni ..), dossiers d'abord.
 * @param path Dossier a lire.
 * @param entries Tableau alloue en sortie (a liberer avec cli_free_entries).
 * @param count Nombre d'entrees en sortie.
 * @return 0 si OK, -1 si erreur.
 */
static int load_local(const char *path, cli_entry_t **entries,
                      uint32_t *count) {
    DIR *dir = opendir(path);
    struct dirent *ent;
    cli_entry_t *list = NULL;
    uint32_t used = 0;
    uint32_t capacity = 0;

    *entries = NULL;
    *count = 0;
    if (dir == NULL) {
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        char full[UI_PATH_MAX + 512];
        struct stat st;

        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        if (snprintf(full, sizeof(full), "%s/%s", path, ent->d_name)
                >= (int)sizeof(full)
            || stat(full, &st) != 0) {
            continue;
        }
        if (used == capacity) {
            cli_entry_t *grown;

            capacity = capacity == 0 ? 32u : capacity * 2u;
            grown = realloc(list, capacity * sizeof(*list));
            if (grown == NULL) {
                cli_free_entries(list, used);
                closedir(dir);
                return -1;
            }
            list = grown;
        }
        list[used].name = strdup(ent->d_name);
        if (list[used].name == NULL) {
            cli_free_entries(list, used);
            closedir(dir);
            return -1;
        }
        list[used].type = S_ISDIR(st.st_mode) ? entry_dir : entry_file;
        list[used].size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
        ++used;
    }
    closedir(dir);
    *entries = list;
    *count = used;
    return 0;
}

/**
 * @brief Indique si le panneau peut remonter d'un niveau.
 * @param p Panneau.
 * @return 1 si un dossier parent existe, 0 a la racine.
 */
static int has_parent(const panel_t *p) {
    return p->is_local ? strcmp(p->path, "/") != 0 : p->path[0] != '\0';
}

/**
 * @brief Nombre de lignes affichables (entrees plus la ligne "..").
 * @param p Panneau.
 * @return Nombre de lignes.
 */
static int row_count(const panel_t *p) {
    return (int)p->count + has_parent(p);
}

/**
 * @brief Retourne l'entree d'une ligne, ou NULL pour la ligne "..".
 * @param p Panneau.
 * @param row Numero de ligne.
 * @return Entree, ou NULL pour le dossier parent.
 */
static const cli_entry_t *row_entry(const panel_t *p, int row) {
    if (has_parent(p)) {
        if (row == 0) {
            return NULL;
        }
        --row;
    }
    return &p->entries[row];
}

/**
 * @brief Remplace un chemin par celui de son dossier parent.
 * @param path Chemin modifie sur place.
 * @param is_local 1 pour un chemin absolu local, 0 pour un chemin serveur.
 */
static void path_parent(char *path, int is_local) {
    char *slash = strrchr(path, '/');

    if (slash == NULL) {
        path[0] = '\0';
    } else if (slash == path) {
        path[is_local ? 1 : 0] = '\0';
    } else {
        *slash = '\0';
    }
}

/**
 * @brief Concatene un dossier et un nom.
 * @param dst Destination.
 * @param size Taille de la destination.
 * @param base Dossier ("" pour la racine du serveur).
 * @param name Nom de l'entree.
 * @return 0 si OK, -1 si le resultat est trop long.
 */
static int path_join(char *dst, size_t size, const char *base,
                     const char *name) {
    int len;

    if (base[0] == '\0') {
        len = snprintf(dst, size, "%s", name);
    } else if (strcmp(base, "/") == 0) {
        len = snprintf(dst, size, "/%s", name);
    } else {
        len = snprintf(dst, size, "%s/%s", base, name);
    }
    return (len < 0 || (size_t)len >= size) ? -1 : 0;
}

/**
 * @brief Charge le contenu d'un dossier dans un panneau.
 *
 * Le panneau n'est modifie qu'en cas de succes.
 *
 * @param p Panneau.
 * @param sock Socket du serveur (utilisee pour le panneau serveur).
 * @param new_path Nouveau dossier (ne doit pas pointer dans p->path).
 * @param message Message d'etat mis a jour en cas de refus.
 * @return 0 si OK, 1 si refuse (panneau inchange), -1 si connexion perdue.
 */
static int panel_load(panel_t *p, int sock, const char *new_path,
                      const char **message) {
    cli_entry_t *entries = NULL;
    uint32_t count = 0;
    int rc;

    if (p->is_local) {
        if (load_local(new_path, &entries, &count) != 0) {
            *message = "Dossier local inaccessible";
            return 1;
        }
    } else {
        if (strlen(new_path) > PROTO_MAX_PATH_LEN) {
            *message = "Chemin trop long";
            return 1;
        }
        rc = cli_list(sock, new_path, &entries, &count);
        if (rc > 0) {
            *message = "Dossier refuse par le serveur";
            return 1;
        }
        if (rc < 0) {
            return -1;
        }
    }
    if (count > 1) {
        qsort(entries, count, sizeof(*entries), compare_entries);
    }
    cli_free_entries(p->entries, p->count);
    p->entries = entries;
    p->count = count;
    snprintf(p->path, sizeof(p->path), "%s", new_path);
    p->cursor = 0;
    p->top = 0;
    return 0;
}

/**
 * @brief Ouvre l'element sous le curseur (dossier ou ligne "..").
 * @param p Panneau actif.
 * @param sock Socket du serveur.
 * @param message Message d'etat.
 * @return 0 si OK ou refuse, -1 si connexion perdue.
 */
static int panel_activate(panel_t *p, int sock, const char **message) {
    char next[UI_PATH_MAX];
    const cli_entry_t *entry = row_entry(p, p->cursor);
    int rc;

    if (entry == NULL) {
        snprintf(next, sizeof(next), "%s", p->path);
        path_parent(next, p->is_local);
    } else if (entry->type == entry_dir) {
        if (path_join(next, sizeof(next), p->path, entry->name) != 0) {
            *message = "Chemin trop long";
            return 0;
        }
    } else {
        *message = "Fichier : les actions arrivent bientot";
        return 0;
    }
    rc = panel_load(p, sock, next, message);
    return rc < 0 ? -1 : 0;
}

/**
 * @brief Remonte d'un dossier dans le panneau.
 * @param p Panneau actif.
 * @param sock Socket du serveur.
 * @param message Message d'etat.
 * @return 0 si OK ou refuse, -1 si connexion perdue.
 */
static int panel_go_parent(panel_t *p, int sock, const char **message) {
    char next[UI_PATH_MAX];
    int rc;

    if (!has_parent(p)) {
        *message = "Deja a la racine";
        return 0;
    }
    snprintf(next, sizeof(next), "%s", p->path);
    path_parent(next, p->is_local);
    rc = panel_load(p, sock, next, message);
    return rc < 0 ? -1 : 0;
}

/**
 * @brief Garde le curseur dans la liste et la ligne selectionnee visible.
 * @param p Panneau.
 * @param rows Nombre de lignes visibles.
 */
static void panel_scroll(panel_t *p, int rows) {
    int total = row_count(p);

    if (p->cursor >= total) {
        p->cursor = total - 1;
    }
    if (p->cursor < 0) {
        p->cursor = 0;
    }
    if (p->cursor < p->top) {
        p->top = p->cursor;
    }
    if (p->cursor >= p->top + rows) {
        p->top = p->cursor - rows + 1;
    }
    if (p->top < 0) {
        p->top = 0;
    }
}

/**
 * @brief Formate une taille en octets de facon lisible.
 * @param size Taille en octets.
 * @param buf Destination.
 * @param len Taille de la destination.
 */
static void format_size(uint64_t size, char *buf, size_t len) {
    if (size < 1024u) {
        snprintf(buf, len, "%lluB", (unsigned long long)size);
    } else if (size < 1024u * 1024u) {
        snprintf(buf, len, "%lluK", (unsigned long long)(size / 1024u));
    } else if (size < 1024u * 1024u * 1024u) {
        snprintf(buf, len, "%.1fM", (double)size / (1024.0 * 1024.0));
    } else {
        snprintf(buf, len, "%.1fG",
                 (double)size / (1024.0 * 1024.0 * 1024.0));
    }
}

/**
 * @brief Dessine un panneau dans sa fenetre.
 * @param win Fenetre cible.
 * @param title Titre du panneau.
 * @param p Etat du panneau.
 * @param active 1 si le panneau a le focus.
 * @param pair Paire de couleurs du cadre.
 */
static void draw_panel(WINDOW *win, const char *title, const panel_t *p,
                       int active, int pair) {
    int height = getmaxy(win);
    int width = getmaxx(win);
    int name_width = width - 16;
    int rows = height - 4;
    int total = row_count(p);
    char size_text[32];

    werase(win);
    wattron(win, color(pair) | (active ? A_BOLD : 0));
    box(win, 0, 0);
    mvwprintw(win, 0, 2, " %s%s ", active ? "> " : "", title);
    wattroff(win, color(pair) | A_BOLD);
    mvwprintw(win, 1, 2, "%.*s", width - 4, p->path[0] == '\0' ? "/" : p->path);
    for (int i=0; i<rows && p->top + i < total; ++i) {
        int row = p->top + i;
        const cli_entry_t *entry = row_entry(p, row);
        int is_dir = entry == NULL || entry->type == entry_dir;
        int attr = row == p->cursor ? (active ? A_REVERSE : A_UNDERLINE) : 0;

        size_text[0] = '\0';
        if (!is_dir) {
            format_size(entry->size, size_text, sizeof(size_text));
        }
        wattron(win, attr | (is_dir ? A_BOLD : 0));
        mvwprintw(win, 2 + i, 2, "[%c] %-*.*s %6s", is_dir ? 'D' : 'F',
                  name_width, name_width, entry != NULL ? entry->name : "..",
                  size_text);
        wattroff(win, attr | A_BOLD);
    }
    mvwprintw(win, height - 2, 2, "%u element(s)", (unsigned int)p->count);
    if (total > rows) {
        wprintw(win, "  (%d/%d)", p->cursor + 1, total);
    }
}

/**
 * @brief Redessine tout l'ecran (bannieres, deux panneaux, aide, message).
 * @param opts Options du client.
 * @param panels Les deux panneaux (local puis serveur).
 * @param active Indice du panneau actif.
 * @param message Message d'etat.
 */
static void draw_screen(const cli_options_t *opts, const panel_t *panels,
                        int active, const char *message) {
    int half = COLS / 2;
    int panel_height = LINES - 4;
    WINDOW *left;
    WINDOW *right;

    erase();
    if (LINES < UI_MIN_ROWS || COLS < UI_MIN_COLS) {
        mvprintw(0, 0, "Terminal trop petit (minimum %dx%d)", UI_MIN_COLS,
                 UI_MIN_ROWS);
        refresh();
        return;
    }
    attron(A_BOLD | color(PAIR_TITLE));
    mvprintw(0, (COLS - 16) / 2, "LP25 SERVEUR FTP");
    attroff(A_BOLD | color(PAIR_TITLE));
    mvprintw(1, 1, "SERVEUR : %s:%d   MODE : %s", opts->server, opts->port,
             opts->compress ? "COMPRESSE" : "BRUT");
    mvprintw(LINES - 2, 1,
             "[Fleches] naviguer [Entree] ouvrir [Retour] parent [Tab] panneau"
             " [Q] quitter");
    attron(color(PAIR_INFO));
    mvprintw(LINES - 1, 1, "> %.*s", COLS - 4, message);
    attroff(color(PAIR_INFO));
    left = newwin(panel_height, half, 2, 0);
    right = newwin(panel_height, COLS - half, 2, half);
    wnoutrefresh(stdscr);
    if (left != NULL) {
        draw_panel(left, "MACHINE LOCALE", &panels[0], active == 0, PAIR_LOCAL);
        wnoutrefresh(left);
    }
    if (right != NULL) {
        draw_panel(right, "SERVEUR", &panels[1], active == 1, PAIR_SERVER);
        wnoutrefresh(right);
    }
    doupdate();
    if (left != NULL) {
        delwin(left);
    }
    if (right != NULL) {
        delwin(right);
    }
}

/**
 * @brief Libere les listes des deux panneaux.
 * @param panels Les deux panneaux.
 */
static void free_panels(panel_t *panels) {
    for (int i=0; i<2; ++i) {
        cli_free_entries(panels[i].entries, panels[i].count);
        panels[i].entries = NULL;
        panels[i].count = 0;
    }
}

/**
 * @brief Traite une touche de navigation sur le panneau actif.
 * @param panels Les deux panneaux.
 * @param active Indice du panneau actif (modifie par Tab).
 * @param key Touche lue.
 * @param sock Socket du serveur.
 * @param message Message d'etat.
 * @param visible Nombre de lignes visibles par panneau.
 * @return 0 si OK, -1 si la connexion au serveur est perdue.
 */
static int handle_key(panel_t *panels, int *active, int key, int sock,
                      const char **message, int visible) {
    panel_t *p = &panels[*active];
    int rc = 0;

    switch (key) {
    case KEY_UP:
        --p->cursor;
        break;
    case KEY_DOWN:
        ++p->cursor;
        break;
    case KEY_PPAGE:
        p->cursor -= visible;
        break;
    case KEY_NPAGE:
        p->cursor += visible;
        break;
    case KEY_HOME:
        p->cursor = 0;
        break;
    case KEY_END:
        p->cursor = row_count(p) - 1;
        break;
    case '\t':
        *active = 1 - *active;
        break;
    case '\n':
    case '\r':
    case KEY_ENTER:
        rc = panel_activate(p, sock, message);
        break;
    case KEY_LEFT:
    case KEY_BACKSPACE:
    case 127:
    case 8:
        rc = panel_go_parent(p, sock, message);
        break;
    default:
        break;
    }
    for (int i=0; i<2; ++i) {
        panel_scroll(&panels[i], visible);
    }
    return rc;
}

int ui_run_arcade_menu(int sock, const cli_options_t *opts) {
    panel_t panels[2];
    char start[UI_PATH_MAX];
    const char *message = "Pret : fleches, Entree, Tab, Q pour quitter";
    int active = 0;
    int done = 0;
    int lost = 0;
    int key;

    if (opts == NULL || getcwd(start, sizeof(start)) == NULL) {
        return -1;
    }
    memset(panels, 0, sizeof(panels));
    panels[0].is_local = 1;
    panels[1].is_local = 0;
    (void)panel_load(&panels[0], sock, start, &message);
    if (panels[0].path[0] == '\0') {
        snprintf(panels[0].path, sizeof(panels[0].path), "%s", start);
    }
    if (panel_load(&panels[1], sock, "", &message) < 0) {
        fprintf(stderr, "Listing du serveur impossible\n");
        free_panels(panels);
        return -1;
    }
    if (ui_init() != 0) {
        ui_cleanup();
        free_panels(panels);
        return -1;
    }
    draw_screen(opts, panels, active, message);
    while (!g_stop && !done && !lost) {
        int visible = LINES - UI_CHROME_ROWS;

        key = getch();
        if (key == ERR) {
            continue;
        }
        if (visible < 1) {
            visible = 1;
        }
        if (key == 'q' || key == 'Q') {
            done = 1;
            continue;
        }
        if (key == KEY_RESIZE) {
            clear();
        } else if (handle_key(panels, &active, key, sock, &message,
                              visible) < 0) {
            lost = 1;
            continue;
        }
        draw_screen(opts, panels, active, message);
    }
    ui_cleanup();
    free_panels(panels);
    if (lost) {
        fprintf(stderr, "Connexion au serveur perdue\n");
        return -1;
    }
    return 0;
}
