/*
 * txsetup - TX OS first-run setup. Asks which apps to download (apt) and which
 * desktop background to use. Applies the background live (SIGUSR2 to txdesk).
 */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <cairo/cairo.h>
#include <cairo/cairo-xlib.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

#define W 560
#define H 604
#define RGB(cr, hex) cairo_set_source_rgb(cr, ((hex) >> 16 & 255) / 255.0, ((hex) >> 8 & 255) / 255.0, ((hex) & 255) / 255.0)

typedef struct { const char *name, *desc, *pkgs; int need, on, dis; } App;
static App apps[] = {
    {"Dillo", "Tiny, very fast web browser", "dillo", 8, 1, 0},
    {"PCManFM", "File manager", "pcmanfm", 40, 0, 0},
    {"MuPDF", "PDF viewer", "mupdf", 25, 0, 0},
    {"Firefox ESR", "Full web browser (wants 512 MB+ RAM)", "firefox-esr", 380, 0, 0},
    {"LibreOffice", "Writer, Calc, Impress (wants 1 GB+ RAM)", "libreoffice-writer libreoffice-calc libreoffice-impress", 800, 0, 0},
};
#define NAPPS ((int)(sizeof apps / sizeof apps[0]))
typedef struct { const char *name; unsigned top, bot; } Theme;
static Theme th[] = {
    {"Mist", 0xfdfdfd, 0xc5d0d8}, {"Sky", 0xf4f9ff, 0x8fb8e8}, {"Mint", 0xf6fff9, 0x8fd1ae}, {"Sand", 0xfffaf2, 0xe0c28f},
    {"Rose", 0xfff5f7, 0xe8a0b4}, {"Lavender", 0xf8f5ff, 0xb7a3e3}, {"Graphite", 0xe6e6e6, 0x8a8a8a}, {"Ocean", 0xeef6fb, 0x5b9bd5},
};
#define NTH 8

static Display *dpy; static int scr, SW, SH;
static Window win;
static int sel_theme, state, free_mb, ram_mb, phase;   /* state: 0 form, 1 installing, 2 ok, 3 failed */
static FILE *pp; static int pfd;
static char lines[24][130]; static int nl; static char cur[300]; static int curlen;
static Atom A_name, A_utf8, A_proto, A_delete;

static void fontsel(cairo_t *cr, const char *fam, double size, int bold) {
    cairo_select_font_face(cr, fam, CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}
static double text(cairo_t *cr, const char *s, double x, double y, double size, int bold) {
    cairo_text_extents_t e; fontsel(cr, "Oswald", size, bold);
    cairo_move_to(cr, x, y); cairo_show_text(cr, s); cairo_text_extents(cr, s, &e); return e.x_advance;
}
static double twidth(cairo_t *cr, const char *s, double size, int bold) {
    cairo_text_extents_t e; fontsel(cr, "Oswald", size, bold); cairo_text_extents(cr, s, &e); return e.x_advance;
}
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}
static void button(cairo_t *cr, int x, int y, int w, int h, const char *label, int primary) {
    if (primary) { RGB(cr, 0x555555); rrect(cr, x, y, w, h, 6); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); }
    else { RGB(cr, 0x999999); cairo_set_line_width(cr, 1.5); rrect(cr, x + 0.75, y + 0.75, w - 1.5, h - 1.5, 6); cairo_stroke(cr); RGB(cr, 0x555555); }
    double tw = twidth(cr, label, 16, 1); text(cr, label, x + (w - tw) / 2, y + h / 2 + 6, 16, 1);
}

/* layout */
#define ROW_Y 128
#define ROW_H 54
#define SW_Y 426
#define BTN_Y 544
#define BTN_H 44

static int selected_count(void) { int n = 0; for (int i = 0; i < NAPPS; i++) n += apps[i].on; return n; }

static void draw(void) {
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), W, H);
    cairo_t *cr = cairo_create(s); cairo_push_group(cr);
    RGB(cr, 0xfdfdfd); cairo_paint(cr);
    if (state == 0) {
        RGB(cr, 0x555555); text(cr, "Welcome to TX OS", 28, 54, 30, 1);
        RGB(cr, 0x888888); text(cr, "Choose apps to download and pick a background.", 28, 80, 14, 0);
        RGB(cr, 0x888888); text(cr, "APPS", 28, 116, 13, 1);
        for (int i = 0; i < NAPPS; i++) {
            int y = ROW_Y + i * ROW_H; App *a = &apps[i];
            if (a->on) { RGB(cr, 0x555555); rrect(cr, 28, y + 10, 24, 24, 5); cairo_fill(cr);
                cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2.6); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_move_to(cr, 34, y + 22); cairo_line_to(cr, 39, y + 27); cairo_line_to(cr, 47, y + 16); cairo_stroke(cr); }
            else { if (a->dis) RGB(cr, 0xcccccc); else RGB(cr, 0x555555); cairo_set_line_width(cr, 2); rrect(cr, 29, y + 11, 22, 22, 5); cairo_stroke(cr); }
            if (a->dis) RGB(cr, 0xaaaaaa); else RGB(cr, 0x555555);
            text(cr, a->name, 66, y + 22, 17, 1);
            RGB(cr, a->dis ? 0xbbbbbb : 0x888888); text(cr, a->desc, 66, y + 42, 12, 0);
            char r[40]; if (a->dis) snprintf(r, sizeof r, "not enough space"); else snprintf(r, sizeof r, "~%d MB", a->need);
            if (a->dis) RGB(cr, 0xc0392b); else RGB(cr, 0x888888);
            text(cr, r, W - 28 - twidth(cr, r, 13, 0), y + 28, 13, 0);
        }
        char hdr[60]; snprintf(hdr, sizeof hdr, "BACKGROUND  -  %s", th[sel_theme].name);
        RGB(cr, 0x888888); text(cr, hdr, 28, SW_Y - 10, 13, 1);
        for (int i = 0; i < NTH; i++) {
            int x = 28 + i * 64;
            cairo_pattern_t *g = cairo_pattern_create_linear(0, SW_Y, 0, SW_Y + 44);
            unsigned t = th[i].top, b = th[i].bot;
            cairo_pattern_add_color_stop_rgb(g, 0, (t >> 16 & 255) / 255.0, (t >> 8 & 255) / 255.0, (t & 255) / 255.0);
            cairo_pattern_add_color_stop_rgb(g, 1, (b >> 16 & 255) / 255.0, (b >> 8 & 255) / 255.0, (b & 255) / 255.0);
            cairo_set_source(cr, g); rrect(cr, x, SW_Y, 56, 44, 8); cairo_fill(cr); cairo_pattern_destroy(g);
            RGB(cr, i == sel_theme ? 0x555555 : 0xd5d8db); cairo_set_line_width(cr, i == sel_theme ? 3 : 1);
            rrect(cr, x, SW_Y, 56, 44, 8); cairo_stroke(cr);
        }
        char info[120]; snprintf(info, sizeof info, "Free space: %d MB     RAM: %d MB", free_mb, ram_mb);
        RGB(cr, 0x888888); text(cr, info, 28, 500, 13, 0);
        text(cr, "Live session: downloaded apps stay in RAM until you reboot.", 28, 520, 13, 0);
        button(cr, 28, BTN_Y, 150, BTN_H, "Skip", 0);
        button(cr, W - 28 - 220, BTN_Y, 220, BTN_H, selected_count() ? "Install & Apply" : "Apply", 1);
    } else {
        const char *title = state == 1 ? "Installing..." : state == 2 ? "All set!" : "Something went wrong";
        RGB(cr, 0x555555); text(cr, title, 28, 54, 30, 1);
        char sub[200] = "";
        if (state == 1) { snprintf(sub, sizeof sub, "Downloading: "); for (int i = 0; i < NAPPS; i++) if (apps[i].on) { strncat(sub, apps[i].name, 60); strcat(sub, "  "); } }
        else if (state == 2) snprintf(sub, sizeof sub, "New apps now appear in the TX menu.");
        else snprintf(sub, sizeof sub, "Check your network (Wi-Fi icon in the panel), then try again.");
        RGB(cr, 0x888888); text(cr, sub, 28, 82, 14, 0);
        RGB(cr, 0xe3e6e9); rrect(cr, 28, 104, W - 56, 8, 4); cairo_fill(cr);
        if (state == 1) { cairo_save(cr); rrect(cr, 28, 104, W - 56, 8, 4); cairo_clip(cr);
            RGB(cr, 0x555555); double px = 28 + fmod(phase * 14.0, W - 56 + 140) - 140; rrect(cr, px, 104, 140, 8, 4); cairo_fill(cr); cairo_restore(cr); }
        else { if (state == 2) RGB(cr, 0x2e9e5b); else RGB(cr, 0xc0392b); rrect(cr, 28, 104, W - 56, 8, 4); cairo_fill(cr); }
        RGB(cr, 0xf2f4f5); rrect(cr, 28, 132, W - 56, 392, 8); cairo_fill(cr);
        RGB(cr, 0x555555);
        int first = nl > 23 ? nl - 23 : 0;
        for (int i = first, y = 156; i < nl; i++, y += 16) {
            fontsel(cr, "DejaVu Sans Mono", 11, 0); cairo_move_to(cr, 40, y); cairo_show_text(cr, lines[i % 24]);
        }
        if (state == 2) button(cr, W - 28 - 180, BTN_Y, 180, BTN_H, "Finish", 1);
        if (state == 3) { button(cr, 28, BTN_Y, 150, BTN_H, "Close", 0); button(cr, W - 28 - 180, BTN_Y, 180, BTN_H, "Try again", 1); }
    }
    cairo_pop_group_to_source(cr); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
}

/* ---------- actions ---------- */
static void cfgpath(char *out, size_t n, const char *f) {
    const char *h = getenv("HOME"); snprintf(out, n, "%s/.config/txdesk/%s", h ? h : "", f);
}
static void mkcfg(void) {
    char p[300]; const char *h = getenv("HOME"); snprintf(p, sizeof p, "%s/.config", h ? h : ""); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/.config/txdesk", h ? h : ""); mkdir(p, 0755);
}
static void save_bg(int i) {
    mkcfg(); char path[300], keep[8192] = ""; cfgpath(path, sizeof path, "config");
    FILE *f = fopen(path, "r");
    if (f) { char l[400]; while (fgets(l, sizeof l, f)) if (strncmp(l, "background=", 11) && strlen(keep) + strlen(l) < sizeof keep - 1) strcat(keep, l); fclose(f); }
    f = fopen(path, "w"); if (!f) return;
    fputs(keep, f); fprintf(f, "background=#%06x|#%06x\n", th[i].top, th[i].bot); fclose(f);
    if (system("pkill -USR2 -x txdesk >/dev/null 2>&1") != 0) {}
}
static void mark_done(void) { mkcfg(); char p[300]; cfgpath(p, sizeof p, "setup-done"); FILE *f = fopen(p, "w"); if (f) fclose(f); }
static void push_line(void) {
    if (!curlen) return; cur[curlen] = 0;
    snprintf(lines[nl % 24], sizeof lines[0], "%.110s", cur); nl++; curlen = 0;
}
static void start_install(void) {
    char pk[600] = "";
    for (int i = 0; i < NAPPS; i++) if (apps[i].on) { strcat(pk, apps[i].pkgs); strcat(pk, " "); }
    char cmd[900];
    snprintf(cmd, sizeof cmd, "(sudo apt-get update && sudo apt-get install -y --no-install-recommends %s) 2>&1 < /dev/null", pk);
    nl = 0; curlen = 0; state = 1; pp = popen(cmd, "r");
    if (!pp) { state = 3; snprintf(lines[0], sizeof lines[0], "could not start apt-get"); nl = 1; return; }
    pfd = fileno(pp); fcntl(pfd, F_SETFL, fcntl(pfd, F_GETFL) | O_NONBLOCK);
}
static void pump(void) {
    char buf[512]; ssize_t n;
    while ((n = read(pfd, buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n' || buf[i] == '\r') push_line();
            else if (curlen < (int)sizeof cur - 2) cur[curlen++] = buf[i];
        }
    if (n == 0) { push_line(); int st = pclose(pp); pp = NULL; state = (st == 0) ? 2 : 3; }
}
static int in(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
static int quit_flag;
static void click(int x, int y) {
    if (state == 0) {
        for (int i = 0; i < NAPPS; i++) if (in(x, y, 20, ROW_Y + i * ROW_H, W - 40, ROW_H - 4) && !apps[i].dis) apps[i].on = !apps[i].on;
        for (int i = 0; i < NTH; i++) if (in(x, y, 28 + i * 64, SW_Y, 56, 44)) { sel_theme = i; save_bg(i); }
        if (in(x, y, 28, BTN_Y, 150, BTN_H)) { mark_done(); quit_flag = 1; }
        if (in(x, y, W - 28 - 220, BTN_Y, 220, BTN_H)) { save_bg(sel_theme); if (selected_count()) start_install(); else { mark_done(); quit_flag = 1; } }
    } else if (state == 2) { if (in(x, y, W - 28 - 180, BTN_Y, 180, BTN_H)) { mark_done(); quit_flag = 1; } }
    else if (state == 3) {
        if (in(x, y, 28, BTN_Y, 150, BTN_H)) quit_flag = 1;
        if (in(x, y, W - 28 - 180, BTN_Y, 180, BTN_H)) state = 0;
    }
}

int main(void) {
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "txsetup: no display\n"); return 1; }
    scr = DefaultScreen(dpy); SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    struct statvfs sv; free_mb = statvfs("/", &sv) == 0 ? (int)((unsigned long long)sv.f_bavail * sv.f_frsize / 1048576) : 0;
    FILE *f = fopen("/proc/meminfo", "r"); long kb = 0;
    if (f) { char l[100]; while (fgets(l, sizeof l, f)) if (sscanf(l, "MemTotal: %ld kB", &kb) == 1) break; fclose(f); }
    ram_mb = (int)(kb / 1024);
    for (int i = 0; i < NAPPS; i++) if (apps[i].need > free_mb) { apps[i].dis = 1; apps[i].on = 0; }

    int x = (SW - W) / 2, y = (SH - 40 - H) / 2; if (x < 0) x = 0; if (y < 0) y = 0;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), x, y, W, H, 0, 0, 0xfdfdfd);
    A_name = XInternAtom(dpy, "_NET_WM_NAME", False); A_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    A_proto = XInternAtom(dpy, "WM_PROTOCOLS", False); A_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XChangeProperty(dpy, win, A_name, A_utf8, 8, PropModeReplace, (unsigned char *)"TX Setup", 8);
    XStoreName(dpy, win, "TX Setup");
    XSizeHints h; memset(&h, 0, sizeof h); h.flags = USPosition | PPosition | PSize; h.x = x; h.y = y; h.width = W; h.height = H;
    XSetWMNormalHints(dpy, win, &h);
    XSetWMProtocols(dpy, win, &A_delete, 1);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | StructureNotifyMask);
    XMapWindow(dpy, win);

    int xfd = ConnectionNumber(dpy);
    while (!quit_flag) {
        XEvent e;
        while (XPending(dpy)) {
            XNextEvent(dpy, &e);
            if (e.type == Expose && e.xexpose.count == 0) draw();
            else if (e.type == ButtonPress && e.xbutton.button == Button1) { click(e.xbutton.x, e.xbutton.y); draw(); }
            else if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == A_delete && state != 1) { mark_done(); quit_flag = 1; }
            else if (e.type == ConfigureNotify) draw();
        }
        if (quit_flag) break;
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds); int mx = xfd;
        if (pp) { FD_SET(pfd, &fds); if (pfd > mx) mx = pfd; }
        struct timeval tv = {0, 150000};
        select(mx + 1, &fds, NULL, NULL, &tv);
        if (pp) { pump(); phase++; draw(); }
    }
    XCloseDisplay(dpy);
    return 0;
}
