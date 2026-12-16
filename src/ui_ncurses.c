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
#define PAIR_TITLE 1
#define PAIR_LOCAL 2
#define PAIR_SERVER 3
#define PAIR_INFO 4

static volatile sig_atomic_t g_stop = 0;
static int g_ui_active = 0;

static void on_sigint(int sig) {
    (void)sig;
    g_stop = 1;
}

static int color(int pair) {
    return has_colors() ? COLOR_PAIR(pair) : 0;
}

int ui_init(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) != 0) {
        return -1;
    }
    if (initscr() == NULL) {
        return -1;
    }
    g_ui_active = 1;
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

static int compare_entries(const void *a, const void *b) {
    const cli_entry_t *first = a;
    const cli_entry_t *second = b;

    if (first->type != second->type) {
        return (int)second->type - (int)first->type;
    }
    return strcmp(first->name, second->name);
}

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
    if (used > 1) {
        qsort(list, used, sizeof(*list), compare_entries);
    }
    *entries = list;
    *count = used;
    return 0;
}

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

static void draw_panel(WINDOW *win, const char *title, const char *path,
                       const cli_entry_t *entries, uint32_t count, int pair) {
    int height = getmaxy(win);
    int width = getmaxx(win);
    int name_width = width - 16;
    int rows = height - 4;
    char size_text[32];

    werase(win);
    wattron(win, color(pair));
    box(win, 0, 0);
    mvwprintw(win, 0, 2, " %s ", title);
    wattroff(win, color(pair));
    mvwprintw(win, 1, 2, "%.*s", width - 4, path);
    for (int i=0; i<rows && (uint32_t)i<count; ++i) {
        int is_dir = entries[i].type == entry_dir;

        format_size(entries[i].size, size_text, sizeof(size_text));
        if (is_dir) {
            wattron(win, A_BOLD);
        }
        mvwprintw(win, 2 + i, 2, "[%c] %-*.*s %6s", is_dir ? 'D' : 'F',
                  name_width, name_width, entries[i].name,
                  is_dir ? "" : size_text);
        if (is_dir) {
            wattroff(win, A_BOLD);
        }
    }
    mvwprintw(win, height - 2, 2, "%u element(s)%s", (unsigned int)count,
              count > (uint32_t)rows ? " - liste tronquee" : "");
}

static void draw_screen(const cli_options_t *opts, const char *local_path,
                        const cli_entry_t *local, uint32_t local_count,
                        const cli_entry_t *server, uint32_t server_count,
                        const char *message) {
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
    mvprintw(LINES - 2, 1, "[Q] quitter   [U] [Z] [D] [R] : a venir");
    attron(color(PAIR_INFO));
    mvprintw(LINES - 1, 1, "> %.*s", COLS - 4, message);
    attroff(color(PAIR_INFO));
    left = newwin(panel_height, half, 2, 0);
    right = newwin(panel_height, COLS - half, 2, half);
    wnoutrefresh(stdscr);
    if (left != NULL) {
        draw_panel(left, "MACHINE LOCALE", local_path, local, local_count,
                   PAIR_LOCAL);
        wnoutrefresh(left);
    }
    if (right != NULL) {
        draw_panel(right, "SERVEUR", "/", server, server_count, PAIR_SERVER);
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

int ui_run_arcade_menu(int sock, const cli_options_t *opts) {
    char cwd[UI_PATH_MAX];
    cli_entry_t *local = NULL;
    cli_entry_t *server = NULL;
    uint32_t local_count = 0;
    uint32_t server_count = 0;
    const char *message = "Apercu : la navigation au clavier arrive";
    int key;

    if (opts == NULL || getcwd(cwd, sizeof(cwd)) == NULL) {
        return -1;
    }
    if (load_local(cwd, &local, &local_count) != 0) {
        message = "Lecture du dossier local impossible";
    }
    if (cli_list(sock, "", &server, &server_count) != 0) {
        message = "Listing du serveur impossible";
        server = NULL;
        server_count = 0;
    } else if (server_count > 1) {
        qsort(server, server_count, sizeof(*server), compare_entries);
    }
    if (ui_init() != 0) {
        ui_cleanup();
        cli_free_entries(local, local_count);
        cli_free_entries(server, server_count);
        return -1;
    }
    draw_screen(opts, cwd, local, local_count, server, server_count, message);
    while (!g_stop) {
        key = getch();
        if (key == ERR) {
            continue;
        }
        if (key == 'q' || key == 'Q') {
            break;
        }
        draw_screen(opts, cwd, local, local_count, server, server_count,
                    message);
    }
    ui_cleanup();
    cli_free_entries(local, local_count);
    cli_free_entries(server, server_count);
    return 0;
}
