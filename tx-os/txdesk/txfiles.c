/*
 * txfiles - TX OS File Manager. Sidebar, file list, copy/cut/paste, rename, new folder/file,
 * and a real Trash (XDG trash spec: ~/.local/share/Trash). Usage: txfiles [folder | trash:]
 */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <cairo/cairo.h>
#include <cairo/cairo-xlib.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FONT "Roboto"
#define TB_H 56
#define SB_W 190
#define HDR_H 30
#define ROW_H 34
#define ST_H 28
#define RGB(cr, hex) cairo_set_source_rgb(cr, ((hex) >> 16 & 255) / 255.0, ((hex) >> 8 & 255) / 255.0, ((hex) & 255) / 255.0)

typedef struct { char name[256]; char *path, *orig, *tinfo; int dir; off_t size; time_t mtime; int sel; } Ent;
typedef struct { int x, y, w, h, id, arg; } Hit;
enum { H_BACK, H_FWD, H_UP, H_HOME, H_PATH, H_NEWDIR, H_EMPTY, H_PLACE, H_ROW, H_MENU, H_OK, H_CANCEL, H_TRACK };
enum { K_RENAME, K_NEWDIR, K_NEWFILE, K_PATH };
enum { C_DELPERM, C_EMPTY, C_NOAPP };
enum { M_OPEN, M_TERM, M_CUT, M_COPY, M_PASTE, M_RENAME, M_TRASH, M_NEWDIR, M_NEWFILE, M_RESTORE, M_DELPERM, M_EMPTY, M_SELALL };

static Display *dpy; static int scr, SW, SH, W = 880, H = 600;
static Window win; static XIC xic;
static Atom A_name, A_utf8, A_delete;
static volatile sig_atomic_t quit_flag;
static const char *home;
static Ent *ents; static int nents, capents;
static char cwd[PATH_MAX]; static int in_trash, show_hidden;
static char *hist[100]; static int hn, hpos;
static int anchor = -1, scroll_y;
static char *clipv[512]; static int nclip, clip_cut;
static char status[220];
static Hit hits[800]; static int nhits;
static char *jobq[64]; static int njq, jrun; static pid_t jpid;
/* dialogs / menu */
static int dlg_kind = -1, dlg_confirm = -1; static char dlg_text[300], dlg_title[100];
typedef struct { const char *label; int id; } MItem;
static MItem menu_items[14]; static int nmenu, menu_x, menu_y;
static Time last_click_time; static int last_click_idx = -1;
static char place_path[16][PATH_MAX]; static char place_name[16][40]; static int nplaces;

/* ---------- helpers ---------- */
static char *xstrdup(const char *s) { char *p = strdup(s ? s : ""); return p; }
static void fontsel(cairo_t *cr, double size, int bold) { cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL); cairo_set_font_size(cr, size); }
static double twidth(cairo_t *cr, const char *s, double size, int bold) { cairo_text_extents_t e; fontsel(cr, size, bold); cairo_text_extents(cr, s, &e); return e.x_advance; }
static double text(cairo_t *cr, const char *s, double x, double y, double size, int bold) { fontsel(cr, size, bold); cairo_move_to(cr, x, y); cairo_show_text(cr, s); return twidth(cr, s, size, bold); }
static void fit(cairo_t *cr, const char *s, double maxw, double size, int bold, char *out, size_t n) {
    snprintf(out, n, "%s", s); if (twidth(cr, out, size, bold) <= maxw) return;
    size_t l = strlen(out);
    while (l > 1) { l--; while (l > 0 && ((unsigned char)out[l] & 0xC0) == 0x80) l--; out[l] = 0; char t[300]; snprintf(t, sizeof t, "%s...", out); if (twidth(cr, t, size, bold) <= maxw) { snprintf(out, n, "%s", t); return; } }
}
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr); cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2); cairo_close_path(cr);
}
static void addhit(int x, int y, int w, int h, int id, int arg) { if (nhits < 800) hits[nhits++] = (Hit){x, y, w, h, id, arg}; }
static void button(cairo_t *cr, int x, int y, int w, int h, const char *label, int style) {   /* 0 outline, 1 dark, 2 red */
    if (style == 0) { RGB(cr, 0x555555); cairo_set_line_width(cr, 1.6); rrect(cr, x + 0.8, y + 0.8, w - 1.6, h - 1.6, 5); cairo_stroke(cr); RGB(cr, 0x555555); }
    else { RGB(cr, style == 1 ? 0x555555 : 0xc0392b); rrect(cr, x, y, w, h, 5); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); }
    double tw = twidth(cr, label, 14, 1); text(cr, label, x + (w - tw) / 2, y + h / 2 + 5, 14, 1);
}
static void human(off_t b, char *out, size_t n) {
    double v = (double)b; const char *u[] = {"B", "KB", "MB", "GB", "TB"}; int i = 0;
    while (v >= 1024 && i < 4) { v /= 1024; i++; }
    if (i == 0) snprintf(out, n, "%ld B", (long)b); else snprintf(out, n, "%.1f %s", v, u[i]);
}
static void shq(char *out, size_t n, const char *s) {
    size_t j = 0; out[j++] = '\'';
    for (; *s && j + 5 < n; s++) { if (*s == '\'') { memcpy(out + j, "'\\''", 4); j += 4; } else out[j++] = *s; }
    out[j++] = '\''; out[j] = 0;
}
static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }
static void mkdir_p(const char *path) {
    char tmp[PATH_MAX]; snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    mkdir(tmp, 0755);
}
static void unique_dest(const char *dir, const char *name, char *out, size_t n) {
    snprintf(out, n, "%s/%s", dir, name); if (!exists(out)) return;
    char base[256], ext[64] = ""; snprintf(base, sizeof base, "%s", name);
    char *dot = strrchr(base, '.'); if (dot && dot != base) { snprintf(ext, sizeof ext, "%s", dot); *dot = 0; }
    for (int i = 2; i < 10000; i++) { snprintf(out, n, "%s/%s (%d)%s", dir, base, i, ext); if (!exists(out)) return; }
}
static const char *base_of(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static void setstatus(const char *fmt, const char *a) { snprintf(status, sizeof status, fmt, a ? a : ""); }

/* ---------- trash (XDG) ---------- */
static void trash_dirs(char *files, char *info, size_t n) {
    const char *x = getenv("XDG_DATA_HOME"); char base[PATH_MAX];
    if (x && *x) snprintf(base, sizeof base, "%s/Trash", x); else snprintf(base, sizeof base, "%s/.local/share/Trash", home);
    snprintf(files, n, "%s/files", base); snprintf(info, n, "%s/info", base);
}
static void pct_encode(const char *s, char *out, size_t n) {
    size_t j = 0;
    for (; *s && j + 4 < n; s++) { unsigned char c = (unsigned char)*s; if (isalnum(c) || strchr("/_.-~", c)) out[j++] = (char)c; else j += (size_t)snprintf(out + j, n - j, "%%%02X", c); }
    out[j] = 0;
}
static void pct_decode(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) { if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) { char h[3] = {r[1], r[2], 0}; *w++ = (char)strtol(h, NULL, 16); r += 2; } else *w++ = *r; }
    *w = 0;
}
static void queue_job(const char *cmd);
static int trash_move(const char *path) {
    char files[PATH_MAX], info[PATH_MAX]; trash_dirs(files, info, sizeof files);
    mkdir_p(files); mkdir_p(info);
    char dest[PATH_MAX], ipath[PATH_MAX]; const char *b = base_of(path);
    for (int i = 0; i < 10000; i++) {
        if (i == 0) snprintf(dest, sizeof dest, "%s/%s", files, b); else snprintf(dest, sizeof dest, "%s/%s.%d", files, b, i);
        snprintf(ipath, sizeof ipath, "%s/%s.trashinfo", info, base_of(dest));
        if (!exists(dest) && !exists(ipath)) break;
    }
    char enc[PATH_MAX * 3]; pct_encode(path, enc, sizeof enc);
    FILE *f = fopen(ipath, "w"); if (!f) return -1;
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); char ds[40]; strftime(ds, sizeof ds, "%Y-%m-%dT%H:%M:%S", &tm);
    fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc, ds); fclose(f);
    if (rename(path, dest) != 0) {
        if (errno == EXDEV) { char a[PATH_MAX * 2], c[PATH_MAX * 2], cmd[PATH_MAX * 5]; shq(a, sizeof a, path); shq(c, sizeof c, dest); snprintf(cmd, sizeof cmd, "mv -- %s %s", a, c); queue_job(cmd); return 0; }
        unlink(ipath); return -1;
    }
    return 0;
}

/* ---------- directory listing ---------- */
static void free_ents(void) { for (int i = 0; i < nents; i++) { free(ents[i].path); free(ents[i].orig); free(ents[i].tinfo); } nents = 0; }
static Ent *add_ent(void) {
    if (nents == capents) { capents = capents ? capents * 2 : 256; ents = realloc(ents, (size_t)capents * sizeof(Ent)); }
    Ent *e = &ents[nents++]; memset(e, 0, sizeof *e); return e;
}
static int cmp_ent(const void *a, const void *b) {
    const Ent *x = a, *y = b; if (x->dir != y->dir) return y->dir - x->dir; return strcasecmp(x->name, y->name);
}
static void load_trash(void) {
    char files[PATH_MAX], info[PATH_MAX]; trash_dirs(files, info, sizeof files);
    DIR *d = opendir(info); if (!d) return; struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name); if (l < 11 || strcmp(e->d_name + l - 10, ".trashinfo")) continue;
        char ip[PATH_MAX]; snprintf(ip, sizeof ip, "%s/%s", info, e->d_name);
        char id[256]; snprintf(id, sizeof id, "%.*s", (int)(l - 10), e->d_name);
        char fp[PATH_MAX]; snprintf(fp, sizeof fp, "%s/%s", files, id);
        struct stat st; if (lstat(fp, &st) != 0) continue;
        FILE *f = fopen(ip, "r"); char line[PATH_MAX * 3], orig[PATH_MAX] = "", date[40] = ""; if (!f) continue;
        while (fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n")] = 0; if (!strncmp(line, "Path=", 5)) { snprintf(orig, sizeof orig, "%s", line + 5); pct_decode(orig); } else if (!strncmp(line, "DeletionDate=", 13)) snprintf(date, sizeof date, "%s", line + 13); }
        fclose(f);
        Ent *n = add_ent(); snprintf(n->name, sizeof n->name, "%s", orig[0] ? base_of(orig) : id);
        n->path = xstrdup(fp); n->orig = xstrdup(orig); n->tinfo = xstrdup(ip); n->dir = S_ISDIR(st.st_mode); n->size = st.st_size; n->mtime = st.st_mtime;
