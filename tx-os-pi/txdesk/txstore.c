/*
 * txstore - TX Store: browse, install and remove apps (apt) with a simple GUI.
 * Pages: MENU (search + app list), app detail (terminal script + Copy), DOWNLOADS.
 * Install/Uninstall run in a terminal window; progress comes from txos-store state files.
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
#include <fcntl.h>
#include <locale.h>
#include <math.h>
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
#define TB_H 64
#define ROW_H 84
#define MAXA 400
#define MAXOP 64
#define RGB(cr, hex) cairo_set_source_rgb(cr, ((hex) >> 16 & 255) / 255.0, ((hex) >> 8 & 255) / 255.0, ((hex) & 255) / 255.0)

typedef struct { char name[48], pkg[56], cmd[120], cat[16], desc[160]; int installed, avail; } App;
typedef struct { char pkg[56], name[48], state[12], op[10]; int pct; time_t mtime; } Op;
typedef struct { int x, y, w, h, id, arg; } Hit;
enum { H_LOGO, H_SEARCH, H_DL, H_ROW, H_INSTALL, H_OPEN, H_TRASH, H_COPY, H_PAUSE, H_CANCEL, H_CLEAR, H_TRACK };
enum { P_LIST, P_DETAIL, P_DL };

static Display *dpy; static int scr, SW, SH, W = 560, H = 680;
static Window win;
static App apps[MAXA]; static int napps;
static int vis[MAXA], nvis;
static Op ops[MAXOP]; static int nops, nactive;
static Hit hits[600]; static int nhits;
static int page, sel_app = -1, scroll_y, dl_scroll, confirm_trash = -1, avail_known;
static char q[64], clip[200];
static time_t hide_upto, copied_until, confirm_until;
static const char *sdir;
static char sig_prev[2048];
static XIC xic;
static Atom A_name, A_utf8, A_delete, A_clip, A_targets;
static volatile sig_atomic_t quit_flag;

/* ---------- drawing helpers ---------- */
static void fontsel(cairo_t *cr, const char *fam, double size, int bold) {
    cairo_select_font_face(cr, fam, CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}
static double twidth(cairo_t *cr, const char *s, double size, int bold) {
    cairo_text_extents_t e; fontsel(cr, FONT, size, bold); cairo_text_extents(cr, s, &e); return e.x_advance;
}
static double text(cairo_t *cr, const char *s, double x, double y, double size, int bold) {
    fontsel(cr, FONT, size, bold); cairo_move_to(cr, x, y); cairo_show_text(cr, s); return twidth(cr, s, size, bold);
}
static void fit(cairo_t *cr, const char *s, double maxw, double size, int bold, char *out, size_t n) {
    snprintf(out, n, "%s", s);
    if (twidth(cr, out, size, bold) <= maxw) return;
    size_t l = strlen(out);
    while (l > 1) {
        l--; while (l > 0 && ((unsigned char)out[l] & 0xC0) == 0x80) l--;
        out[l] = 0; char t[260]; snprintf(t, sizeof t, "%s...", out);
        if (twidth(cr, t, size, bold) <= maxw) { snprintf(out, n, "%s", t); return; }
    }
}
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}
static void addhit(int x, int y, int w, int h, int id, int arg) { if (nhits < 600) hits[nhits++] = (Hit){x, y, w, h, id, arg}; }
/* style 0 outline, 1 dark, 2 red, 3 disabled outline */
static void button(cairo_t *cr, int x, int y, int w, int h, const char *label, int style, double size) {
    if (style == 0 || style == 3) { RGB(cr, style == 3 ? 0xbbbbbb : 0x555555); cairo_set_line_width(cr, 1.8); rrect(cr, x + 0.9, y + 0.9, w - 1.8, h - 1.8, 5); cairo_stroke(cr); }
    else { RGB(cr, style == 1 ? 0x555555 : 0xc0392b); rrect(cr, x, y, w, h, 5); cairo_fill(cr); }
    if (style == 1 || style == 2) cairo_set_source_rgb(cr, 1, 1, 1); else RGB(cr, style == 3 ? 0x888888 : 0x555555);
    double tw = twidth(cr, label, size, 1); text(cr, label, x + (w - tw) / 2, y + h / 2 + size * 0.36, size, 1);
}
static void draw_logo(cairo_t *cr, double x, double y, double s) {
    RGB(cr, 0x555555); cairo_set_line_width(cr, s * 0.07);
    cairo_new_sub_path(cr); cairo_arc(cr, x + s / 2, y + s * 0.34, s * 0.2, M_PI, 2 * M_PI); cairo_stroke(cr);
    rrect(cr, x + s * 0.06, y + s * 0.3, s * 0.88, s * 0.66, s * 0.08); cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1); double tw = twidth(cr, "TX", s * 0.36, 1); text(cr, "TX", x + (s - tw) / 2, y + s * 0.68, s * 0.36, 1);
}
static void app_icon(cairo_t *cr, const char *name, double x, double y, double s) {
    static const unsigned pal[] = {0x555555, 0x5f6b73, 0x4b5563, 0x6b6f76, 0x57606a, 0x62646a};
    unsigned h = 0; for (const char *c = name; *c; c++) h = h * 31 + (unsigned char)*c;
    RGB(cr, pal[h % 6]); rrect(cr, x, y, s, s, s * 0.2); cairo_fill(cr);
    char ch[2] = {(char)toupper((unsigned char)name[0]), 0};
    cairo_set_source_rgb(cr, 1, 1, 1); double tw = twidth(cr, ch, s * 0.5, 1); text(cr, ch, x + (s - tw) / 2, y + s * 0.68, s * 0.5, 1);
}
static void wrap(cairo_t *cr, const char *s, double x, double y, double maxw, double size, double lh) {
    char line[300] = "", word[100]; const char *p = s;
    while (*p) {
        int n = 0; while (p[n] && p[n] != ' ' && n < 99) { word[n] = p[n]; n++; } word[n] = 0; p += n; while (*p == ' ') p++;
        char t[400]; snprintf(t, sizeof t, "%s%s%s", line, line[0] ? " " : "", word);
        if (line[0] && twidth(cr, t, size, 0) > maxw) { text(cr, line, x, y, size, 0); y += lh; snprintf(line, sizeof line, "%s", word); }
        else snprintf(line, sizeof line, "%s", t);
    }
    if (line[0]) text(cr, line, x, y, size, 0);
}

/* ---------- catalog / state ---------- */
static int cmp_app(const void *a, const void *b) { return strcasecmp(((const App *)a)->name, ((const App *)b)->name); }
static void load_catalog(void) {
    const char *p = getenv("TXSTORE_CATALOG"); if (!p) p = "/usr/share/tx-os/store/catalog.txt";
    FILE *f = fopen(p, "r"); if (!f) return;
    char l[600];
    while (fgets(l, sizeof l, f) && napps < MAXA) {
        if (l[0] == '#') continue; l[strcspn(l, "\r\n")] = 0;
        char *fld[5]; int n = 0; char *c = l; fld[n++] = c;
        while (*c && n < 5) { if (*c == '|') { *c = 0; fld[n++] = c + 1; } c++; }
        if (n < 5) continue;
        App *a = &apps[napps++]; memset(a, 0, sizeof *a);
        snprintf(a->name, sizeof a->name, "%s", fld[0]); snprintf(a->pkg, sizeof a->pkg, "%s", fld[1]);
        snprintf(a->cmd, sizeof a->cmd, "%s", fld[2]); snprintf(a->cat, sizeof a->cat, "%s", fld[3]); snprintf(a->desc, sizeof a->desc, "%s", fld[4]);
        a->avail = 1;
    }
    fclose(f);
    qsort(apps, (size_t)napps, sizeof(App), cmp_app);
}
static int find_pkg(const char *pkg) { for (int i = 0; i < napps; i++) if (!strcmp(apps[i].pkg, pkg)) return i; return -1; }
static void reload_installed(void) {
    for (int i = 0; i < napps; i++) apps[i].installed = 0;
    FILE *f = popen("dpkg-query -W -f='${Package} ${Status}\\n' 2>/dev/null", "r"); if (!f) return;
    char l[200];
    while (fgets(l, sizeof l, f)) {
        if (!strstr(l, " install ok installed")) continue;
        char pk[80]; if (sscanf(l, "%79s", pk) != 1) continue;
        int i = find_pkg(pk); if (i >= 0) apps[i].installed = 1;
    }
    pclose(f);
}
static void reload_avail(void) {   /* hide apps that are not in the package lists (only when lists exist) */
    FILE *f = popen("apt-cache pkgnames 2>/dev/null", "r"); if (!f) return;
    static char seen[MAXA]; memset(seen, 0, sizeof seen); char l[120]; int total = 0;
    while (fgets(l, sizeof l, f)) { l[strcspn(l, "\r\n")] = 0; total++; int i = find_pkg(l); if (i >= 0) seen[i] = 1; }
    pclose(f);
    avail_known = total > 1000;
    for (int i = 0; i < napps; i++) apps[i].avail = avail_known ? seen[i] : 1;
}
static void refilter(void) {
    nvis = 0; char lq[64]; snprintf(lq, sizeof lq, "%s", q);
    for (int i = 0; i < napps; i++) {
        if (!apps[i].avail) continue;
        if (lq[0] && !strcasestr(apps[i].name, lq) && !strcasestr(apps[i].pkg, lq) && !strcasestr(apps[i].desc, lq) && !strcasestr(apps[i].cat, lq)) continue;
        vis[nvis++] = i;
    }
}
static int cmp_op(const void *a, const void *b) {
    const Op *x = a, *y = b;
    int ax = !strcmp(x->state, "running") || !strcmp(x->state, "paused"), ay = !strcmp(y->state, "running") || !strcmp(y->state, "paused");
    if (ax != ay) return ay - ax;
    return (int)(y->mtime - x->mtime);
}
static int progress_of(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, sz > 65536 ? sz - 65536 : 0, SEEK_SET);
    char l[300]; double dl = 0, pm = 0; int seen_pm = 0;
    while (fgets(l, sizeof l, f)) {
        double v; char k[16];
        if (sscanf(l, "%15[^:]:%*[^:]:%lf", k, &v) == 2) { if (!strcmp(k, "dlstatus")) dl = v; else if (!strcmp(k, "pmstatus")) { pm = v; seen_pm = 1; } }
    }
    fclose(f);
    double t = seen_pm ? 50 + pm / 2 : dl / 2; if (t > 99) t = 99; return (int)t;
}
static void scan_ops(void) {
    nops = 0; nactive = 0;
    DIR *d = opendir(sdir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && nops < MAXOP) {
        size_t l = strlen(e->d_name); if (l < 7 || strcmp(e->d_name + l - 6, ".state")) continue;
        char path[400]; snprintf(path, sizeof path, "%s/%s", sdir, e->d_name);
        FILE *f = fopen(path, "r"); if (!f) continue;
        Op *o = &ops[nops]; memset(o, 0, sizeof *o);
        snprintf(o->pkg, sizeof o->pkg, "%.*s", (int)(l - 6), e->d_name);
        char a[40] = "", b[40] = ""; if (fgets(a, sizeof a, f)) a[strcspn(a, "\r\n")] = 0; if (fgets(b, sizeof b, f)) b[strcspn(b, "\r\n")] = 0; fclose(f);
        snprintf(o->state, sizeof o->state, "%s", a); snprintf(o->op, sizeof o->op, "%s", b);
        struct stat st; o->mtime = stat(path, &st) == 0 ? st.st_mtime : 0;
        int act = !strcmp(o->state, "running") || !strcmp(o->state, "paused");
        if (!act && o->mtime <= hide_upto) continue;
        int ai = find_pkg(o->pkg); snprintf(o->name, sizeof o->name, "%s", ai >= 0 ? apps[ai].name : o->pkg);
        if (act) { char pp[400]; snprintf(pp, sizeof pp, "%s/%s.prog", sdir, o->pkg); o->pct = progress_of(pp); nactive++; }
        nops++;
    }
    closedir(d);
    qsort(ops, (size_t)nops, sizeof(Op), cmp_op);
}
static Op *op_for(const char *pkg) {
    for (int i = 0; i < nops; i++) if (!strcmp(ops[i].pkg, pkg) && (!strcmp(ops[i].state, "running") || !strcmp(ops[i].state, "paused"))) return &ops[i];
    return NULL;
}
static void ops_signature(char *out, size_t n) {
    out[0] = 0; size_t used = 0;
    for (int i = 0; i < nops && used + 80 < n; i++) used += (size_t)snprintf(out + used, n - used, "%s:%s:%d:%ld;", ops[i].pkg, ops[i].state, ops[i].pct, (long)ops[i].mtime);
}

/* ---------- actions ---------- */
static void on_chld(int s) { (void)s; while (waitpid(-1, NULL, WNOHANG) > 0) {} }
static void spawn(const char *cmd) {
    pid_t p = fork();
    if (p == 0) { setsid(); execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(1); }
}
static void sanitize(const char *in, char *out, size_t n) {
    size_t j = 0; for (; *in && j + 1 < n; in++) out[j++] = (isalnum((unsigned char)*in) || strchr(" .-_()+", *in)) ? *in : '_';
    out[j] = 0;
}
static void run_in_terminal(const char *title, const char *body, const char *tag) {
    char dir[80], path[200], t[120], cmd[700];
    snprintf(dir, sizeof dir, "/tmp/txstore-%d", (int)getuid()); mkdir(dir, 0700);
    snprintf(path, sizeof path, "%s/%s.sh", dir, tag);
    FILE *f = fopen(path, "w"); if (!f) return;
    fprintf(f, "#!/bin/bash\n%s\nrc=$?\necho\n[ $rc = 0 ] && echo 'Finished.' || echo \"Stopped (exit code $rc).\"\nread -r -p 'Press Enter to close this window...' _\n", body);
    fclose(f); chmod(path, 0700);
    sanitize(title, t, sizeof t);
    snprintf(cmd, sizeof cmd, "if command -v lxterminal >/dev/null 2>&1; then lxterminal -t '%s' -e '%s'; else xterm -T '%s' -e '%s'; fi", t, path, t, path);
    spawn(cmd);
}
static void start_op(int ai, const char *op) {
    App *a = &apps[ai]; char title[140], body[600], tag[120], nm[80];
    int rm = !strcmp(op, "remove"); sanitize(a->name, nm, sizeof nm);
    snprintf(title, sizeof title, "TX STORE - %s %s", rm ? "UNINS." : "INS.", a->name);
    snprintf(body, sizeof body, "echo 'TX Store: %s %s'\necho '$ sudo apt %s %s'\necho\nsudo /usr/local/sbin/txos-store %s %s",
             rm ? "removing" : "installing", nm, rm ? "remove" : "install", a->pkg, op, a->pkg);
    snprintf(tag, sizeof tag, "%s-%s", op, a->pkg);
    run_in_terminal(title, body, tag);
}
static void open_app(int ai) {
    const char *c = apps[ai].cmd;
    if (!strncmp(c, "term:", 5)) { char t[100], b[300], tag[100]; snprintf(t, sizeof t, "TX STORE - %s", apps[ai].name); snprintf(b, sizeof b, "%s", c + 5); snprintf(tag, sizeof tag, "open-%s", apps[ai].pkg); run_in_terminal(t, b, tag); }
    else { char cmd[200]; snprintf(cmd, sizeof cmd, "%s >/dev/null 2>&1", c); spawn(cmd); }
}
static void op_ctl(const char *what, const char *pkg) {
    char cmd[200]; snprintf(cmd, sizeof cmd, "sudo /usr/local/sbin/txos-store %s %s >/dev/null 2>&1", what, pkg); spawn(cmd);
}
static void own_clip(const char *s) {
    snprintf(clip, sizeof clip, "%s", s); XSetSelectionOwner(dpy, A_clip, win, CurrentTime);
}
static void set_title(void) {
    char t[120];
    if (page == P_DETAIL && sel_app >= 0) snprintf(t, sizeof t, "TX STORE - %s", apps[sel_app].name);
    else if (page == P_DL) snprintf(t, sizeof t, "TX STORE - DOWNLOADS");
    else snprintf(t, sizeof t, "TX STORE - MENU");
    XChangeProperty(dpy, win, A_name, A_utf8, 8, PropModeReplace, (unsigned char *)t, (int)strlen(t));
    XStoreName(dpy, win, t);
}
static int content_h(void) { return nvis * ROW_H; }
static void clamp_scroll(void) { int mx = content_h() - (H - TB_H); if (mx < 0) mx = 0; if (scroll_y > mx) scroll_y = mx; if (scroll_y < 0) scroll_y = 0; }

/* ---------- pages ---------- */
static void install_buttons(cairo_t *cr, int ai, int xr, int y, int compact) {
    App *a = &apps[ai]; Op *o = op_for(a->pkg);
    if (o) {
        char l[40]; snprintf(l, sizeof l, "%s %d%%", !strcmp(o->op, "remove") ? "Removing" : !strcmp(o->state, "paused") ? "Paused" : "Installing", o->pct);
        button(cr, xr - 150, y, 150, 36, l, 3, 14); addhit(xr - 150, y, 150, 36, H_DL, 0);
    } else if (a->installed) {
        int tx = xr - 34; RGB(cr, confirm_trash == ai ? 0xc0392b : 0x555555);
        if (confirm_trash == ai) { button(cr, xr - 96, y, 96, 36, "Remove?", 2, 14); addhit(xr - 96, y, 96, 36, H_TRASH, ai); tx = xr - 106; }
        else {
            cairo_set_line_width(cr, 2.2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, tx + 6, y + 11); cairo_line_to(cr, tx + 26, y + 11); cairo_stroke(cr);
            cairo_move_to(cr, tx + 12, y + 11); cairo_line_to(cr, tx + 12, y + 8); cairo_line_to(cr, tx + 20, y + 8); cairo_line_to(cr, tx + 20, y + 11); cairo_stroke(cr);
            cairo_move_to(cr, tx + 8, y + 13); cairo_line_to(cr, tx + 10, y + 31); cairo_line_to(cr, tx + 22, y + 31); cairo_line_to(cr, tx + 24, y + 13); cairo_stroke(cr);
            addhit(tx, y, 34, 36, H_TRASH, ai);
        }
        RGB(cr, 0x2e9e5b); cairo_new_sub_path(cr); cairo_arc(cr, tx - 22, y + 18, 13, 0, 2 * M_PI); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2.6); cairo_move_to(cr, tx - 28, y + 18); cairo_line_to(cr, tx - 23, y + 23); cairo_line_to(cr, tx - 16, y + 13); cairo_stroke(cr);
        int bx = tx - 22 - 13 - 12 - 92; button(cr, bx, y, 92, 36, "OPEN", 0, 14); addhit(bx, y, 92, 36, H_OPEN, ai);
    } else { button(cr, xr - 108, y, 108, 36, "Install", 1, 15); addhit(xr - 108, y, 108, 36, H_INSTALL, ai); }
    (void)compact;
}

static void draw_list(cairo_t *cr) {
    clamp_scroll();
    if (!nvis) { RGB(cr, 0x888888); text(cr, napps ? "No apps found." : "App catalog not found.", 28, TB_H + 60, 18, 0); return; }
    for (int k = 0; k < nvis; k++) {
        int ry = TB_H + k * ROW_H - scroll_y; if (ry + ROW_H < TB_H || ry > H) continue;
        int ai = vis[k]; App *a = &apps[ai];
        RGB(cr, 0xe6e9eb); cairo_rectangle(cr, 0, ry + ROW_H - 1, W, 1); cairo_fill(cr);
        addhit(0, ry, W, ROW_H, H_ROW, ai);
        app_icon(cr, a->name, 20, ry + 14, 56);
        char buf[200]; RGB(cr, 0x555555); fit(cr, a->name, W - 100 - 290, 22, 1, buf, sizeof buf); text(cr, buf, 92, ry + 40, 22, 1);
        RGB(cr, 0x888888); fit(cr, a->desc, W - 100 - 290, 13, 0, buf, sizeof buf); text(cr, buf, 92, ry + 62, 13, 0);
        install_buttons(cr, ai, W - 24 - 10, ry + 24, 0);
    }
    int ch = content_h(), vh = H - TB_H;
    if (ch > vh) {
        double th = (double)vh * vh / ch; if (th < 30) th = 30; double ty = TB_H + (double)scroll_y / (ch - vh) * (vh - th);
        RGB(cr, 0xf0f1f2); cairo_rectangle(cr, W - 10, TB_H, 10, vh); cairo_fill(cr);
        RGB(cr, 0x777777); rrect(cr, W - 9, ty + 1, 8, th - 2, 4); cairo_fill(cr);
        addhit(W - 12, TB_H, 12, vh, H_TRACK, 0);
    }
}

static void draw_detail(cairo_t *cr) {
    if (sel_app < 0) return; App *a = &apps[sel_app];
    app_icon(cr, a->name, 28, TB_H + 28, 88);
    char buf[200]; RGB(cr, 0x555555); fit(cr, a->name, W - 150 - 190, 34, 1, buf, sizeof buf); text(cr, buf, 134, TB_H + 76, 34, 1);
    RGB(cr, 0x888888); snprintf(buf, sizeof buf, "%s  -  package: %s", a->cat, a->pkg); text(cr, buf, 134, TB_H + 102, 14, 0);
    install_buttons(cr, sel_app, W - 28, TB_H + 44, 0);
    RGB(cr, 0x555555); wrap(cr, a->desc, 28, TB_H + 170, W - 56, 20, 28);
    int sy = TB_H + 250;
    RGB(cr, 0x555555); text(cr, "Terminal script", 28, sy, 15, 1);
    time_t now = time(NULL); int copied = now < copied_until;
    button(cr, W - 28 - 96, sy - 24, 96, 32, copied ? "Copied" : "COPY", copied ? 3 : 0, 13); addhit(W - 28 - 96, sy - 24, 96, 32, H_COPY, 0);
    RGB(cr, 0xf2f4f5); rrect(cr, 28, sy + 14, W - 56, 56, 8); cairo_fill(cr);
    char script[200]; snprintf(script, sizeof script, "sudo apt install %s", a->pkg);
    fontsel(cr, "DejaVu Sans Mono", 15, 0); RGB(cr, 0x333333); cairo_move_to(cr, 44, sy + 48); cairo_show_text(cr, script);
    RGB(cr, 0x888888); wrap(cr, "Install opens a terminal window and runs this command for you. Progress also shows on the Downloads page.", 28, sy + 104, W - 56, 14, 20);
}

static void draw_downloads(cairo_t *cr) {
    RGB(cr, 0x555555); text(cr, "Downloads", 28, TB_H + 44, 26, 1);
    int fin = 0; for (int i = 0; i < nops; i++) if (strcmp(ops[i].state, "running") && strcmp(ops[i].state, "paused")) fin++;
    if (fin) { button(cr, W - 28 - 130, TB_H + 18, 130, 34, "Clear finished", 0, 13); addhit(W - 28 - 130, TB_H + 18, 130, 34, H_CLEAR, 0); }
    if (!nops) { RGB(cr, 0x888888); text(cr, "Nothing here yet. Installs and removals will show up here.", 28, TB_H + 100, 15, 0); return; }
    for (int i = 0; i < nops; i++) {
        Op *o = &ops[i]; int y = TB_H + 70 + i * 96 - dl_scroll; if (y + 90 < TB_H || y > H) continue;
        int act = !strcmp(o->state, "running") || !strcmp(o->state, "paused"), rm = !strcmp(o->op, "remove");
        char t[140]; const char *col;
        if (act) snprintf(t, sizeof t, "%s %s", rm ? "Removing" : "Installing", o->name);
        else if (!strcmp(o->state, "done")) snprintf(t, sizeof t, "%s %s", rm ? "Removed" : "Installed", o->name);
        else if (!strcmp(o->state, "cancelled")) snprintf(t, sizeof t, "Cancelled %s", o->name);
        else snprintf(t, sizeof t, "Failed: %s", o->name);
        col = !strcmp(o->state, "done") ? "g" : !strcmp(o->state, "failed") ? "r" : "n";
        RGB(cr, 0xe6e9eb); cairo_rectangle(cr, 28, y + 88, W - 56, 1); cairo_fill(cr);
        if (col[0] == 'g') RGB(cr, 0x2e9e5b); else if (col[0] == 'r') RGB(cr, 0xc0392b); else RGB(cr, 0x555555);
        char buf[200]; fit(cr, t, W - 56 - (act ? 200 : 0), 19, 1, buf, sizeof buf); text(cr, buf, 28, y + 28, 19, 1);
        if (act) {
            int paused = !strcmp(o->state, "paused");
            RGB(cr, 0x555555); cairo_set_line_width(cr, 1.8); rrect(cr, W - 28 - 130 - 46, y + 8, 40, 30, 5); cairo_stroke(cr);
            if (paused) { cairo_move_to(cr, W - 28 - 130 - 33, y + 15); cairo_line_to(cr, W - 28 - 130 - 33, y + 31); cairo_line_to(cr, W - 28 - 130 - 19, y + 23); cairo_close_path(cr); cairo_fill(cr); }
            else { cairo_rectangle(cr, W - 28 - 130 - 33, y + 15, 5, 16); cairo_rectangle(cr, W - 28 - 130 - 22, y + 15, 5, 16); cairo_fill(cr); }
            addhit(W - 28 - 130 - 46, y + 8, 40, 30, H_PAUSE, i);
            button(cr, W - 28 - 124, y + 8, 124, 30, "Cancel", 0, 14); addhit(W - 28 - 124, y + 8, 124, 30, H_CANCEL, i);
            RGB(cr, 0xe3e6e9); rrect(cr, 28, y + 50, W - 56 - 56, 12, 6); cairo_fill(cr);
            RGB(cr, 0x555555); rrect(cr, 28, y + 50, (W - 112) * o->pct / 100.0, 12, 6); cairo_fill(cr);
            char p[16]; snprintf(p, sizeof p, "%d%%", o->pct); RGB(cr, 0x555555); text(cr, p, W - 28 - twidth(cr, p, 15, 1), y + 62, 15, 1);
            RGB(cr, 0x888888); text(cr, paused ? "Paused" : (o->pct ? "Working..." : "Preparing..."), 28, y + 82, 12, 0);
        } else { RGB(cr, 0x888888); text(cr, !strcmp(o->state, "failed") ? "See the terminal window for details." : "Finished.", 28, y + 52, 13, 0); }
    }
}

static void draw_toolbar(cairo_t *cr) {
    RGB(cr, 0xfdfdfd); cairo_rectangle(cr, 0, 0, W, TB_H); cairo_fill(cr);
    RGB(cr, 0xd5d8db); cairo_rectangle(cr, 0, TB_H - 1, W, 1); cairo_fill(cr);
    draw_logo(cr, 14, 10, 44); addhit(0, 0, 70, TB_H, H_LOGO, 0);
    int sx = 72, sw = W - 72 - 140;
    RGB(cr, 0xf2f4f5); rrect(cr, sx, 14, sw, 36, 18); cairo_fill(cr);
    if (q[0]) { RGB(cr, 0x555555); char buf[100]; fit(cr, q, sw - 70, 16, 0, buf, sizeof buf); double tw = text(cr, buf, sx + 18, 38, 16, 0); cairo_rectangle(cr, sx + 18 + tw + 2, 22, 1.5, 20); cairo_fill(cr); }
    else { RGB(cr, 0xaaaaaa); text(cr, "SEARCH", sx + 18, 38, 15, 0); }
    RGB(cr, 0x555555); cairo_set_line_width(cr, 2.4); cairo_new_sub_path(cr); cairo_arc(cr, sx + sw - 34, 30, 7, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_move_to(cr, sx + sw - 29, 35); cairo_line_to(cr, sx + sw - 22, 42); cairo_stroke(cr);
    addhit(sx, 14, sw, 36, H_SEARCH, 0);
    RGB(cr, 0xd5d8db); cairo_rectangle(cr, W - 130, 10, 1, TB_H - 20); cairo_fill(cr);
    RGB(cr, 0x555555); cairo_set_line_width(cr, 2.8); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double ax = W - 40; cairo_move_to(cr, ax, 18); cairo_line_to(cr, ax, 40); cairo_move_to(cr, ax - 9, 32); cairo_line_to(cr, ax, 41); cairo_line_to(cr, ax + 9, 32); cairo_stroke(cr);
    cairo_move_to(cr, ax - 12, 47); cairo_line_to(cr, ax + 12, 47); cairo_stroke(cr);
    if (nactive > 0) {
        RGB(cr, 0x555555); cairo_set_line_width(cr, 2); cairo_new_sub_path(cr); cairo_arc(cr, W - 88, 32, 13, 0, 2 * M_PI); cairo_stroke(cr);
        char n[8]; snprintf(n, sizeof n, "%d", nactive); double tw = twidth(cr, n, 15, 1); text(cr, n, W - 88 - tw / 2, 38, 15, 1);
    }
    addhit(W - 130, 0, 130, TB_H, H_DL, 0);
}

static void draw(void) {
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), W, H);
    cairo_t *cr = cairo_create(s); cairo_push_group(cr);
    RGB(cr, 0xfdfdfd); cairo_paint(cr);
    nhits = 0;
    if (page == P_LIST) draw_list(cr); else if (page == P_DETAIL) draw_detail(cr); else draw_downloads(cr);
    draw_toolbar(cr);
    cairo_pop_group_to_source(cr); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
}

static void click(int x, int y) {
    for (int i = nhits - 1; i >= 0; i--) {
        Hit *h = &hits[i]; if (x < h->x || x >= h->x + h->w || y < h->y || y >= h->y + h->h) continue;
        int arg = h->arg;
        if (h->id != H_TRASH) confirm_trash = -1;
        switch (h->id) {
        case H_LOGO: page = P_LIST; break;
        case H_DL: page = P_DL; dl_scroll = 0; break;
        case H_ROW: sel_app = arg; page = P_DETAIL; break;
        case H_INSTALL: start_op(arg, "install"); break;
        case H_OPEN: open_app(arg); break;
        case H_TRASH:
            if (confirm_trash == arg) { confirm_trash = -1; start_op(arg, "remove"); }
            else { confirm_trash = arg; confirm_until = time(NULL) + 4; }
            break;
        case H_COPY: if (sel_app >= 0) { char sc[200]; snprintf(sc, sizeof sc, "sudo apt install %s", apps[sel_app].pkg); own_clip(sc); copied_until = time(NULL) + 2; } break;
        case H_PAUSE: if (arg < nops) op_ctl(!strcmp(ops[arg].state, "paused") ? "resume" : "pause", ops[arg].pkg); break;
        case H_CANCEL: if (arg < nops) op_ctl("cancel", ops[arg].pkg); break;
        case H_CLEAR: hide_upto = time(NULL); scan_ops(); break;
        case H_TRACK: { int vh = H - TB_H, ch = content_h(); if (ch > vh) { scroll_y = (int)((double)(y - TB_H) / vh * (ch - vh) - vh / 2.0); clamp_scroll(); } break; }
        default: break;
        }
        set_title(); return;
    }
    confirm_trash = -1;
}
static void wheel(int up) {
    int d = up ? -50 : 50;
    if (page == P_LIST) { scroll_y += d; clamp_scroll(); }
    else if (page == P_DL) { dl_scroll += d; int mx = 70 + nops * 96 - (H - TB_H); if (mx < 0) mx = 0; if (dl_scroll > mx) dl_scroll = mx; if (dl_scroll < 0) dl_scroll = 0; }
}
static void key(XKeyEvent *k) {
    char buf[32] = ""; KeySym ks = NoSymbol; int n;
    if (xic) { Status st; n = Xutf8LookupString(xic, k, buf, sizeof buf - 1, &ks, &st); if (st == XBufferOverflow) n = 0; }
    else n = XLookupString(k, buf, sizeof buf - 1, &ks, NULL);
    if (ks == XK_Escape) { q[0] = 0; refilter(); scroll_y = 0; return; }
    if (ks == XK_BackSpace) {
        size_t l = strlen(q); if (l > 0) { l--; while (l > 0 && ((unsigned char)q[l] & 0xC0) == 0x80) l--; q[l] = 0; }
        page = P_LIST; refilter(); scroll_y = 0; set_title(); return;
    }
    if (ks == XK_Prior || ks == XK_Page_Up) { wheel(1); return; }
    if (ks == XK_Next || ks == XK_Page_Down) { wheel(0); return; }
    if (n > 0 && n < (int)sizeof buf && (unsigned char)buf[0] >= 32 && buf[0] != 127 && strlen(q) + (size_t)n < sizeof q - 1) {
        buf[n] = 0; strcat(q, buf); page = P_LIST; refilter(); scroll_y = 0; set_title();
    }
}
static void selection_request(XSelectionRequestEvent *r) {
    XSelectionEvent s; memset(&s, 0, sizeof s);
    s.type = SelectionNotify; s.display = r->display; s.requestor = r->requestor; s.selection = r->selection; s.target = r->target; s.time = r->time; s.property = None;
    if (r->selection == A_clip && clip[0]) {
        if (r->target == A_targets) { Atom t[3] = {A_targets, A_utf8, XA_STRING}; XChangeProperty(dpy, r->requestor, r->property, XA_ATOM, 32, PropModeReplace, (unsigned char *)t, 3); s.property = r->property; }
        else if (r->target == A_utf8 || r->target == XA_STRING) { XChangeProperty(dpy, r->requestor, r->property, r->target, 8, PropModeReplace, (unsigned char *)clip, (int)strlen(clip)); s.property = r->property; }
    }
    XSendEvent(dpy, r->requestor, False, 0, (XEvent *)&s);
}

int main(void) {
    setlocale(LC_ALL, "");
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "txstore: no display\n"); return 1; }
    scr = DefaultScreen(dpy); SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_chld; sa.sa_flags = SA_RESTART | SA_NOCLDSTOP; sigaction(SIGCHLD, &sa, NULL);
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);
    sdir = getenv("TXSTORE_STATE_DIR"); if (!sdir) sdir = "/run/txos-store";
    if (W > SW - 20) W = SW - 20; if (H > SH - 80) H = SH - 80;
    load_catalog(); reload_installed(); reload_avail(); refilter(); scan_ops();

    int x = (SW - W) / 2, y = (SH - 40 - H) / 2; if (x < 0) x = 0; if (y < 0) y = 0;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), x, y, W, H, 0, 0, 0xfdfdfd);
    A_name = XInternAtom(dpy, "_NET_WM_NAME", False); A_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    A_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False); A_clip = XInternAtom(dpy, "CLIPBOARD", False); A_targets = XInternAtom(dpy, "TARGETS", False);
    set_title();
    XSizeHints h; memset(&h, 0, sizeof h); h.flags = USPosition | PPosition | PSize; h.x = x; h.y = y; h.width = W; h.height = H;
    XSetWMNormalHints(dpy, win, &h); XSetWMProtocols(dpy, win, &A_delete, 1);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask);
    if (XSupportsLocale()) {
        XSetLocaleModifiers(""); XIM xim = XOpenIM(dpy, NULL, NULL, NULL);
        if (xim) xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, XNFocusWindow, win, NULL);
    }
    XMapWindow(dpy, win);

    int xfd = ConnectionNumber(dpy);
    while (!quit_flag) {
        XEvent e;
        while (XPending(dpy)) {
            XNextEvent(dpy, &e);
            if (XFilterEvent(&e, None)) continue;
            if (e.type == Expose && e.xexpose.count == 0) draw();
            else if (e.type == ConfigureNotify) { if (e.xconfigure.width != W || e.xconfigure.height != H) { W = e.xconfigure.width; H = e.xconfigure.height; clamp_scroll(); } draw(); }
            else if (e.type == ButtonPress && e.xbutton.button == Button1) { click(e.xbutton.x, e.xbutton.y); draw(); }
            else if (e.type == ButtonPress && (e.xbutton.button == Button4 || e.xbutton.button == Button5)) { wheel(e.xbutton.button == Button4); draw(); }
            else if (e.type == KeyPress) { key(&e.xkey); draw(); }
            else if (e.type == SelectionRequest) selection_request(&e.xselectionrequest);
            else if (e.type == SelectionClear) clip[0] = 0;
            else if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == A_delete) quit_flag = 1;
        }
        if (quit_flag) break;
        XFlush(dpy);
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds); struct timeval tv = {0, 600000};
        if (select(xfd + 1, &fds, NULL, NULL, &tv) == 0) {
            int was_active = nactive; scan_ops();
            char sig[2048]; ops_signature(sig, sizeof sig);
            int redraw = strcmp(sig, sig_prev) != 0; snprintf(sig_prev, sizeof sig_prev, "%s", sig);
            if (nactive < was_active || (redraw && nactive == 0)) { reload_installed(); reload_avail(); refilter(); clamp_scroll(); }
            time_t now = time(NULL);
            if (copied_until && now >= copied_until) { copied_until = 0; redraw = 1; }
            if (confirm_trash >= 0 && now >= confirm_until) { confirm_trash = -1; redraw = 1; }
            if (redraw) draw();
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
