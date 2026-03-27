/*
 * Mini Notepad++ - Konsol Tabanli Metin Editoru
 * Kocaeli Universitesi - Programlama Laboratuvari II - Proje 1
 */

#define _XOPEN_SOURCE 700
#include <locale.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>

/* Windows icin eksik olan scandir ve alphasort fonksiyonlarinin onarimi */
#ifdef _WIN32
static int scandir(const char *dirp, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **)) {
    DIR *d = opendir(dirp);
    if (!d) return -1;
    struct dirent *dir, **nl = NULL;
    int n = 0, cap = 32;
    nl = (struct dirent **)malloc(cap * sizeof(*nl));
    while ((dir = readdir(d)) != NULL) {
        if (filter && !filter(dir)) continue;
        if (n >= cap) { cap *= 2; nl = (struct dirent **)realloc(nl, cap * sizeof(*nl)); }
        nl[n] = (struct dirent *)malloc(sizeof(struct dirent));
        memcpy(nl[n], dir, sizeof(struct dirent));
        n++;
    }
    closedir(d);
    *namelist = nl;
    return n;
}
#define alphasort NULL
#endif

/* ═══════════════════════════════════════════════════════════
   SABITLER
   ═══════════════════════════════════════════════════════════ */
#define MAX_LINES        4096
#define MAX_LINE_LEN     1024
#define MAX_PATH_LEN     512
#define MAX_FILENAME_LEN 256
#define UNDO_STACK_SIZE  512
#define TOOLBOX_ROWS     2

/* Renk ciftleri */
#define CP_NORMAL   1
#define CP_TOOLBOX  2
#define CP_STATUS   3
#define CP_SELECT   4
#define CP_SEARCH   5
#define CP_LINENO   6
#define CP_TITLE    7
#define CP_DIALOG   8

/* ═══════════════════════════════════════════════════════════
   VERI YAPILARI
   ═══════════════════════════════════════════════════════════ */

typedef struct {
    wchar_t *buf;
    int      len;
    int      cap;
} Line;

typedef enum {
    UNDO_INS_CHAR,
    UNDO_DEL_CHAR,
    UNDO_INS_LINE,
    UNDO_DEL_LINE,
    UNDO_REPL_LINE
} UndoType;

typedef struct {
    UndoType type;
    int      row, col;
    wchar_t  ch;
    wchar_t  saved[MAX_LINE_LEN];
    int      saved_len;
} UndoRec;

typedef struct {
    Line      lines[MAX_LINES];
    int       num_lines;
    int       cur_row, cur_col;
    int       scr_row, scr_col;
    int       sel_sr, sel_sc;
    int       sel_er, sel_ec;
    int       selecting;
    wchar_t   clipboard[MAX_LINE_LEN * 32];
    UndoRec   undo[UNDO_STACK_SIZE];
    int       undo_top;
    char      filepath[MAX_PATH_LEN];
    int       modified;
    wchar_t   search_term[MAX_LINE_LEN];
    wchar_t   replace_with[MAX_LINE_LEN];
    int       search_on;
    int       goto_on;
    int       match_r[MAX_LINES * 8];
    int       match_c[MAX_LINES * 8];
    int       match_n;
    int       match_cur;
} Editor;

static Editor E;
static WINDOW *W_TOOL = NULL;
static WINDOW *W_EDIT = NULL;
static WINDOW *W_STAT = NULL;

/* ═══════════════════════════════════════════════════════════
   SATIR YARDIMCILARI
   ═══════════════════════════════════════════════════════════ */
static void line_init(Line *l) {
    l->cap = 64;
    l->buf = (wchar_t *)calloc(l->cap, sizeof(wchar_t));
    l->len = 0;
}

static void line_grow(Line *l, int need) {
    while (l->cap <= need + 1) {
        l->cap *= 2;
        l->buf = (wchar_t *)realloc(l->buf, l->cap * sizeof(wchar_t));
    }
}

static void line_ins(Line *l, int pos, wchar_t ch) {
    line_grow(l, l->len + 1);
    memmove(l->buf + pos + 1, l->buf + pos,
            (l->len - pos) * sizeof(wchar_t));
    l->buf[pos] = ch;
    l->len++;
    l->buf[l->len] = L'\0';
}

static void line_del(Line *l, int pos) {
    if (pos < 0 || pos >= l->len) return;
    memmove(l->buf + pos, l->buf + pos + 1,
            (l->len - pos - 1) * sizeof(wchar_t));
    l->len--;
    l->buf[l->len] = L'\0';
}

static void line_free(Line *l) {
    free(l->buf);
    l->buf = NULL;
    l->len = l->cap = 0;
}

static void line_copy(Line *dst, const Line *src) {
    line_grow(dst, src->len);
    wmemcpy(dst->buf, src->buf, src->len + 1);
    dst->len = src->len;
}

/* ═══════════════════════════════════════════════════════════
   GERI-AL (UNDO)
   ═══════════════════════════════════════════════════════════ */
static void undo_push(UndoType t, int row, int col, wchar_t ch) {
    if (E.undo_top >= UNDO_STACK_SIZE) {
        memmove(E.undo, E.undo + 1,
                (UNDO_STACK_SIZE - 1) * sizeof(UndoRec));
        E.undo_top = UNDO_STACK_SIZE - 1;
    }
    UndoRec *r = &E.undo[E.undo_top++];
    r->type = t; r->row = row; r->col = col; r->ch = ch;
    
    /* MUTHIS OPTIMIZASYON: Sadece satir silme/degistirme isleminde yedek al.
       Tek tek harf yazarken tum satiri kopyalamak programi dondurur! */
    if (t == UNDO_REPL_LINE || t == UNDO_DEL_LINE) {
        wcsncpy(r->saved, E.lines[row].buf, MAX_LINE_LEN - 1);
        r->saved[MAX_LINE_LEN - 1] = L'\0';
        r->saved_len = E.lines[row].len < MAX_LINE_LEN ? E.lines[row].len : MAX_LINE_LEN - 1;
    }
}

static void undo_apply(void) {
    if (E.undo_top <= 0) return;
    UndoRec *r = &E.undo[--E.undo_top];
    E.cur_row = r->row; E.cur_col = r->col;
    switch (r->type) {
        case UNDO_INS_CHAR:
            line_del(&E.lines[r->row], r->col);
            break;
        case UNDO_DEL_CHAR:
            line_ins(&E.lines[r->row], r->col, r->ch);
            break;
        case UNDO_INS_LINE:
            line_free(&E.lines[r->row]);
            memmove(&E.lines[r->row], &E.lines[r->row + 1],
                    (E.num_lines - r->row - 1) * sizeof(Line));
            E.num_lines--;
            break;
        case UNDO_DEL_LINE:
            memmove(&E.lines[r->row + 1], &E.lines[r->row],
                    (E.num_lines - r->row) * sizeof(Line));
            line_init(&E.lines[r->row]);
            E.num_lines++;
            /* fall through */
        case UNDO_REPL_LINE:
            wcsncpy(E.lines[r->row].buf, r->saved, MAX_LINE_LEN - 1);
            E.lines[r->row].len = r->saved_len;
            E.lines[r->row].buf[r->saved_len] = L'\0';
            break;
    }
    E.modified = 1;
}

static void editor_init(void) {
    memset(&E, 0, sizeof(E));
    for (int i = 0; i < MAX_LINES; i++) line_init(&E.lines[i]);
    E.num_lines = 1;
    E.sel_sr = E.sel_er = -1;
}

static void colors_setup(void) {
    start_color();
    use_default_colors();
    init_pair(CP_NORMAL,  COLOR_WHITE,  -1);
    init_pair(CP_TOOLBOX, COLOR_BLACK,  COLOR_YELLOW);
    init_pair(CP_STATUS,  COLOR_BLACK,  COLOR_CYAN);
    init_pair(CP_SELECT,  COLOR_BLACK,  COLOR_YELLOW);
    init_pair(CP_SEARCH,  COLOR_WHITE,  COLOR_BLUE);
    init_pair(CP_LINENO,  COLOR_CYAN,   -1);
    init_pair(CP_TITLE,   COLOR_BLACK,  COLOR_WHITE);
    init_pair(CP_DIALOG,  COLOR_WHITE,  COLOR_RED);
}

static void windows_make(void) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    if (W_TOOL) delwin(W_TOOL);
    if (W_EDIT) delwin(W_EDIT);
    if (W_STAT) delwin(W_STAT);
    W_TOOL = newwin(TOOLBOX_ROWS,            cols, 0,              0);
    W_EDIT = newwin(rows - TOOLBOX_ROWS - 1, cols, TOOLBOX_ROWS,  0);
    W_STAT = newwin(1,                       cols, rows - 1,      0);
    keypad(W_EDIT, TRUE);
}

static void draw_toolbox(void) {
    int cols = getmaxx(W_TOOL);
    wbkgd(W_TOOL, COLOR_PAIR(CP_TOOLBOX));
    werase(W_TOOL);

    wattron(W_TOOL, COLOR_PAIR(CP_TITLE) | A_BOLD);
    mvwprintw(W_TOOL, 0, 0, " Mini Notepad++ ");
    wattroff(W_TOOL, COLOR_PAIR(CP_TITLE) | A_BOLD);

    const char *items[] = {
        "[DOSYA ISLEMLERI]",
        "Ac(Ctrl-O)", "Kaydet(Ctrl-S)", "F.Kaydet(Ctrl-A)",
        "Ara(Ctrl-F)", "Git(Ctrl-G)", "Degistir(Ctrl-R)",
        "Kopyala(Ctrl-C)", "Kes(Ctrl-X)", "Yapistir(Ctrl-V)",
        "GeriAl(Ctrl-Z)", "Sec(Shift-Yon)", "Kel.Sec(Ctrl-W)",
        "Cikis(ESC)", NULL
    };

    wattron(W_TOOL, COLOR_PAIR(CP_TOOLBOX));
    int x = 0, row = 1;
    for (int i = 0; items[i] && row < TOOLBOX_ROWS; i++) {
        int w = (int)strlen(items[i]) + 2;
        if (x + w > cols - 1) { x = 0; row++; }
        if (row >= TOOLBOX_ROWS) break;
        mvwprintw(W_TOOL, row, x, " %s ", items[i]);
        x += w;
    }
    wattroff(W_TOOL, COLOR_PAIR(CP_TOOLBOX));
    wnoutrefresh(W_TOOL);
}

static void draw_status(const char *msg) {
    int cols = getmaxx(W_STAT);
    wbkgd(W_STAT, COLOR_PAIR(CP_STATUS));
    werase(W_STAT);
    wattron(W_STAT, COLOR_PAIR(CP_STATUS) | A_BOLD);
    char left[256];
    snprintf(left, sizeof(left), " %s%s  Sat:%d  Sut:%d  ",
             E.filepath[0] ? E.filepath : "[yeni dosya]",
             E.modified ? " [*]" : "",
             E.cur_row + 1, E.cur_col + 1);
    mvwprintw(W_STAT, 0, 0, "%-*s", cols - 1, left);
    if (msg && msg[0]) {
        int mlen = (int)strlen(msg) + 2;
        if (cols - mlen > (int)strlen(left))
            mvwprintw(W_STAT, 0, cols - mlen, "[%s]", msg);
    }
    wattroff(W_STAT, A_BOLD);
    wnoutrefresh(W_STAT);
}

static void search_all(void) {
    E.match_n = 0;
    int tlen = (int)wcslen(E.search_term);
    if (tlen == 0) return;
    for (int r = 0; r < E.num_lines; r++) {
        wchar_t *p = E.lines[r].buf;
        while ((p = wcsstr(p, E.search_term)) != NULL) {
            if (E.match_n < (int)(sizeof(E.match_r)/sizeof(int))) {
                E.match_r[E.match_n] = r;
                E.match_c[E.match_n] = (int)(p - E.lines[r].buf);
                E.match_n++;
            }
            p += tlen;
        }
    }
}

static int in_search(int row, int col) {
    if (!E.search_on) return 0;
    int tlen = (int)wcslen(E.search_term);
    for (int i = 0; i < E.match_n; i++)
        if (E.match_r[i] == row && col >= E.match_c[i] && col < E.match_c[i] + tlen)
            return 1;
    return 0;
}

static int sel_ok(void)  { return E.sel_sr >= 0 && E.sel_er >= 0; }

static int in_sel(int row, int col) {
    if (!sel_ok()) return 0;
    int sr = E.sel_sr, sc = E.sel_sc, er = E.sel_er, ec = E.sel_ec;
    if (sr > er || (sr == er && sc > ec)) {
        int t; t=sr;sr=er;er=t; t=sc;sc=ec;ec=t;
    }
    if (row < sr || row > er) return 0;
    if (row == sr && col < sc) return 0;
    if (row == er && col >= ec) return 0;
    return 1;
}

static void sel_clear(void) {
    E.sel_sr = E.sel_er = -1;
    E.sel_sc = E.sel_ec = 0;
    E.selecting = 0;
}

static void sel_update_start(void) {
    if (!E.selecting) {
        E.selecting = 1;
        E.sel_sr = E.cur_row; E.sel_sc = E.cur_col;
    }
}

static void sel_update_end(void) {
    E.sel_er = E.cur_row; E.sel_ec = E.cur_col;
}

static void draw_editor(void) {
    int rows, cols;
    getmaxyx(W_EDIT, rows, cols);
    werase(W_EDIT);
    const int LNW = 5; 
    for (int r = 0; r < rows; r++) {
        int br = r + E.scr_row;
        if (br >= E.num_lines) break;

        wattron(W_EDIT, COLOR_PAIR(CP_LINENO));
        mvwprintw(W_EDIT, r, 0, "%3d: ", br + 1);
        wattroff(W_EDIT, COLOR_PAIR(CP_LINENO));

        Line *l = &E.lines[br];
        int x = LNW;

        for (int c = E.scr_col; c < l->len && x < cols; c++, x++) {
            int issel = in_sel(br, c);
            int issrch = in_search(br, c);

            attr_t attr = WA_NORMAL;
            short pair = CP_NORMAL;

            if (issel)       { attr = A_BOLD; pair = CP_SELECT; }
            else if (issrch) { pair = CP_SEARCH; }

            wchar_t ws[2] = { l->buf[c], L'\0' };
            cchar_t cc;
            setcchar(&cc, ws, attr, pair, NULL);
            mvwadd_wch(W_EDIT, r, x, &cc);
        }
    }
    int sr = E.cur_row - E.scr_row;
    int sc = LNW + (E.cur_col - E.scr_col);
    if (sr >= 0 && sr < rows && sc >= LNW && sc < cols)
        wmove(W_EDIT, sr, sc);
    wnoutrefresh(W_EDIT);
}

static void scroll_fix(void) {
    int rows, cols;
    getmaxyx(W_EDIT, rows, cols);
    const int LNW = 5;
    int tw = cols - LNW;
    if (E.cur_row < E.scr_row) E.scr_row = E.cur_row;
    if (E.cur_row >= E.scr_row + rows) E.scr_row = E.cur_row - rows + 1;
    if (E.cur_col < E.scr_col) E.scr_col = E.cur_col;
    if (E.cur_col >= E.scr_col + tw) E.scr_col = E.cur_col - tw + 1;
}

static void prompt_get(const char *lbl, wchar_t *out, int maxlen) {
    int rows, cols;
    getmaxyx(W_EDIT, rows, cols);
    int pr = rows - 2;
    wattron(W_EDIT, COLOR_PAIR(CP_STATUS) | A_BOLD);
    mvwprintw(W_EDIT, pr, 0, "%-*s", cols, "");
    mvwprintw(W_EDIT, pr, 1, "%s ", lbl);
    wattroff(W_EDIT, A_BOLD);
    wrefresh(W_EDIT);
    int llen = (int)strlen(lbl) + 2;
    int pos  = 0;
    out[0]   = L'\0';
    while (1) {
        wattron(W_EDIT, COLOR_PAIR(CP_STATUS));
        mvwprintw(W_EDIT, pr, llen, "%-*ls", cols - llen - 1, out);
        wattroff(W_EDIT, COLOR_PAIR(CP_STATUS));
        wmove(W_EDIT, pr, llen + pos);
        wrefresh(W_EDIT);
        wint_t wc;
        wget_wch(W_EDIT, &wc);
        if (wc == L'\n' || wc == KEY_ENTER) break;
        if (wc == 27) { out[0] = L'\0'; break; }
        if (wc == KEY_BACKSPACE || wc == 127 || wc == 8) {
            if (pos > 0) { pos--; out[pos] = L'\0'; }
        } else if (pos < maxlen - 1) {
            out[pos++] = (wchar_t)wc;
            out[pos]   = L'\0';
        }
    }
}

static int prompt_yn(const char *msg) {
    int rows, cols;
    getmaxyx(W_EDIT, rows, cols);
    int pr = rows - 2;
    wattron(W_EDIT, COLOR_PAIR(CP_DIALOG) | A_BOLD);
    mvwprintw(W_EDIT, pr, 0, "%-*s", cols, "");
    mvwprintw(W_EDIT, pr, 1, "%s (y/n): ", msg);
    wattroff(W_EDIT, A_BOLD);
    wrefresh(W_EDIT);
    wint_t ch; wget_wch(W_EDIT, &ch);
    return (ch == L'e' || ch == L'E' || ch == L'y' || ch == L'Y');
}

typedef enum { FM_OPEN, FM_SAVE, FM_SAVEAS } FMMode;

static int file_manager(FMMode mode, char *out, int outsz) {
    char cwd[MAX_PATH_LEN];
    getcwd(cwd, sizeof(cwd));
    while (1) {
        struct dirent **nl = NULL;
        int n = scandir(cwd, &nl, NULL, alphasort);
        if (n < 0) return 0;

        int rows, cols;
        getmaxyx(W_EDIT, rows, cols);
        werase(W_EDIT);

        wattron(W_EDIT, COLOR_PAIR(CP_TOOLBOX) | A_BOLD);
        const char *ttl = mode == FM_OPEN ? " DOSYA AC " :
                          mode == FM_SAVE ? " DOSYA KAYDET " : " FARKLI KAYDET ";
        mvwprintw(W_EDIT, 0, 0, "%-*s", cols, ttl);
        wattroff(W_EDIT, A_BOLD);
        wattron(W_EDIT, COLOR_PAIR(CP_LINENO));
        mvwprintw(W_EDIT, 1, 1, "Dizin: %s", cwd);
        wattroff(W_EDIT, COLOR_PAIR(CP_LINENO));
        mvwprintw(W_EDIT, 2, 1, "Yukari/Asagi: sec | Sol: Geri | Sag/Enter: Ileri | ESC: iptal");

        int max_show = rows - 7;
        int sel = 0, offset = 0;

        while (1) {
            for (int i = 0; i < max_show && i + offset < n; i++) {
                int idx = i + offset;
                char full[MAX_PATH_LEN];
                snprintf(full, sizeof(full), "%s/%s", cwd, nl[idx]->d_name);
                struct stat st; stat(full, &st);
                int is_dir = S_ISDIR(st.st_mode);

                if (idx == sel) wattron(W_EDIT, A_REVERSE);
                mvwprintw(W_EDIT, 4 + i, 2, "%-*s", cols - 3, "");
                mvwprintw(W_EDIT, 4 + i, 2, "%s %s",
                          is_dir ? "[D]" : "   ", nl[idx]->d_name);
                if (idx == sel) wattroff(W_EDIT, A_REVERSE);
            }

            wattron(W_EDIT, COLOR_PAIR(CP_STATUS));
            mvwprintw(W_EDIT, rows - 2, 0, "%-*s", cols, "");
            mvwprintw(W_EDIT, rows - 2, 1, "Dosya adi: (Enter=sec/gir)");
            wattroff(W_EDIT, COLOR_PAIR(CP_STATUS));
            wrefresh(W_EDIT);

            wint_t ch;
            wget_wch(W_EDIT, &ch);

            if (ch == 27) { 
                for (int i = 0; i < n; i++) free(nl[i]);
                free(nl); return 0;
            } else if (ch == KEY_UP) {
                if (sel > 0) sel--;
                if (sel < offset) offset = sel;
            } else if (ch == KEY_DOWN) {
                if (sel < n - 1) sel++;
                if (sel >= offset + max_show) offset = sel - max_show + 1;
            } else if (ch == KEY_LEFT) {
                /* Geri (Sol Ok): Ust dizine cikma mantigi */
                char *slash = strrchr(cwd, '/');
                char *bslash = strrchr(cwd, '\\');
                char *last = (slash > bslash) ? slash : bslash;
                if (last && last > cwd) {
                    *last = '\0';
                    if (cwd[strlen(cwd)-1] == ':') strcat(cwd, "/");
                    for (int i = 0; i < n; i++) free(nl[i]);
                    free(nl); break; 
                }
            } else if (ch == KEY_RIGHT || ch == KEY_ENTER || ch == L'\n' || ch == L'\r') {
                char full[MAX_PATH_LEN];
                snprintf(full, sizeof(full), "%s/%s", cwd, nl[sel]->d_name);
                struct stat st; stat(full, &st);
                if (S_ISDIR(st.st_mode)) {
                    strncpy(cwd, full, sizeof(cwd) - 1);
                    for (int i = 0; i < n; i++) free(nl[i]);
                    free(nl); break; 
                } else {
                    snprintf(out, outsz, "%s", full);
                    for (int i = 0; i < n; i++) free(nl[i]);
                    free(nl); return 1;
                }
            } else if ((int)ch >= 32) {
                wchar_t typed[MAX_FILENAME_LEN] = { (wchar_t)ch, L'\0' };
                int tpos = 1;
                wattron(W_EDIT, COLOR_PAIR(CP_STATUS));
                mvwprintw(W_EDIT, rows - 2, 0, "%-*s", cols, "");
                mvwprintw(W_EDIT, rows - 2, 1, "Dosya adi: %lc", (wint_t)ch);
                wattroff(W_EDIT, COLOR_PAIR(CP_STATUS));

                while (1) {
                    wint_t tc; wget_wch(W_EDIT, &tc);
                    if (tc == L'\n' || tc == KEY_ENTER) break;
                    if (tc == 27) { tpos = 0; break; }
                    if ((tc == KEY_BACKSPACE || tc == 127 || tc == 8) && tpos > 0) {
                        typed[--tpos] = L'\0';
                    } else if (tpos < MAX_FILENAME_LEN - 1) {
                        typed[tpos++] = (wchar_t)tc;
                        typed[tpos]   = L'\0';
                    }
                    wattron(W_EDIT, COLOR_PAIR(CP_STATUS));
                    mvwprintw(W_EDIT, rows - 2, 1, "Dosya adi: %-*ls", cols - 12, typed);
                    wattroff(W_EDIT, COLOR_PAIR(CP_STATUS));
                    wrefresh(W_EDIT);
                }
                if (tpos > 0) {
                    snprintf(out, outsz, "%s/%ls", cwd, typed);
                    for (int i = 0; i < n; i++) free(nl[i]);
                    free(nl); return 1;
                }
            }
        }
    }
}

static void file_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    for (int i = 0; i < E.num_lines; i++) line_free(&E.lines[i]);
    for (int i = 0; i < MAX_LINES; i++) line_init(&E.lines[i]);
    E.num_lines = 0; E.cur_row = E.cur_col = 0;
    E.scr_row = E.scr_col = 0;

    int row = 0;
    wint_t wc;
    while ((wc = fgetwc(f)) != WEOF) {
        if ((wchar_t)wc == L'\r') continue;
        if ((wchar_t)wc == L'\n') {
            if (++row >= MAX_LINES) { row = MAX_LINES - 1; break; }
        } else {
            line_ins(&E.lines[row], E.lines[row].len, (wchar_t)wc);
        }
    }
    E.num_lines = row + 1;
    fclose(f);
    strncpy(E.filepath, path, MAX_PATH_LEN - 1);
    E.modified = 0;
}

static void file_save_to(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int r = 0; r < E.num_lines; r++) {
        for (int c = 0; c < E.lines[r].len; c++)
            fputwc(E.lines[r].buf[c], f);
        if (r < E.num_lines - 1) fputwc(L'\n', f);
    }
    fclose(f);
    strncpy(E.filepath, path, MAX_PATH_LEN - 1);
    E.modified = 0;
}

static void do_copy(int cut) {
    if (!sel_ok()) return;
    int sr=E.sel_sr, sc=E.sel_sc, er=E.sel_er, ec=E.sel_ec;
    if (sr>er||(sr==er&&sc>ec)){int t;t=sr;sr=er;er=t;t=sc;sc=ec;ec=t;}

    int bp = 0;
    int CB_MAX = (int)(sizeof(E.clipboard)/sizeof(wchar_t)) - 2;
    for (int r = sr; r <= er; r++) {
        int c0 = (r==sr)?sc:0;
        int c1 = (r==er)?ec:E.lines[r].len;
        for (int c = c0; c < c1 && bp < CB_MAX; c++)
            E.clipboard[bp++] = E.lines[r].buf[c];
        if (r < er && bp < CB_MAX) E.clipboard[bp++] = L'\n';
    }
    E.clipboard[bp] = L'\0';

    if (cut) {
        wchar_t before[MAX_LINE_LEN], after[MAX_LINE_LEN];
        int blen = sc < E.lines[sr].len ? sc : E.lines[sr].len;
        wmemcpy(before, E.lines[sr].buf, blen); before[blen] = L'\0';
        int alen = E.lines[er].len - ec;
        if (alen < 0) alen = 0;
        wmemcpy(after, E.lines[er].buf + ec, alen); after[alen] = L'\0';

        line_free(&E.lines[sr]); line_init(&E.lines[sr]);
        for (int i=0; before[i]; i++) line_ins(&E.lines[sr], E.lines[sr].len, before[i]);
        for (int i=0; after[i];  i++) line_ins(&E.lines[sr], E.lines[sr].len, after[i]);

        for (int i=sr+1; i<=er; i++) line_free(&E.lines[i]);
        memmove(&E.lines[sr+1], &E.lines[er+1],
                (E.num_lines - er - 1) * sizeof(Line));
        E.num_lines -= (er - sr);
        E.cur_row = sr; E.cur_col = sc;
        E.modified = 1;
    }
    sel_clear();
}

static void do_paste(void) {
    if (!wcslen(E.clipboard)) return;
    for (wchar_t *p = E.clipboard; *p; p++) {
        if (*p == L'\n') {
            int r = E.cur_row;
            if (E.num_lines >= MAX_LINES) continue;
            memmove(&E.lines[r+1], &E.lines[r],
                    (E.num_lines - r) * sizeof(Line));
            E.num_lines++;
            line_init(&E.lines[r+1]);
            for (int c = E.cur_col; c < E.lines[r].len; c++)
                line_ins(&E.lines[r+1], E.lines[r+1].len, E.lines[r].buf[c]);
            E.lines[r].len = E.cur_col;
            E.lines[r].buf[E.cur_col] = L'\0';
            E.cur_row++; E.cur_col = 0;
        } else {
            undo_push(UNDO_INS_CHAR, E.cur_row, E.cur_col, *p);
            line_ins(&E.lines[E.cur_row], E.cur_col, *p);
            E.cur_col++;
        }
    }
    E.modified = 1;
}

static void do_replace_all(void) {
    if (!wcslen(E.search_term)) return;
    int tlen = (int)wcslen(E.search_term);
    int rlen = (int)wcslen(E.replace_with);
    for (int r = 0; r < E.num_lines; r++) {
        wchar_t tmp[MAX_LINE_LEN * 2] = {0};
        int ti = 0;
        for (int c = 0; c < E.lines[r].len; ) {
            if (c + tlen <= E.lines[r].len &&
                wcsncmp(E.lines[r].buf + c, E.search_term, tlen) == 0) {
                wcsncpy(tmp + ti, E.replace_with, rlen);
                ti += rlen; c += tlen;
            } else {
                if (ti < (int)(sizeof(tmp)/sizeof(wchar_t)) - 1)
                    tmp[ti++] = E.lines[r].buf[c];
                c++;
            }
        }
        tmp[ti] = L'\0';
        line_free(&E.lines[r]); line_init(&E.lines[r]);
        for (int i = 0; tmp[i]; i++)
            line_ins(&E.lines[r], E.lines[r].len, tmp[i]);
    }
    E.modified = 1;
}

static void do_ins_char(wchar_t ch) {
    //undo_push(UNDO_INS_CHAR, E.cur_row, E.cur_col, ch);
    line_ins(&E.lines[E.cur_row], E.cur_col, ch);
    E.cur_col++;
    E.modified = 1;
}

static void do_enter(void) {
    int r = E.cur_row;
    if (E.num_lines >= MAX_LINES) return;
    undo_push(UNDO_INS_LINE, r, E.cur_col, L'\0');
    memmove(&E.lines[r+1], &E.lines[r],
            (E.num_lines - r) * sizeof(Line));
    E.num_lines++;
    line_init(&E.lines[r+1]);
    for (int c = E.cur_col; c < E.lines[r].len; c++)
        line_ins(&E.lines[r+1], E.lines[r+1].len, E.lines[r].buf[c]);
    E.lines[r].len = E.cur_col;
    E.lines[r].buf[E.cur_col] = L'\0';
    E.cur_row++; E.cur_col = 0;
    E.modified = 1;
}

static void do_backspace(void) {
    if (E.cur_col > 0) {
        E.cur_col--;
        undo_push(UNDO_DEL_CHAR, E.cur_row, E.cur_col,
                  E.lines[E.cur_row].buf[E.cur_col]);
        line_del(&E.lines[E.cur_row], E.cur_col);
        E.modified = 1;
    } else if (E.cur_row > 0) {
        int prev = E.cur_row - 1, prev_len = E.lines[prev].len;
        undo_push(UNDO_DEL_LINE, E.cur_row, 0, L'\0');
        for (int c = 0; c < E.lines[E.cur_row].len; c++)
            line_ins(&E.lines[prev], E.lines[prev].len, E.lines[E.cur_row].buf[c]);
        line_free(&E.lines[E.cur_row]);
        memmove(&E.lines[E.cur_row], &E.lines[E.cur_row+1],
                (E.num_lines - E.cur_row - 1) * sizeof(Line));
        E.num_lines--;
        E.cur_row = prev; E.cur_col = prev_len;
        E.modified = 1;
    }
}

static void do_backspace_word(void) {
    while (E.cur_col > 0 &&
           (E.lines[E.cur_row].buf[E.cur_col-1] == L' ' ||
            E.lines[E.cur_row].buf[E.cur_col-1] == L'\t'))
        do_backspace();
    while (E.cur_col > 0 &&
           E.lines[E.cur_row].buf[E.cur_col-1] != L' ' &&
           E.lines[E.cur_row].buf[E.cur_col-1] != L'\t')
        do_backspace();
}

static void clamp_col(void) {
    int mx = E.lines[E.cur_row].len;
    if (E.cur_col > mx) E.cur_col = mx;
}

static void move_word_r(void) {
    Line *l = &E.lines[E.cur_row];
    while (E.cur_col < l->len && l->buf[E.cur_col] != L' ') E.cur_col++;
    while (E.cur_col < l->len && l->buf[E.cur_col] == L' ') E.cur_col++;
}

static void move_word_l(void) {
    if (E.cur_col == 0) return;
    E.cur_col--;
    while (E.cur_col > 0 && E.lines[E.cur_row].buf[E.cur_col] == L' ') E.cur_col--;
    while (E.cur_col > 0 && E.lines[E.cur_row].buf[E.cur_col-1] != L' ') E.cur_col--;
}

static void save_prompt(char *msg, int msgsz) {
    if (E.filepath[0]) {
        file_save_to(E.filepath);
        snprintf(msg, msgsz, "Kaydedildi");
    } else {
        char path[MAX_PATH_LEN] = "";
        if (file_manager(FM_SAVE, path, sizeof(path))) {
            file_save_to(path);
            snprintf(msg, msgsz, "Kaydedildi: %s", path);
        }
    }
}
/*==================================
MAİN başlıyor
==================================*/
int main(void) {
    setlocale(LC_ALL, "");

    initscr();
    raw();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(1);
    colors_setup();
    windows_make();
    editor_init();

    char status_msg[256] = "";

    for (;;) {
        scroll_fix();
        draw_toolbox();
        draw_editor();
        draw_status(status_msg);
        doupdate();
        status_msg[0] = '\0';

        wint_t key;
        int ktype = wget_wch(W_EDIT, &key);

        if (ktype == OK) {
            switch ((int)key) {
                case 'o' & 0x1f: /* Ctrl+O: Dosya Ac */
                {
                    char p[MAX_PATH_LEN] = "";
                    if (file_manager(FM_OPEN, p, sizeof(p))) {
                        file_load(p);
                        snprintf(status_msg, sizeof(status_msg), "Acildi: %s", p);
                    }
                    break;
                }
                case 's' & 0x1f: /* Ctrl+S: Kaydet */
                    save_prompt(status_msg, sizeof(status_msg));
                    break;

                case 1: /* Ctrl+A: Farkli Kaydet */
                {
                    char p[MAX_PATH_LEN] = "";
                    if (file_manager(FM_SAVEAS, p, sizeof(p))) {
                        file_save_to(p);
                        snprintf(status_msg, sizeof(status_msg), "Farkli kaydedildi: %s", p);
                    }
                    break;
                }
                case 'f' & 0x1f: /* Ctrl+F: Ara */
                {
                    wchar_t t[MAX_LINE_LEN] = L"";
                    prompt_get("Ara:", t, MAX_LINE_LEN);
                    if (wcslen(t)) {
                        wcsncpy(E.search_term, t, MAX_LINE_LEN - 1);
                        E.search_on = 1; E.goto_on = 0;
                        search_all();
                        snprintf(status_msg, sizeof(status_msg),
                                 "%d esleme", E.match_n);
                    }
                    break;
                }
                case 'g' & 0x1f: /* Ctrl+G: Git ve Gezin */
                {
                    wchar_t t[MAX_LINE_LEN] = L"";
                    prompt_get("Git (kelime):", t, MAX_LINE_LEN);
                    if (wcslen(t)) {
                        wcsncpy(E.search_term, t, MAX_LINE_LEN - 1);
                        search_all();
                        if (E.match_n > 0) {
                            E.goto_on = 1; E.search_on = 1;
                            E.match_cur = 0;
                            E.cur_row = E.match_r[0];
                            E.cur_col = E.match_c[0];
                            snprintf(status_msg, sizeof(status_msg), "Esleme 1/%d (Sag/Sol ok ile gezin)", E.match_n);
                        } else {
                            snprintf(status_msg, sizeof(status_msg), "Eslesme bulunamadi!");
                        }
                    }
                    break;
                }
                case 'r' & 0x1f: /* Ctrl+R: Degistir */
                {
                    wchar_t from[MAX_LINE_LEN] = L"", to[MAX_LINE_LEN] = L"";
                    prompt_get("Degistir (eski):", from, MAX_LINE_LEN);
                    if (wcslen(from)) {
                        prompt_get("Degistir (yeni):", to, MAX_LINE_LEN);
                        wcsncpy(E.search_term,  from, MAX_LINE_LEN - 1);
                        wcsncpy(E.replace_with, to,   MAX_LINE_LEN - 1);
                        do_replace_all();
                        search_all();
                        snprintf(status_msg, sizeof(status_msg), "Degistirme tamam");
                    }
                    break;
                }
                case 'c' & 0x1f: /* Ctrl+C: Kopyala */
                    do_copy(0);
                    snprintf(status_msg, sizeof(status_msg), "Kopyalandi");
                    break;

                case 'x' & 0x1f: /* Ctrl+X: Kes */
                    do_copy(1);
                    snprintf(status_msg, sizeof(status_msg), "Kesildi");
                    break;

                case 'v' & 0x1f: /* Ctrl+V: Yapistir */
                    do_paste();
                    snprintf(status_msg, sizeof(status_msg), "Yapistirildi");
                    break;

                case 'z' & 0x1f: /* Ctrl+Z: Geri Al */
                    undo_apply();
                    snprintf(status_msg, sizeof(status_msg), "Geri alindi");
                    break;
                
                

                case 27: /* ESC */
                    if (E.search_on) {
                        E.search_on = E.goto_on = 0;
                        E.match_n = 0;
                    } else {
                        if (E.modified) {
                            if (prompt_yn("Kaydedilmemis degisiklik var. Kaydet?"))
                                save_prompt(status_msg, sizeof(status_msg));
                        }
                        goto done;
                    }
                    break;

                case '\n': case '\r':
                    sel_clear(); do_enter();
                    break;

               /* CTRL + Backspace (127) = Kelime Silme (Proje Isteri) */
                case 127: 
                case 23: /* (Ctrl+W de her ihtimale karsi kalsin) */
                    sel_clear(); do_backspace_word(); 
                    break;

                default:
                    if ((wchar_t)key >= 32 && (int)key != 127) {
                        sel_clear();
                        E.search_on = 0;
                        do_ins_char((wchar_t)key);
                    }
                    break;
            }
        } else if (ktype == KEY_CODE_YES) {
            switch ((int)key) {
                case KEY_BACKSPACE: /* Normal Backspace = Karakter Silme */
                    sel_clear(); do_backspace(); 
                    break;
                case KEY_UP:
                    if (E.cur_row > 0) { E.cur_row--; clamp_col(); }
                    break;
                case KEY_DOWN:
                    if (E.cur_row < E.num_lines - 1) { E.cur_row++; clamp_col(); }
                    break;
                case KEY_LEFT:
                    if (E.cur_col > 0) E.cur_col--;
                    else if (E.cur_row > 0) { E.cur_row--; E.cur_col = E.lines[E.cur_row].len; }
                    break;
                case KEY_RIGHT:
                    if (E.cur_col < E.lines[E.cur_row].len) E.cur_col++;
                    else if (E.cur_row < E.num_lines - 1) { E.cur_row++; E.cur_col = 0; }
                    break;

                /* CTRL + Yon = Karakter Secimi (Proje Isteri) */
#ifdef KEY_CTRLLEFT
                case KEY_CTRLLEFT:
#endif
                case 545:
                    sel_update_start();
                    if (E.cur_col > 0) E.cur_col--;
                    else if (E.cur_row > 0) { E.cur_row--; E.cur_col = E.lines[E.cur_row].len; }
                    sel_update_end();
                    break;
#ifdef KEY_CTRLRIGHT
                case KEY_CTRLRIGHT:
#endif
                case 560:
                    sel_update_start();
                    if (E.cur_col < E.lines[E.cur_row].len) E.cur_col++;
                    else if (E.cur_row < E.num_lines - 1) { E.cur_row++; E.cur_col = 0; }
                    sel_update_end();
                    break;
#ifdef KEY_CTRLUP
                case KEY_CTRLUP:
#endif
                case 566:
                    sel_update_start();
                    if (E.cur_row > 0) { E.cur_row--; clamp_col(); }
                    sel_update_end();
                    break;
#ifdef KEY_CTRLDOWN
                case KEY_CTRLDOWN:
#endif
                case 525:
                    sel_update_start();
                    if (E.cur_row < E.num_lines - 1) { E.cur_row++; clamp_col(); }
                    sel_update_end();
                    break;

                /* CTRL + SHIFT + Yon = Kelime Bazli Secim (Proje Isteri) */
                case 546: /* Ctrl+Shift+Left */
                    sel_update_start(); move_word_l(); sel_update_end();
                    break;
                case 561: /* Ctrl+Shift+Right */
                    sel_update_start(); move_word_r(); sel_update_end();
                    break;
                    if (E.cur_row < E.num_lines - 1) E.cur_row++; break;

                case KEY_HOME:
                    E.cur_col = 0; break;
                case KEY_END:
                    E.cur_col = E.lines[E.cur_row].len; break;
                case KEY_PPAGE:
                    { int r = getmaxy(W_EDIT);
                      E.cur_row -= r; if (E.cur_row < 0) E.cur_row = 0;
                      clamp_col(); }
                    break;
                case KEY_NPAGE:
                    { int r = getmaxy(W_EDIT);
                      E.cur_row += r;
                      if (E.cur_row >= E.num_lines) E.cur_row = E.num_lines - 1;
                      clamp_col(); }
                    break;
                case KEY_DC:
                    if (E.cur_col < E.lines[E.cur_row].len) {
                        undo_push(UNDO_DEL_CHAR, E.cur_row, E.cur_col,
                                  E.lines[E.cur_row].buf[E.cur_col]);
                        line_del(&E.lines[E.cur_row], E.cur_col);
                        E.modified = 1;
                    }
                    break;
                case KEY_ENTER:
                    sel_clear(); do_enter(); break;
                case KEY_RESIZE:
                    windows_make(); break;
                default:
                    break;
            }
        }
    }

done:
    delwin(W_TOOL);
    delwin(W_EDIT);
    delwin(W_STAT);
    endwin();
    for (int i = 0; i < E.num_lines; i++) line_free(&E.lines[i]);
    return 0;
}