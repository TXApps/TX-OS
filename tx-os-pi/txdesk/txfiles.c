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
        struct tm tm; memset(&tm, 0, sizeof tm); if (date[0] && strptime(date, "%Y-%m-%dT%H:%M:%S", &tm)) { tm.tm_isdst = -1; n->mtime = mktime(&tm); }
    }
    closedir(d);
}
static void reload(void) {
    free_ents();
    if (in_trash) load_trash();
    else {
        DIR *d = opendir(cwd); if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                if (e->d_name[0] == '.' && !show_hidden) continue;
                char p[PATH_MAX]; snprintf(p, sizeof p, "%s/%s", cwd, e->d_name);
                struct stat st; if (stat(p, &st) != 0 && lstat(p, &st) != 0) continue;
                Ent *n = add_ent(); snprintf(n->name, sizeof n->name, "%s", e->d_name); n->path = xstrdup(p); n->dir = S_ISDIR(st.st_mode); n->size = st.st_size; n->mtime = st.st_mtime;
            }
            closedir(d);
        }
    }
    qsort(ents, (size_t)nents, sizeof(Ent), cmp_ent);
    anchor = -1; int mx = nents * ROW_H - (H - TB_H - HDR_H - ST_H); if (mx < 0) mx = 0; if (scroll_y > mx) scroll_y = mx;
}
static void navigate(const char *to, int push) {
    char target[PATH_MAX];
    if (!strcmp(to, "trash:")) { in_trash = 1; snprintf(cwd, sizeof cwd, "trash:"); }
    else {
        char p[PATH_MAX]; if (to[0] == '~') snprintf(p, sizeof p, "%s%s", home, to + 1); else snprintf(p, sizeof p, "%s", to);
        if (!realpath(p, target)) { setstatus("Folder not found: %s", to); return; }
        struct stat st; if (stat(target, &st) != 0 || !S_ISDIR(st.st_mode)) { setstatus("Not a folder: %s", to); return; }
        if (access(target, R_OK | X_OK) != 0) { setstatus("No permission to open: %s", to); return; }
        in_trash = 0; snprintf(cwd, sizeof cwd, "%s", target);
    }
    if (push) {
        for (int i = hpos + 1; i < hn; i++) { free(hist[i]); hist[i] = NULL; } hn = hpos + 1;
        if (hn >= 100) { free(hist[0]); memmove(hist, hist + 1, 99 * sizeof(char *)); hn = 99; }
        hist[hn++] = xstrdup(cwd); hpos = hn - 1;
    }
    scroll_y = 0; status[0] = 0; reload();
}
static void go_hist(int d) { int np = hpos + d; if (np < 0 || np >= hn) return; hpos = np; navigate(hist[hpos], 0); }
static void go_up(void) { if (in_trash) { navigate(home, 1); return; } char p[PATH_MAX]; snprintf(p, sizeof p, "%s", cwd); char *s = strrchr(p, '/'); if (s && s != p) { *s = 0; navigate(p, 1); } else if (strcmp(cwd, "/")) navigate("/", 1); }

/* ---------- jobs ---------- */
static void start_next_job(void) {
    if (!njq) return; char *cmd = jobq[0]; memmove(jobq, jobq + 1, (size_t)(--njq) * sizeof(char *));
    pid_t p = fork();
    if (p == 0) { setsid(); execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127); }
    free(cmd); jpid = p; jrun = 1; setstatus("%s", "Working...");
}
static void queue_job(const char *cmd) { if (njq < 64) { jobq[njq++] = xstrdup(cmd); if (!jrun) start_next_job(); } }
static void spawn(const char *cmd) { pid_t p = fork(); if (p == 0) { setsid(); execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127); } }
static void poll_jobs(void) {
    if (!jrun) return; int st; pid_t r = waitpid(jpid, &st, WNOHANG);
    if (r == jpid) { jrun = 0; if (njq) start_next_job(); else { status[0] = 0; reload(); } }
}

/* ---------- selection and actions ---------- */
static int nsel(void) { int n = 0; for (int i = 0; i < nents; i++) n += ents[i].sel; return n; }
static int first_sel(void) { for (int i = 0; i < nents; i++) if (ents[i].sel) return i; return -1; }
static void clear_sel(void) { for (int i = 0; i < nents; i++) ents[i].sel = 0; }
static void ensure_visible(int i) {
    int vh = H - TB_H - HDR_H - ST_H; if (i * ROW_H < scroll_y) scroll_y = i * ROW_H; if ((i + 1) * ROW_H > scroll_y + vh) scroll_y = (i + 1) * ROW_H - vh; if (scroll_y < 0) scroll_y = 0;
}
static void copy_sel(int cut) {
    for (int i = 0; i < nclip; i++) free(clipv[i]); nclip = 0;
    for (int i = 0; i < nents && nclip < 512; i++) if (ents[i].sel) clipv[nclip++] = xstrdup(ents[i].path);
    clip_cut = cut; if (nclip) { char b[60]; snprintf(b, sizeof b, "%d item(s) %s", nclip, cut ? "cut" : "copied"); setstatus("%s", b); }
}
static void paste(void) {
    if (in_trash || !nclip) return; char cmd[PATH_MAX * 6]; 
    for (int i = 0; i < nclip; i++) {
        char dest[PATH_MAX], a[PATH_MAX * 2], b[PATH_MAX * 2]; unique_dest(cwd, base_of(clipv[i]), dest, sizeof dest);
        shq(a, sizeof a, clipv[i]); shq(b, sizeof b, dest);
        snprintf(cmd, sizeof cmd, "%s -- %s %s", clip_cut ? "mv" : "cp -a", a, b); queue_job(cmd);
    }
    if (clip_cut) { for (int i = 0; i < nclip; i++) free(clipv[i]); nclip = 0; }
}
static void trash_sel(void) {
    int n = 0, bad = 0;
    for (int i = 0; i < nents; i++) if (ents[i].sel) { if (trash_move(ents[i].path) == 0) n++; else bad++; }
    if (bad) setstatus("Could not move %s item(s) to the Trash (no permission?)", bad == 1 ? "1" : "some"); else { char b[40]; snprintf(b, sizeof b, "%d item(s) moved to the Trash", n); setstatus("%s", b); }
    reload();
}
static void restore_sel(void) {
    for (int i = 0; i < nents; i++) if (ents[i].sel && ents[i].orig && ents[i].orig[0]) {
        char parent[PATH_MAX], dest[PATH_MAX]; snprintf(parent, sizeof parent, "%s", ents[i].orig); char *s = strrchr(parent, '/'); if (s && s != parent) *s = 0; else snprintf(parent, sizeof parent, "/");
        mkdir_p(parent); unique_dest(parent, base_of(ents[i].orig), dest, sizeof dest);
        if (rename(ents[i].path, dest) == 0) unlink(ents[i].tinfo);
        else if (errno == EXDEV) { char a[PATH_MAX * 2], b[PATH_MAX * 2], cmd[PATH_MAX * 5]; shq(a, sizeof a, ents[i].path); shq(b, sizeof b, dest); snprintf(cmd, sizeof cmd, "mv -- %s %s", a, b); queue_job(cmd); unlink(ents[i].tinfo); }
    }
    setstatus("%s", "Restored."); reload();
}
static void delete_perm(int all) {
    for (int i = 0; i < nents; i++) if (all || ents[i].sel) { char a[PATH_MAX * 2], cmd[PATH_MAX * 3]; shq(a, sizeof a, ents[i].path); snprintf(cmd, sizeof cmd, "rm -rf -- %s", a); queue_job(cmd); if (ents[i].tinfo) unlink(ents[i].tinfo); }
    if (!jrun) reload();
}
static const char *ext_of(const char *n) { const char *d = strrchr(n, '.'); return (d && d != n) ? d + 1 : ""; }
static int has_cmd(const char *c) {
    const char *pe = getenv("PATH"); if (!pe) pe = "/usr/local/bin:/usr/bin:/bin"; char pth[800]; snprintf(pth, sizeof pth, "%s", pe);
    for (char *d = strtok(pth, ":"); d; d = strtok(NULL, ":")) { char f[400]; snprintf(f, sizeof f, "%s/%s", d, c); if (access(f, X_OK) == 0) return 1; }
    return 0;
}
static void open_ent(Ent *e) {
    if (e->dir) { if (in_trash) { setstatus("%s", "Restore the folder first to open it."); return; } navigate(e->path, 1); return; }
    if (in_trash) { setstatus("%s", "Restore the file first to open it."); return; }
    static const struct { const char *exts, *cmds; } map[] = {
        {" html htm ", "dillo chromium firefox-esr netsurf-gtk geany"},
        {" txt md log conf cfg ini sh c h cpp py js json xml yaml yml css csv tex rst service desktop ", "geany mousepad gedit kate"},
        {" png jpg jpeg gif bmp svg webp tif tiff ico ", "feh gpicview ristretto gthumb geeqie gimp"},
        {" pdf ", "mupdf zathura evince okular"},
        {" mp3 ogg wav flac m4a opus mp4 mkv avi webm mov mpg mpeg ", "vlc mpv smplayer parole audacious"},
        {" zip tar gz xz bz2 7z rar tgz ", "engrampa file-roller xarchiver ark"},
        {" odt ods odp doc docx xls xlsx ppt pptx rtf ", "libreoffice abiword gnumeric"},
    };
    char key[80]; snprintf(key, sizeof key, " %s ", ext_of(e->name)); for (char *c = key; *c; c++) *c = (char)tolower((unsigned char)*c);
    const char *cmds = NULL; for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) if (strstr(map[i].exts, key)) { cmds = map[i].cmds; break; }
    if (!cmds) cmds = "geany mousepad gedit";
    char list[200]; snprintf(list, sizeof list, "%s", cmds);
    for (char *w = strtok(list, " "); w; w = strtok(NULL, " ")) if (has_cmd(w)) { char q[PATH_MAX * 2], cmd[PATH_MAX * 3]; shq(q, sizeof q, e->path); snprintf(cmd, sizeof cmd, "%s %s >/dev/null 2>&1", w, q); spawn(cmd); return; }
    if (has_cmd("xdg-open")) { char q[PATH_MAX * 2], cmd[PATH_MAX * 3]; shq(q, sizeof q, e->path); snprintf(cmd, sizeof cmd, "xdg-open %s >/dev/null 2>&1", q); spawn(cmd); return; }
    dlg_confirm = C_NOAPP; snprintf(dlg_title, sizeof dlg_title, "No app for this file");
    snprintf(dlg_text, sizeof dlg_text, "No application was found for .%s files. Open TX Store to install one?", ext_of(e->name));
}
static void open_terminal_here(void) {
    char q[PATH_MAX * 2], cmd[PATH_MAX * 3]; shq(q, sizeof q, in_trash ? home : cwd);
    snprintf(cmd, sizeof cmd, "if command -v lxterminal >/dev/null 2>&1; then lxterminal --working-directory=%s; else cd %s && xterm; fi", q, q); spawn(cmd);
}
static void start_dialog(int kind, const char *title, const char *initial) { dlg_kind = kind; snprintf(dlg_title, sizeof dlg_title, "%s", title); snprintf(dlg_text, sizeof dlg_text, "%s", initial); }
static void dialog_ok(void) {
    char name[300]; snprintf(name, sizeof name, "%s", dlg_text); int kind = dlg_kind; dlg_kind = -1;
    if (kind == K_PATH) { navigate(name[0] ? name : home, 1); return; }
    if (!name[0] || strchr(name, '/')) { setstatus("%s", "That name is not allowed."); return; }
    char dest[PATH_MAX]; snprintf(dest, sizeof dest, "%s/%s", cwd, name);
    if (kind == K_RENAME) { int i = first_sel(); if (i < 0) return; if (!strcmp(ents[i].name, name)) return; if (exists(dest)) { setstatus("%s", "A file with that name already exists."); return; }
        if (rename(ents[i].path, dest) != 0) setstatus("Could not rename: %s", strerror(errno)); }
    else if (kind == K_NEWDIR) { if (exists(dest)) { setstatus("%s", "A file with that name already exists."); return; } if (mkdir(dest, 0755) != 0) setstatus("Could not create folder: %s", strerror(errno)); }
    else if (kind == K_NEWFILE) { if (exists(dest)) { setstatus("%s", "A file with that name already exists."); return; } int fd = open(dest, O_WRONLY | O_CREAT | O_EXCL, 0644); if (fd < 0) setstatus("Could not create file: %s", strerror(errno)); else close(fd); }
    reload(); for (int i = 0; i < nents; i++) if (!strcmp(ents[i].name, name)) { clear_sel(); ents[i].sel = 1; anchor = i; ensure_visible(i); }
}
static void confirm_ok(void) {
    int c = dlg_confirm; dlg_confirm = -1;
    if (c == C_DELPERM) delete_perm(0); else if (c == C_EMPTY) delete_perm(1); else if (c == C_NOAPP) spawn("txstore");
}
static void do_menu(int id) {
    nmenu = 0; int i = first_sel();
    switch (id) {
    case M_OPEN: if (i >= 0) open_ent(&ents[i]); break;
    case M_TERM: open_terminal_here(); break;
    case M_CUT: copy_sel(1); break; case M_COPY: copy_sel(0); break; case M_PASTE: paste(); break;
    case M_RENAME: if (i >= 0 && !in_trash) start_dialog(K_RENAME, "Rename", ents[i].name); break;
    case M_TRASH: if (nsel()) trash_sel(); break;
    case M_NEWDIR: if (!in_trash) { char d[PATH_MAX]; unique_dest(cwd, "New folder", d, sizeof d); start_dialog(K_NEWDIR, "New folder", base_of(d)); } break;
    case M_NEWFILE: if (!in_trash) { char d[PATH_MAX]; unique_dest(cwd, "New file", d, sizeof d); start_dialog(K_NEWFILE, "New file", base_of(d)); } break;
    case M_RESTORE: restore_sel(); break;
    case M_DELPERM: if (nsel()) { dlg_confirm = C_DELPERM; snprintf(dlg_title, sizeof dlg_title, "Delete permanently?"); snprintf(dlg_text, sizeof dlg_text, "%d item(s) will be deleted forever. This cannot be undone.", nsel()); } break;
    case M_EMPTY: if (nents) { dlg_confirm = C_EMPTY; snprintf(dlg_title, sizeof dlg_title, "Empty the Trash?"); snprintf(dlg_text, sizeof dlg_text, "All %d item(s) in the Trash will be deleted forever.", nents); } break;
    case M_SELALL: for (int k = 0; k < nents; k++) ents[k].sel = 1; break;
    }
}
static void build_menu(int x, int y, int on_item) {
    nmenu = 0; menu_x = x; menu_y = y;
#define MI(l, i) do { menu_items[nmenu].label = l; menu_items[nmenu++].id = i; } while (0)
    if (in_trash) { if (on_item) { MI("Restore", M_RESTORE); MI("Delete permanently", M_DELPERM); } else { MI("Empty Trash", M_EMPTY); MI("Select all", M_SELALL); } }
    else if (on_item) {
        MI("Open", M_OPEN); MI("Cut", M_CUT); MI("Copy", M_COPY); if (nsel() == 1) MI("Rename", M_RENAME); MI("Move to Trash", M_TRASH); MI("Open terminal here", M_TERM);
    } else { MI("New folder", M_NEWDIR); MI("New file", M_NEWFILE); if (nclip) MI("Paste", M_PASTE); MI("Select all", M_SELALL); MI("Open terminal here", M_TERM); }
#undef MI
    if (menu_x + 220 > W) menu_x = W - 224; if (menu_y + nmenu * 32 + 8 > H) menu_y = H - nmenu * 32 - 12;
}

/* ---------- drawing ---------- */
static unsigned ext_color(const char *n) {
    char k[40]; snprintf(k, sizeof k, " %s ", ext_of(n)); for (char *c = k; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (strstr(" png jpg jpeg gif bmp svg webp tif tiff ico ", k)) return 0x4f7c9c;
    if (strstr(" mp3 ogg wav flac m4a opus mp4 mkv avi webm mov ", k)) return 0x8a6f9e;
    if (strstr(" zip tar gz xz bz2 7z rar tgz deb ", k)) return 0xa0845c;
    if (strstr(" pdf ", k)) return 0xb25a5a;
    if (strstr(" c h cpp py js sh json xml yml yaml css html htm ", k)) return 0x5a8a6a;
    return 0x6b7280;
}
static void draw_fileicon(cairo_t *cr, const Ent *e, double x, double y, double s) {
    if (e->dir) {
        RGB(cr, 0x6f7f8a); rrect(cr, x, y + s * 0.18, s * 0.42, s * 0.2, s * 0.06); cairo_fill(cr);
        RGB(cr, 0x555555); rrect(cr, x, y + s * 0.28, s, s * 0.64, s * 0.1); cairo_fill(cr);
        return;
    }
    RGB(cr, 0xf4f5f6); rrect(cr, x + s * 0.12, y, s * 0.76, s, s * 0.08); cairo_fill(cr);
    RGB(cr, 0x9aa0a6); cairo_set_line_width(cr, 1.4); rrect(cr, x + s * 0.12, y, s * 0.76, s, s * 0.08); cairo_stroke(cr);
    char ex[8]; snprintf(ex, sizeof ex, "%.4s", ext_of(e->name)); for (char *c = ex; *c; c++) *c = (char)toupper((unsigned char)*c);
    if (ex[0]) { RGB(cr, ext_color(e->name)); rrect(cr, x + s * 0.12, y + s * 0.52, s * 0.76, s * 0.3, s * 0.05); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); double tw = twidth(cr, ex, s * 0.2, 1); text(cr, ex, x + s * 0.5 - tw / 2, y + s * 0.74, s * 0.2, 1); }
    else { RGB(cr, 0xc4c8cc); for (int i = 0; i < 3; i++) { cairo_rectangle(cr, x + s * 0.28, y + s * (0.25 + i * 0.17), s * 0.44, 2); cairo_fill(cr); } }
}
static void glyph(cairo_t *cr, int kind, double x, double y, int on) {
    RGB(cr, on ? 0x555555 : 0x555555); cairo_set_line_width(cr, 2.4); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (kind == 0) { cairo_move_to(cr, x + 20, y + 6); cairo_line_to(cr, x + 8, y + 16); cairo_line_to(cr, x + 20, y + 26); cairo_stroke(cr); }
    else if (kind == 1) { cairo_move_to(cr, x + 10, y + 6); cairo_line_to(cr, x + 22, y + 16); cairo_line_to(cr, x + 10, y + 26); cairo_stroke(cr); }
    else if (kind == 2) { cairo_move_to(cr, x + 6, y + 20); cairo_line_to(cr, x + 16, y + 8); cairo_line_to(cr, x + 26, y + 20); cairo_stroke(cr); }
    else if (kind == 3) { cairo_move_to(cr, x + 5, y + 16); cairo_line_to(cr, x + 16, y + 6); cairo_line_to(cr, x + 27, y + 16); cairo_move_to(cr, x + 9, y + 14); cairo_line_to(cr, x + 9, y + 26); cairo_line_to(cr, x + 23, y + 26); cairo_line_to(cr, x + 23, y + 14); cairo_stroke(cr); }
    else if (kind == 4) { cairo_move_to(cr, x + 16, y + 8); cairo_line_to(cr, x + 16, y + 24); cairo_move_to(cr, x + 8, y + 16); cairo_line_to(cr, x + 24, y + 16); cairo_stroke(cr); }
}
static void trash_glyph(cairo_t *cr, double x, double y, double s) {
    cairo_save(cr); cairo_translate(cr, x, y); cairo_scale(cr, s / 24.0, s / 24.0); RGB(cr, 0x555555); cairo_set_line_width(cr, 2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, 4, 6); cairo_line_to(cr, 20, 6); cairo_stroke(cr); cairo_move_to(cr, 9, 6); cairo_line_to(cr, 9, 3); cairo_line_to(cr, 15, 3); cairo_line_to(cr, 15, 6); cairo_stroke(cr);
    cairo_move_to(cr, 6, 8); cairo_line_to(cr, 7.5, 21); cairo_line_to(cr, 16.5, 21); cairo_line_to(cr, 18, 8); cairo_stroke(cr); cairo_restore(cr);
}
static void list_geometry(int *y0, int *vh) { *y0 = TB_H + HDR_H; *vh = H - TB_H - HDR_H - ST_H; }

static void draw_all(cairo_t *cr) {
    RGB(cr, 0xfdfdfd); cairo_paint(cr); nhits = 0;
    int y0, vh; list_geometry(&y0, &vh);
    /* list */
    for (int i = 0; i < nents; i++) {
        int ry = y0 + i * ROW_H - scroll_y; if (ry + ROW_H < y0 || ry > y0 + vh) continue;
        Ent *e = &ents[i];
        if (e->sel) { RGB(cr, 0xdfe3e6); cairo_rectangle(cr, SB_W, ry, W - SB_W, ROW_H); cairo_fill(cr); }
        addhit(SB_W, ry, W - SB_W - 12, ROW_H, H_ROW, i);
        draw_fileicon(cr, e, SB_W + 16, ry + 5, 24);
        char b[300]; RGB(cr, 0x333333); fit(cr, e->name, W - SB_W - 16 - 40 - 320, 15, 0, b, sizeof b); text(cr, b, SB_W + 52, ry + 22, 15, 0);
        RGB(cr, 0x777777);
        if (!e->dir) { char sz[32]; human(e->size, sz, sizeof sz); text(cr, sz, W - 30 - 190 - twidth(cr, sz, 13, 0), ry + 21, 13, 0); }
        char tm[40]; struct tm t; localtime_r(&e->mtime, &t); strftime(tm, sizeof tm, "%Y-%m-%d %H:%M", &t); text(cr, tm, W - 30 - 150, ry + 21, 13, 0);
    }
    if (!nents) { RGB(cr, 0x999999); text(cr, in_trash ? "The Trash is empty." : "This folder is empty.", SB_W + 40, y0 + 60, 17, 0); addhit(SB_W, y0, W - SB_W, vh, H_ROW, -1); }
    int ch = nents * ROW_H;
    if (ch > vh) { double th = (double)vh * vh / ch; if (th < 30) th = 30; double ty = y0 + (double)scroll_y / (ch - vh) * (vh - th); RGB(cr, 0xf0f1f2); cairo_rectangle(cr, W - 10, y0, 10, vh); cairo_fill(cr); RGB(cr, 0x777777); rrect(cr, W - 9, ty + 1, 8, th - 2, 4); cairo_fill(cr); addhit(W - 12, y0, 12, vh, H_TRACK, 0); }
    /* column header */
    RGB(cr, 0xf5f6f7); cairo_rectangle(cr, SB_W, TB_H, W - SB_W, HDR_H); cairo_fill(cr);
    RGB(cr, 0x888888); text(cr, "Name", SB_W + 52, TB_H + 20, 12, 1); text(cr, "Size", W - 30 - 190 - twidth(cr, "Size", 12, 1), TB_H + 20, 12, 1); text(cr, in_trash ? "Deleted" : "Modified", W - 30 - 150, TB_H + 20, 12, 1);
    /* sidebar */
    RGB(cr, 0xf5f6f7); cairo_rectangle(cr, 0, TB_H, SB_W, H - TB_H - ST_H); cairo_fill(cr);
    RGB(cr, 0xdadde0); cairo_rectangle(cr, SB_W - 1, TB_H, 1, H - TB_H - ST_H); cairo_fill(cr);
    for (int i = 0; i < nplaces; i++) {
        int py = TB_H + 10 + i * 38; int act = (!in_trash && !strcmp(place_path[i], cwd)) || (in_trash && !strcmp(place_path[i], "trash:"));
        if (act) { RGB(cr, 0xdfe3e6); rrect(cr, 8, py, SB_W - 16, 34, 6); cairo_fill(cr); }
        if (!strcmp(place_path[i], "trash:")) trash_glyph(cr, 16, py + 7, 20);
        else { Ent fake; memset(&fake, 0, sizeof fake); fake.dir = 1; draw_fileicon(cr, &fake, 16, py + 8, 20); }
        RGB(cr, 0x333333); text(cr, place_name[i], 46, py + 23, 15, act); addhit(0, py, SB_W, 34, H_PLACE, i);
    }
    /* toolbar */
    RGB(cr, 0xfdfdfd); cairo_rectangle(cr, 0, 0, W, TB_H); cairo_fill(cr); RGB(cr, 0xd5d8db); cairo_rectangle(cr, 0, TB_H - 1, W, 1); cairo_fill(cr);
    int bx = 10; const int ids[4] = {H_BACK, H_FWD, H_UP, H_HOME};
    for (int k = 0; k < 4; k++) {
        int dis = (k == 0 && hpos <= 0) || (k == 1 && hpos >= hn - 1);
        cairo_push_group(cr); glyph(cr, k, bx, 12, 0); cairo_pop_group_to_source(cr); cairo_paint_with_alpha(cr, dis ? 0.3 : 1.0);
        if (!dis) addhit(bx, 8, 32, 40, ids[k], 0); bx += 36;
    }
    int right = W - 14; char lab[40] = "";
    if (in_trash) { if (nents) { button(cr, right - 130, 12, 130, 32, "Empty Trash", 2); addhit(right - 130, 12, 130, 32, H_EMPTY, 0); right -= 142; } }
    else { snprintf(lab, sizeof lab, "New folder"); button(cr, right - 118, 12, 118, 32, lab, 0); addhit(right - 118, 12, 118, 32, H_NEWDIR, 0); right -= 130; }
    int px = bx + 6, pw = right - px; RGB(cr, 0xf2f4f5); rrect(cr, px, 12, pw, 32, 16); cairo_fill(cr);
    char pt[PATH_MAX + 8]; if (in_trash) snprintf(pt, sizeof pt, "Trash"); else if (!strncmp(cwd, home, strlen(home)) && (cwd[strlen(home)] == 0 || cwd[strlen(home)] == '/')) snprintf(pt, sizeof pt, "~%s", cwd + strlen(home)); else snprintf(pt, sizeof pt, "%s", cwd);
    char pb[PATH_MAX + 8]; RGB(cr, 0x555555); fit(cr, pt, pw - 32, 15, 0, pb, sizeof pb); text(cr, pb, px + 16, 33, 15, 0); addhit(px, 12, pw, 32, H_PATH, 0);
    /* status bar */
    RGB(cr, 0xf5f6f7); cairo_rectangle(cr, 0, H - ST_H, W, ST_H); cairo_fill(cr); RGB(cr, 0xdadde0); cairo_rectangle(cr, 0, H - ST_H, W, 1); cairo_fill(cr);
    char sb[300]; int ns = nsel();
    if (status[0]) snprintf(sb, sizeof sb, "%s", status);
    else if (ns == 1) { int i = first_sel(); char sz[32] = ""; if (!ents[i].dir) human(ents[i].size, sz, sizeof sz); snprintf(sb, sizeof sb, "%s%s%s%s", ents[i].name, sz[0] ? "  -  " : "", sz, (in_trash && ents[i].orig && ents[i].orig[0]) ? "  -  from " : ""); if (in_trash && ents[i].orig) strncat(sb, ents[i].orig, sizeof sb - strlen(sb) - 1); }
    else if (ns > 1) snprintf(sb, sizeof sb, "%d items selected", ns);
    else snprintf(sb, sizeof sb, "%d item%s", nents, nents == 1 ? "" : "s");
    char sbf[300]; RGB(cr, 0x666666); fit(cr, sb, W - 30, 13, 0, sbf, sizeof sbf); text(cr, sbf, 14, H - 9, 13, 0);
    /* context menu */
    if (nmenu) {
        addhit(0, 0, W, H, H_MENU, -1);
        RGB(cr, 0xfdfdfd); rrect(cr, menu_x, menu_y, 220, nmenu * 32 + 8, 8); cairo_fill(cr); RGB(cr, 0x555555); cairo_set_line_width(cr, 1.6); rrect(cr, menu_x + 0.8, menu_y + 0.8, 218.4, nmenu * 32 + 6.4, 8); cairo_stroke(cr);
        for (int i = 0; i < nmenu; i++) { RGB(cr, menu_items[i].id == M_DELPERM || menu_items[i].id == M_EMPTY ? 0xc0392b : 0x333333); text(cr, menu_items[i].label, menu_x + 16, menu_y + 4 + i * 32 + 21, 15, 0); addhit(menu_x, menu_y + 4 + i * 32, 220, 32, H_MENU, menu_items[i].id); }
    }
    /* dialogs */
    if (dlg_kind >= 0 || dlg_confirm >= 0) {
        nhits = 0; cairo_set_source_rgba(cr, 0, 0, 0, 0.28); cairo_paint(cr);
        int dw = 440, dh = dlg_kind >= 0 ? 168 : 172, dx = (W - dw) / 2, dy = (H - dh) / 2;
        RGB(cr, 0xfdfdfd); rrect(cr, dx, dy, dw, dh, 10); cairo_fill(cr);
        RGB(cr, 0x555555); text(cr, dlg_title, dx + 24, dy + 38, 18, 1);
        if (dlg_kind >= 0) {
            RGB(cr, 0xf2f4f5); rrect(cr, dx + 24, dy + 56, dw - 48, 40, 8); cairo_fill(cr);
            char t[320]; fit(cr, dlg_text, dw - 90, 16, 0, t, sizeof t); RGB(cr, 0x333333); double tw = text(cr, t, dx + 36, dy + 82, 16, 0); cairo_rectangle(cr, dx + 36 + tw + 2, dy + 66, 1.5, 22); cairo_fill(cr);
            button(cr, dx + 24, dy + 116, 130, 36, "Cancel", 0); addhit(dx + 24, dy + 116, 130, 36, H_CANCEL, 0); button(cr, dx + dw - 24 - 130, dy + 116, 130, 36, "OK", 1); addhit(dx + dw - 24 - 130, dy + 116, 130, 36, H_OK, 0);
        } else {
            RGB(cr, 0x666666); char l1[200], l2[200] = ""; snprintf(l1, sizeof l1, "%s", dlg_text); if (twidth(cr, l1, 15, 0) > dw - 48) { char *sp = strrchr(l1, ' '); size_t half = strlen(l1) / 2; for (char *p = l1 + half; p > l1; p--) if (*p == ' ') { sp = p; break; } if (sp) { snprintf(l2, sizeof l2, "%s", sp + 1); *sp = 0; } }
            text(cr, l1, dx + 24, dy + 72, 15, 0); text(cr, l2, dx + 24, dy + 94, 15, 0);
            button(cr, dx + 24, dy + 118, 130, 36, "Cancel", 0); addhit(dx + 24, dy + 118, 130, 36, H_CANCEL, 0);
            button(cr, dx + dw - 24 - 170, dy + 118, 170, 36, dlg_confirm == C_NOAPP ? "Open TX Store" : "Delete", dlg_confirm == C_NOAPP ? 1 : 2); addhit(dx + dw - 24 - 170, dy + 118, 170, 36, H_OK, 0);
        }
    }
}
static void draw(void) {
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), W, H);
    cairo_t *cr = cairo_create(s); cairo_push_group(cr); draw_all(cr); cairo_pop_group_to_source(cr); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
}

/* ---------- input ---------- */
static void click(XButtonEvent *b) {
    int x = b->x, y = b->y, right = b->button == Button3;
    for (int i = nhits - 1; i >= 0; i--) {
        Hit *h = &hits[i]; if (x < h->x || x >= h->x + h->w || y < h->y || y >= h->y + h->h) continue;
        if (dlg_kind >= 0 || dlg_confirm >= 0) { if (h->id == H_OK) { if (dlg_kind >= 0) dialog_ok(); else confirm_ok(); } else if (h->id == H_CANCEL) { dlg_kind = -1; dlg_confirm = -1; } return; }
        if (nmenu) { int id = h->id == H_MENU ? h->arg : -1; if (id >= 0) do_menu(id); else nmenu = 0; return; }
        status[0] = 0;
        switch (h->id) {
        case H_BACK: go_hist(-1); break; case H_FWD: go_hist(1); break; case H_UP: go_up(); break; case H_HOME: navigate(home, 1); break;
        case H_PATH: if (!in_trash) start_dialog(K_PATH, "Go to folder", cwd); break;
        case H_NEWDIR: do_menu(M_NEWDIR); break; case H_EMPTY: do_menu(M_EMPTY); break;
        case H_PLACE: navigate(place_path[h->arg], 1); break;
        case H_TRACK: { int y0, vh; list_geometry(&y0, &vh); int ch = nents * ROW_H; if (ch > vh) { scroll_y = (int)((double)(y - y0) / vh * (ch - vh) - vh / 2.0); if (scroll_y < 0) scroll_y = 0; if (scroll_y > ch - vh) scroll_y = ch - vh; } break; }
        case H_ROW: {
            int idx = h->arg;
            if (idx < 0) { if (right) { clear_sel(); build_menu(x, y, 0); } else clear_sel(); return; }
            if (right) { if (!ents[idx].sel) { clear_sel(); ents[idx].sel = 1; anchor = idx; } build_menu(x, y, 1); return; }
            if (b->state & ControlMask) { ents[idx].sel = !ents[idx].sel; anchor = idx; }
            else if ((b->state & ShiftMask) && anchor >= 0) { int a = anchor < idx ? anchor : idx, z = anchor < idx ? idx : anchor; clear_sel(); for (int k = a; k <= z; k++) ents[k].sel = 1; }
            else { int dbl = (idx == last_click_idx && b->time - last_click_time < 400); clear_sel(); ents[idx].sel = 1; anchor = idx; if (dbl) { last_click_idx = -1; open_ent(&ents[idx]); return; } }
            last_click_idx = idx; last_click_time = b->time; break; }
        }
        return;
    }
    if (nmenu) { nmenu = 0; return; }
    if (right && x > SB_W && y > TB_H + HDR_H && y < H - ST_H) { clear_sel(); build_menu(x, y, 0); }
}
static void wheel(int up) { int y0, vh; list_geometry(&y0, &vh); scroll_y += up ? -ROW_H * 2 : ROW_H * 2; int mx = nents * ROW_H - vh; if (mx < 0) mx = 0; if (scroll_y > mx) scroll_y = mx; if (scroll_y < 0) scroll_y = 0; }
static void select_only(int i) { if (i < 0 || i >= nents) return; clear_sel(); ents[i].sel = 1; anchor = i; ensure_visible(i); }
static void key(XKeyEvent *k) {
    char buf[32] = ""; KeySym ks = NoSymbol; int n;
    if (xic) { Status st; n = Xutf8LookupString(xic, k, buf, sizeof buf - 1, &ks, &st); if (st == XBufferOverflow) n = 0; } else n = XLookupString(k, buf, sizeof buf - 1, &ks, NULL);
    int ctrl = k->state & ControlMask, shift = k->state & ShiftMask, alt = k->state & Mod1Mask;
    if (dlg_kind >= 0) {
        if (ks == XK_Escape) dlg_kind = -1; else if (ks == XK_Return || ks == XK_KP_Enter) dialog_ok();
        else if (ks == XK_BackSpace) { size_t l = strlen(dlg_text); if (l > 0) { l--; while (l > 0 && ((unsigned char)dlg_text[l] & 0xC0) == 0x80) l--; dlg_text[l] = 0; } }
        else if (!ctrl && n > 0 && n < (int)sizeof buf && (unsigned char)buf[0] >= 32 && buf[0] != 127 && strlen(dlg_text) + (size_t)n < sizeof dlg_text - 1) { buf[n] = 0; strcat(dlg_text, buf); }
        return;
    }
    if (dlg_confirm >= 0) { if (ks == XK_Escape) dlg_confirm = -1; else if (ks == XK_Return) confirm_ok(); return; }
    if (nmenu) { nmenu = 0; if (ks == XK_Escape) return; }
    status[0] = 0; int cur = first_sel();
    if (ctrl && (ks == XK_c || ks == XK_C)) copy_sel(0);
    else if (ctrl && (ks == XK_x || ks == XK_X)) copy_sel(1);
    else if (ctrl && (ks == XK_v || ks == XK_V)) paste();
    else if (ctrl && (ks == XK_a || ks == XK_A)) do_menu(M_SELALL);
    else if (ctrl && (ks == XK_h || ks == XK_H)) { show_hidden = !show_hidden; reload(); }
    else if (ctrl && (ks == XK_l || ks == XK_L) && !in_trash) start_dialog(K_PATH, "Go to folder", cwd);
    else if (ctrl && shift && (ks == XK_n || ks == XK_N)) do_menu(M_NEWDIR);
    else if (ks == XK_F2) do_menu(M_RENAME);
    else if (ks == XK_F5) reload();
    else if (ks == XK_Delete || ks == XK_KP_Delete) { if (in_trash || shift) do_menu(M_DELPERM); else do_menu(M_TRASH); }
    else if ((alt && ks == XK_Left)) go_hist(-1); else if (alt && ks == XK_Right) go_hist(1); else if ((alt && ks == XK_Up) || ks == XK_BackSpace) go_up();
    else if (ks == XK_Return || ks == XK_KP_Enter) { if (cur >= 0) open_ent(&ents[cur]); }
    else if (ks == XK_Escape) clear_sel();
    else if (ks == XK_Down) select_only(cur < 0 ? 0 : (cur + 1 < nents ? cur + 1 : cur));
    else if (ks == XK_Up) select_only(cur < 0 ? 0 : (cur > 0 ? cur - 1 : 0));
    else if (ks == XK_Home) select_only(0); else if (ks == XK_End) select_only(nents - 1);
    else if (ks == XK_Page_Down) wheel(0); else if (ks == XK_Page_Up) wheel(1);
}
static void on_chld(int s) { (void)s; }

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    home = getenv("HOME"); if (!home || !*home) { struct passwd *pw = getpwuid(getuid()); home = pw ? pw->pw_dir : "/"; }
    dpy = XOpenDisplay(NULL); if (!dpy) { fprintf(stderr, "txfiles: no display\n"); return 1; }
    scr = DefaultScreen(dpy); SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_chld; sa.sa_flags = SA_RESTART | SA_NOCLDSTOP; sigaction(SIGCHLD, &sa, NULL);
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
    if (W > SW - 20) W = SW - 20; if (H > SH - 80) H = SH - 80;
    /* places */
    const char *std[][2] = {{"Home", ""}, {"Desktop", "Desktop"}, {"Documents", "Documents"}, {"Downloads", "Downloads"}, {"Pictures", "Pictures"}, {"Music", "Music"}, {"Videos", "Videos"}};
    for (int i = 0; i < 7; i++) {
        char p[PATH_MAX]; if (std[i][1][0]) snprintf(p, sizeof p, "%s/%s", home, std[i][1]); else snprintf(p, sizeof p, "%s", home);
        struct stat st; if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) { snprintf(place_path[nplaces], PATH_MAX, "%s", p); snprintf(place_name[nplaces++], 40, "%s", std[i][0]); }
    }
    snprintf(place_path[nplaces], PATH_MAX, "trash:"); snprintf(place_name[nplaces++], 40, "Trash");
    snprintf(place_path[nplaces], PATH_MAX, "/"); snprintf(place_name[nplaces++], 40, "Computer");
    navigate(argc > 1 ? argv[1] : home, 1);
    if (!cwd[0]) navigate(home, 1);

    int x = (SW - W) / 2 + 20, y = (SH - 40 - H) / 2 + 10; if (x < 0) x = 0; if (y < 0) y = 0;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), x, y, W, H, 0, 0, 0xfdfdfd);
    A_name = XInternAtom(dpy, "_NET_WM_NAME", False); A_utf8 = XInternAtom(dpy, "UTF8_STRING", False); A_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    const char *title = "TX OS File Manager"; XChangeProperty(dpy, win, A_name, A_utf8, 8, PropModeReplace, (unsigned char *)title, (int)strlen(title)); XStoreName(dpy, win, title);
    XSizeHints h; memset(&h, 0, sizeof h); h.flags = USPosition | PPosition | PSize; h.x = x; h.y = y; h.width = W; h.height = H; XSetWMNormalHints(dpy, win, &h); XSetWMProtocols(dpy, win, &A_delete, 1);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask);
    if (XSupportsLocale()) { XSetLocaleModifiers(""); XIM xim = XOpenIM(dpy, NULL, NULL, NULL); if (xim) xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, XNFocusWindow, win, NULL); }
    XMapWindow(dpy, win);
    int xfd = ConnectionNumber(dpy);
    while (!quit_flag) {
        XEvent e;
        while (XPending(dpy)) {
            XNextEvent(dpy, &e); if (XFilterEvent(&e, None)) continue;
            if (e.type == Expose && e.xexpose.count == 0) draw();
            else if (e.type == ConfigureNotify) { if (e.xconfigure.width != W || e.xconfigure.height != H) { W = e.xconfigure.width; H = e.xconfigure.height; } draw(); }
            else if (e.type == ButtonPress && (e.xbutton.button == Button1 || e.xbutton.button == Button3)) { click(&e.xbutton); draw(); }
            else if (e.type == ButtonPress && (e.xbutton.button == Button4 || e.xbutton.button == Button5)) { wheel(e.xbutton.button == Button4); draw(); }
            else if (e.type == KeyPress) { key(&e.xkey); draw(); }
            else if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == A_delete) quit_flag = 1;
        }
        if (quit_flag) break;
        XFlush(dpy);
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds); struct timeval tv = {0, 250000};
        if (select(xfd + 1, &fds, NULL, NULL, &tv) == 0) { int was = jrun; poll_jobs(); if (was != jrun) draw(); }
    }
    XCloseDisplay(dpy);
    return 0;
}
