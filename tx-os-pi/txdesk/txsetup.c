/*
 * txsetup - TX OS setup. Live session: choose "run from RAM" or "install to
 * hard disk". Then (or on an installed system): pick apps to download and a
 * desktop background. The background is applied live (SIGUSR2 to txdesk).
 */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <cairo/cairo.h>
#include <cairo/cairo-xlib.h>
#include <ctype.h>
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
#include <locale.h>
#include <time.h>
#include <X11/keysym.h>

#ifdef TX_PI
#define HAS_INSTALLER 0   /* Raspberry Pi image: boots from the SD card, no live session, no disk installer */
#else
#define HAS_INSTALLER 1
#endif
#define FONT "Roboto"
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
typedef struct { char dev[48], model[64]; unsigned long long size; int ok; } Disk;

/* states */
enum { S_APPS, S_RUN, S_OK, S_FAIL, S_MODE, S_DISKS, S_CONFIRM, S_REGION };

static Display *dpy; static int scr, SW, SH;
static Window win;
static int sel_theme, state, free_mb, ram_mb, phase, job, prog = -1, mode_sel, is_live;
static Disk disks[8]; static int ndisks, disk_sel = -1;
static FILE *pp; static int pfd;
static char lines[24][130]; static int nl; static char cur[300]; static int curlen; static char step[100];
static Atom A_name, A_utf8, A_delete;
static int quit_flag;

/* ---- keyboard + time zone ---- */
typedef struct { const char *name, *layout, *variant; } Kb;
static Kb kbs[] = {
    {"English (US)", "us", ""}, {"English (UK)", "gb", ""}, {"English (US, international)", "us", "intl"}, {"English (US, Dvorak)", "us", "dvorak"},
    {"Turkish (Q)", "tr", ""}, {"Turkish (F)", "tr", "f"}, {"German", "de", ""}, {"French", "fr", ""}, {"Spanish", "es", ""},
    {"Italian", "it", ""}, {"Portuguese", "pt", ""}, {"Portuguese (Brazil)", "br", ""}, {"Dutch", "nl", ""}, {"Polish", "pl", ""},
    {"Russian", "ru", ""}, {"Ukrainian", "ua", ""}, {"Arabic", "ara", ""}, {"Hebrew", "il", ""}, {"Greek", "gr", ""},
    {"Swedish", "se", ""}, {"Norwegian", "no", ""}, {"Danish", "dk", ""}, {"Finnish", "fi", ""}, {"Czech", "cz", ""},
    {"Hungarian", "hu", ""}, {"Japanese", "jp", ""}, {"Korean", "kr", ""}, {"Hindi", "in", ""},
};
#define NKB ((int)(sizeof kbs / sizeof kbs[0]))
static const char *tzlist[] = {
    "UTC", "America/New_York", "America/Chicago", "America/Denver", "America/Los_Angeles", "America/Mexico_City", "America/Sao_Paulo",
    "America/Argentina/Buenos_Aires", "Atlantic/Reykjavik", "Europe/London", "Europe/Lisbon", "Europe/Madrid", "Europe/Paris", "Europe/Berlin",
    "Europe/Rome", "Europe/Amsterdam", "Europe/Warsaw", "Europe/Athens", "Europe/Istanbul", "Europe/Kyiv", "Europe/Moscow", "Africa/Cairo",
    "Africa/Lagos", "Africa/Johannesburg", "Asia/Jerusalem", "Asia/Riyadh", "Asia/Dubai", "Asia/Karachi", "Asia/Kolkata", "Asia/Dhaka",
    "Asia/Bangkok", "Asia/Shanghai", "Asia/Singapore", "Asia/Tokyo", "Asia/Seoul", "Australia/Perth", "Australia/Sydney", "Pacific/Auckland",
};
static char tzs[64][64]; static int ntz, tz_sel, tz_off, kb_sel, kb_off;
static int tz_status, tz_tried;      /* 0 idle, 1 detecting, 2 found, 3 failed */
static char tz_found[64], tbuf[64], tzbuf[200]; static int tzlen;
static FILE *tzpp; static int tzfd;
static XIC xic;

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
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}
/* style: 0 secondary, 1 primary, 2 danger, 3 disabled */
static void button(cairo_t *cr, int x, int y, int w, int h, const char *label, int style) {
    if (style == 0) { RGB(cr, 0x999999); cairo_set_line_width(cr, 1.5); rrect(cr, x + 0.75, y + 0.75, w - 1.5, h - 1.5, 6); cairo_stroke(cr); RGB(cr, 0x555555); }
    else { RGB(cr, style == 1 ? 0x555555 : style == 2 ? 0xc0392b : 0xcfd3d6); rrect(cr, x, y, w, h, 6); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); }
    double tw = twidth(cr, label, 16, 1); text(cr, label, x + (w - tw) / 2, y + h / 2 + 6, 16, 1);
}
static void radio(cairo_t *cr, double x, double y, int on, int dis) {
    RGB(cr, dis ? 0xcccccc : 0x555555); cairo_set_line_width(cr, 2);
    cairo_arc(cr, x, y, 10, 0, 2 * M_PI); cairo_stroke(cr);
    if (on) { cairo_arc(cr, x, y, 5.5, 0, 2 * M_PI); cairo_fill(cr); }
}

/* layout */
#define ROW_Y 128
#define ROW_H 54
#define SW_Y 426
#define BTN_Y 544
#define BTN_H 44
#define BTN_L 28, BTN_Y, 150, BTN_H
#define BTN_R (W - 28 - 220), BTN_Y, 220, BTN_H
#define BTN_R2 (W - 28 - 180), BTN_Y, 180, BTN_H

static void arrow(cairo_t *cr, int x, int y, int up) {
    RGB(cr, 0xd5d8db); cairo_set_line_width(cr, 1.5); rrect(cr, x + 0.75, y + 0.75, 22.5, 18.5, 4); cairo_stroke(cr);
    RGB(cr, 0x555555);
    if (up) { cairo_move_to(cr, x + 12, y + 6); cairo_line_to(cr, x + 18, y + 13); cairo_line_to(cr, x + 6, y + 13); }
    else { cairo_move_to(cr, x + 12, y + 14); cairo_line_to(cr, x + 18, y + 7); cairo_line_to(cr, x + 6, y + 7); }
    cairo_close_path(cr); cairo_fill(cr);
}
static void tz_now(const char *tz, char *out, size_t n) {
    char old[80] = ""; const char *o = getenv("TZ"); if (o) snprintf(old, sizeof old, "%s", o);
    setenv("TZ", tz, 1); tzset();
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); strftime(out, n, "%H:%M", &tm);
    if (o) setenv("TZ", old, 1); else unsetenv("TZ");
    tzset();
}
static void scroll(int *off, int n, int d) { *off += d; int mx = n - 4; if (mx < 0) mx = 0; if (*off > mx) *off = mx; if (*off < 0) *off = 0; }
static void show_sel(int *off, int sel) { if (sel < *off) *off = sel; if (sel > *off + 3) *off = sel - 3; }
static void listrow(cairo_t *cr, int y, int on, const char *label, const char *right) {
    if (on) { RGB(cr, 0x555555); rrect(cr, 28, y, 504, 30, 6); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); }
    else { RGB(cr, 0xeceff1); cairo_rectangle(cr, 36, y + 30, 488, 1); cairo_fill(cr); RGB(cr, 0x555555); }
    text(cr, label, 42, y + 21, 15, 0);
    if (right && right[0]) { if (on) cairo_set_source_rgba(cr, 1, 1, 1, 0.7); else RGB(cr, 0x999999); text(cr, right, W - 28 - 14 - twidth(cr, right, 13, 0), y + 20, 13, 0); }
}

static int selected_count(void) { int n = 0; for (int i = 0; i < NAPPS; i++) n += apps[i].on; return n; }

static void card(cairo_t *cr, int y, int on, const char *title, const char *l1, const char *l2) {
    RGB(cr, on ? 0x555555 : 0xd5d8db); cairo_set_line_width(cr, on ? 3 : 1.5); rrect(cr, 29, y, 502, 122, 10); cairo_stroke(cr);
    radio(cr, 60, y + 36, on, 0);
    RGB(cr, 0x555555); text(cr, title, 86, y + 42, 20, 1);
    RGB(cr, 0x888888); text(cr, l1, 86, y + 68, 14, 0); text(cr, l2, 86, y + 90, 14, 0);
}

static void draw(void) {
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), W, H);
    cairo_t *cr = cairo_create(s); cairo_push_group(cr);
    RGB(cr, 0xfdfdfd); cairo_paint(cr);
    if (state == S_MODE) {
        RGB(cr, 0x555555); text(cr, "Welcome to TX OS", 28, 54, 30, 1);
        RGB(cr, 0x888888); text(cr, "How do you want to use it?", 28, 80, 14, 0);
        card(cr, 104, mode_sel == 0, "Run from RAM", "Try TX OS right now. Nothing is written to your disks.", "Everything is gone after a restart.");
        card(cr, 240, mode_sel == 1, "Install to hard disk", "Put TX OS on this computer and keep your apps and files.", "The chosen disk will be erased.");
        RGB(cr, 0x888888);
        text(cr, "Tip: pick \"Load into RAM\" in the boot menu for the fastest live session", 28, 400, 13, 0);
        text(cr, "(needs 1 GB+ of RAM).", 28, 420, 13, 0);
        char info[120]; snprintf(info, sizeof info, "RAM: %d MB", ram_mb); text(cr, info, 28, 500, 13, 0);
        button(cr, BTN_R, "Continue", 1);
    } else if (state == S_REGION) {
        RGB(cr, 0x555555); text(cr, "Keyboard & time zone", 28, 54, 30, 1);
        RGB(cr, 0x888888); text(cr, "Pick your keyboard layout and time zone.", 28, 80, 14, 0);
        char hdr[120]; snprintf(hdr, sizeof hdr, "KEYBOARD  -  %s", kbs[kb_sel].name);
        RGB(cr, 0x888888); text(cr, hdr, 28, 112, 13, 1);
        arrow(cr, W - 28 - 52, 96, 1); arrow(cr, W - 28 - 26, 96, 0);
        for (int r = 0; r < 4 && kb_off + r < NKB; r++) {
            Kb *k = &kbs[kb_off + r]; char code[40]; snprintf(code, sizeof code, "%s%s%s", k->layout, k->variant[0] ? "-" : "", k->variant);
            listrow(cr, 120 + r * 32, kb_off + r == kb_sel, k->name, code);
        }
        RGB(cr, 0xf2f4f5); rrect(cr, 28, 256, 504, 34, 6); cairo_fill(cr);
        if (tbuf[0]) { RGB(cr, 0x555555); text(cr, tbuf, 42, 279, 16, 0); }
        else { RGB(cr, 0xaaaaaa); text(cr, "Type here to test your keyboard...", 42, 279, 14, 0); }
        char now[16]; tz_now(tzs[tz_sel], now, sizeof now);
        snprintf(hdr, sizeof hdr, "TIME ZONE  -  %s", tzs[tz_sel]);
        RGB(cr, 0x888888); text(cr, hdr, 28, 322, 13, 1);
        char nowt[40]; snprintf(nowt, sizeof nowt, "now %s", now);
        text(cr, nowt, W - 28 - 52 - 12 - twidth(cr, nowt, 13, 1), 322, 13, 1);
        arrow(cr, W - 28 - 52, 306, 1); arrow(cr, W - 28 - 26, 306, 0);
        button(cr, 28, 332, 210, 36, tz_status == 1 ? "Detecting..." : "Detect automatically", 0);
        if (tz_status == 1) { RGB(cr, 0x888888); text(cr, "Looking up your location...", 254, 356, 14, 0); }
        else if (tz_status == 2) { RGB(cr, 0x2e9e5b); snprintf(hdr, sizeof hdr, "Detected: %s", tz_found); text(cr, hdr, 254, 356, 14, 1); }
        else if (tz_status == 3) { RGB(cr, 0xc0392b); text(cr, "Could not detect. Pick one below.", 254, 356, 14, 0); }
        for (int r = 0; r < 4 && tz_off + r < ntz; r++) listrow(cr, 376 + r * 32, tz_off + r == tz_sel, tzs[tz_off + r], "");
        button(cr, BTN_L, is_live ? "Back" : "Skip", 0); button(cr, BTN_R, "Next", 1);
    } else if (state == S_DISKS) {
        RGB(cr, 0x555555); text(cr, "Install to hard disk", 28, 54, 30, 1);
        RGB(cr, 0x888888); text(cr, "Choose the disk for TX OS.", 28, 80, 14, 0);
        if (!ndisks) { RGB(cr, 0xc0392b); text(cr, "No usable disk found.", 28, 140, 16, 1); }
        for (int i = 0; i < ndisks; i++) {
            int y = 110 + i * 66; Disk *d = &disks[i];
            RGB(cr, i == disk_sel ? 0x555555 : 0xd5d8db); cairo_set_line_width(cr, i == disk_sel ? 3 : 1.5); rrect(cr, 29, y, 502, 58, 8); cairo_stroke(cr);
            radio(cr, 56, y + 29, i == disk_sel, !d->ok);
            RGB(cr, d->ok ? 0x555555 : 0xaaaaaa); text(cr, d->dev, 82, y + 26, 17, 1);
            RGB(cr, d->ok ? 0x888888 : 0xbbbbbb); text(cr, d->model[0] ? d->model : "Disk", 82, y + 46, 13, 0);
            char sz[40]; snprintf(sz, sizeof sz, d->ok ? "%.1f GB" : "%.1f GB - too small", d->size / 1e9);
            RGB(cr, d->ok ? 0x888888 : 0xc0392b); text(cr, sz, W - 28 - 14 - twidth(cr, sz, 14, 0), y + 34, 14, 0);
        }
        RGB(cr, 0x888888); text(cr, "At least 4 GB is needed.", 28, 520, 13, 0);
        button(cr, BTN_L, "Back", 0); button(cr, BTN_R, "Next", disk_sel >= 0 ? 1 : 3);
    } else if (state == S_CONFIRM) {
        Disk *d = &disks[disk_sel];
        RGB(cr, 0x555555); text(cr, "Ready to install", 28, 54, 30, 1);
        RGB(cr, 0x888888); text(cr, "TX OS will be installed on:", 28, 90, 15, 0);
        RGB(cr, 0x555555); text(cr, d->dev, 28, 130, 26, 1);
        char l[140]; snprintf(l, sizeof l, "%s  -  %.1f GB", d->model[0] ? d->model : "Disk", d->size / 1e9);
        RGB(cr, 0x888888); text(cr, l, 28, 158, 15, 0);
        char rg[200]; snprintf(rg, sizeof rg, "Keyboard: %s    Time zone: %s", kbs[kb_sel].name, tzs[tz_sel]); text(cr, rg, 28, 182, 14, 0);
        RGB(cr, 0xfdecea); rrect(cr, 28, 200, W - 56, 92, 8); cairo_fill(cr);
        RGB(cr, 0xc0392b); text(cr, "Everything on this disk will be erased.", 48, 240, 18, 1);
        text(cr, "This cannot be undone.", 48, 268, 15, 0);
        button(cr, BTN_L, "Back", 0); button(cr, BTN_R, "Erase & Install", 2);
    } else if (state == S_APPS) {
        RGB(cr, 0x555555); text(cr, "Apps & background", 28, 54, 30, 1);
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
        if (is_live) text(cr, "Live session: downloaded apps stay in RAM until you reboot.", 28, 520, 13, 0);
        button(cr, BTN_L, "Back", 0);
        button(cr, BTN_R, selected_count() ? "Install & Apply" : "Apply", 1);
    } else {
        const char *title = state == S_RUN ? (job ? "Installing TX OS..." : "Installing apps...")
                          : state == S_OK ? (job ? "Installation complete" : "All set!")
                          : (job ? "Installation failed" : "Something went wrong");
        RGB(cr, 0x555555); text(cr, title, 28, 54, 30, 1);
        char sub[200] = "";
        if (state == S_RUN) {
            if (job) snprintf(sub, sizeof sub, "%s", step[0] ? step : "Preparing...");
            else { snprintf(sub, sizeof sub, "Downloading: "); for (int i = 0; i < NAPPS; i++) if (apps[i].on) { strncat(sub, apps[i].name, 60); strcat(sub, "  "); } }
        } else if (state == S_OK) snprintf(sub, sizeof sub, job ? "Remove the installation media, then restart." : "New apps now appear in the TX menu.");
        else snprintf(sub, sizeof sub, job ? "See the log below. Nothing else was changed." : "Check your network (Wi-Fi icon in the panel), then try again.");
        RGB(cr, 0x888888); text(cr, sub, 28, 82, 14, 0);
        RGB(cr, 0xe3e6e9); rrect(cr, 28, 104, W - 56, 8, 4); cairo_fill(cr);
        if (state == S_RUN && prog >= 0) { RGB(cr, 0x555555); rrect(cr, 28, 104, (W - 56) * (prog > 100 ? 100 : prog) / 100.0, 8, 4); cairo_fill(cr); }
        else if (state == S_RUN) { cairo_save(cr); rrect(cr, 28, 104, W - 56, 8, 4); cairo_clip(cr);
            RGB(cr, 0x555555); double px = 28 + fmod(phase * 14.0, W - 56 + 140) - 140; rrect(cr, px, 104, 140, 8, 4); cairo_fill(cr); cairo_restore(cr); }
        else { if (state == S_OK) RGB(cr, 0x2e9e5b); else RGB(cr, 0xc0392b); rrect(cr, 28, 104, W - 56, 8, 4); cairo_fill(cr); }
        RGB(cr, 0xf2f4f5); rrect(cr, 28, 132, W - 56, 392, 8); cairo_fill(cr);
        RGB(cr, 0x555555);
        int first = nl > 23 ? nl - 23 : 0;
        for (int i = first, y = 156; i < nl; i++, y += 16) {
            fontsel(cr, "DejaVu Sans Mono", 11, 0); cairo_move_to(cr, 40, y); cairo_show_text(cr, lines[i % 24]);
        }
        if (state == S_OK && job) { button(cr, BTN_L, "Close", 0); button(cr, BTN_R2, "Restart", 1); }
        else if (state == S_OK) button(cr, BTN_R2, "Finish", 1);
        if (state == S_FAIL) { button(cr, BTN_L, "Close", 0); button(cr, BTN_R2, "Try again", 1); }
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
    if (!curlen) return; cur[curlen] = 0; curlen = 0;
    if (!strncmp(cur, "PROGRESS ", 9)) { prog = atoi(cur + 9); return; }
    if (!strncmp(cur, "STEP ", 5)) snprintf(step, sizeof step, "%s", cur + 5);
    snprintf(lines[nl % 24], sizeof lines[0], "%.110s", cur); nl++;
}
static void start_cmd(const char *cmd) {
    nl = 0; curlen = 0; prog = -1; step[0] = 0; state = S_RUN; pp = popen(cmd, "r");
    if (!pp) { state = S_FAIL; snprintf(lines[0], sizeof lines[0], "could not start the command"); nl = 1; return; }
    pfd = fileno(pp); fcntl(pfd, F_SETFL, fcntl(pfd, F_GETFL) | O_NONBLOCK);
}
static void start_apps(void) {
    char pk[600] = "";
    for (int i = 0; i < NAPPS; i++) if (apps[i].on) { strcat(pk, apps[i].pkgs); strcat(pk, " "); }
    char cmd[900];
    snprintf(cmd, sizeof cmd, "(sudo apt-get update && sudo apt-get install -y --no-install-recommends %s) 2>&1 < /dev/null", pk);
    job = 0; start_cmd(cmd);
}
static void start_disk(void) {
    const char *d = disks[disk_sel].dev;
    for (const char *c = d; *c; c++) if (!isalnum((unsigned char)*c) && *c != '/') { state = S_FAIL; return; }
    Kb *k = &kbs[kb_sel]; char cmd[320];
    snprintf(cmd, sizeof cmd, "sudo /usr/local/sbin/txos-install %s %s %s %s 2>&1 < /dev/null", d, k->layout, k->variant[0] ? k->variant : "-", tzs[tz_sel]);
    job = 1; start_cmd(cmd);
}
static void pump(void) {
    char buf[512]; ssize_t n;
    while ((n = read(pfd, buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n' || buf[i] == '\r') push_line();
            else if (curlen < (int)sizeof cur - 2) cur[curlen++] = buf[i];
        }
    if (n == 0) { push_line(); int st = pclose(pp); pp = NULL; state = (st == 0) ? S_OK : S_FAIL; if (state == S_OK && prog >= 0) prog = 100; }
}

static int getv(const char *line, const char *key, char *out, size_t n) {
    char pat[32]; snprintf(pat, sizeof pat, "%s=\"", key);
    const char *p = strstr(line, pat); if (!p) return 0; p += strlen(pat);
    const char *e = strchr(p, '"'); if (!e) return 0;
    size_t l = (size_t)(e - p); if (l >= n) l = n - 1; memcpy(out, p, l); out[l] = 0; return 1;
}
static void load_disks(void) {
    ndisks = 0; disk_sel = -1;
    char excl[64] = ""; FILE *f = popen("lsblk -no PKNAME $(findmnt -no SOURCE /run/live/medium 2>/dev/null) 2>/dev/null | head -1", "r");
    if (f) { if (fgets(excl, sizeof excl, f)) excl[strcspn(excl, "\r\n")] = 0; pclose(f); }
    f = popen("lsblk -dnbPpo NAME,SIZE,MODEL,TYPE 2>/dev/null", "r"); if (!f) return;
    char l[400];
    while (fgets(l, sizeof l, f) && ndisks < 6) {
        char name[48], size[32] = "0", model[64] = "", type[16] = "";
        if (!getv(l, "NAME", name, sizeof name) || !getv(l, "TYPE", type, sizeof type) || strcmp(type, "disk")) continue;
        getv(l, "SIZE", size, sizeof size); getv(l, "MODEL", model, sizeof model);
        if (excl[0] && !strcmp(name + (strncmp(name, "/dev/", 5) ? 0 : 5), excl)) continue;
        Disk *d = &disks[ndisks++]; snprintf(d->dev, sizeof d->dev, "%s", name); snprintf(d->model, sizeof d->model, "%s", model);
        for (int k = (int)strlen(d->model) - 1; k >= 0 && d->model[k] == ' '; k--) d->model[k] = 0;
        d->size = strtoull(size, NULL, 10); d->ok = d->size >= 4294967296ULL;
    }
    pclose(f);
}

static void init_region(void) {
    ntz = 0;
    for (size_t i = 0; i < sizeof tzlist / sizeof tzlist[0]; i++) {
        char p[120]; snprintf(p, sizeof p, "/usr/share/zoneinfo/%s", tzlist[i]);
        if (access(p, R_OK) == 0 && ntz < 60) snprintf(tzs[ntz++], 64, "%s", tzlist[i]);
    }
    if (!ntz) snprintf(tzs[ntz++], 64, "UTC");
    char cur[80] = ""; FILE *f = fopen("/etc/timezone", "r");
    if (f) { if (fgets(cur, sizeof cur, f)) cur[strcspn(cur, "\r\n")] = 0; fclose(f); }
    if (!strcmp(cur, "Etc/UTC")) snprintf(cur, sizeof cur, "UTC");
    for (int i = 0; i < ntz; i++) if (!strcmp(tzs[i], cur)) tz_sel = i;
    f = fopen("/etc/default/keyboard", "r");
    if (f) {
        char l[160], lay[24] = "", var[24] = "";
        while (fgets(l, sizeof l, f)) { sscanf(l, "XKBLAYOUT=\"%23[^\"]\"", lay); sscanf(l, "XKBVARIANT=\"%23[^\"]\"", var); }
        fclose(f);
        for (int i = 0; i < NKB; i++) if (!strcmp(kbs[i].layout, lay) && !strcmp(kbs[i].variant, var)) kb_sel = i;
    }
    show_sel(&kb_off, kb_sel); show_sel(&tz_off, tz_sel);
}
static void kb_apply(void) {
    char cmd[160]; Kb *k = &kbs[kb_sel];
    snprintf(cmd, sizeof cmd, "setxkbmap -layout %s%s%s >/dev/null 2>&1", k->layout, k->variant[0] ? " -variant " : "", k->variant);
    if (system(cmd) != 0) {}
}
static void region_apply(void) {
    Kb *k = &kbs[kb_sel]; char cmd[300];
    snprintf(cmd, sizeof cmd, "sudo /usr/local/sbin/txos-region %s %s %s >/dev/null 2>&1", k->layout, k->variant[0] ? k->variant : "-", tzs[tz_sel]);
    if (system(cmd) != 0) {}
}
static int tz_valid(const char *z) {
    if (!*z || strstr(z, "..")) return 0;
    for (const char *c = z; *c; c++) if (!isalnum((unsigned char)*c) && !strchr("_+-/", *c)) return 0;
    char p[200]; snprintf(p, sizeof p, "/usr/share/zoneinfo/%s", z); return access(p, R_OK) == 0;
}
static void start_detect(void) {
    if (tzpp) return;
    tz_status = 1; tzlen = 0;
    tzpp = popen("/usr/local/bin/txos-detect-tz 2>/dev/null", "r");
    if (!tzpp) { tz_status = 3; return; }
    tzfd = fileno(tzpp); fcntl(tzfd, F_SETFL, fcntl(tzfd, F_GETFL) | O_NONBLOCK);
}
static void pump_tz(void) {
    char b[128]; ssize_t n;
    while ((n = read(tzfd, b, sizeof b)) > 0) for (ssize_t i = 0; i < n; i++) if (tzlen < (int)sizeof tzbuf - 1) tzbuf[tzlen++] = b[i];
    if (n == 0) {
        pclose(tzpp); tzpp = NULL; tzbuf[tzlen] = 0; tzbuf[strcspn(tzbuf, "\r\n")] = 0;
        if (tz_valid(tzbuf)) {
            int idx = -1; for (int i = 0; i < ntz; i++) if (!strcmp(tzs[i], tzbuf)) idx = i;
            if (idx < 0 && ntz < 62) { memmove(tzs[1], tzs[0], (size_t)ntz * 64); snprintf(tzs[0], 64, "%s", tzbuf); ntz++; idx = 0; }
            if (idx >= 0) { tz_sel = idx; show_sel(&tz_off, idx); }
            snprintf(tz_found, sizeof tz_found, "%s", tzbuf); tz_status = 2;
        } else tz_status = 3;
    }
}
static void wheel(int y, int up) {
    int d = up ? -1 : 1; if (state != S_REGION) return;
    if (y >= 112 && y < 252) scroll(&kb_off, NKB, d); else if (y >= 372 && y < 508) scroll(&tz_off, ntz, d);
}
static void key(XKeyEvent *k) {
    if (state != S_REGION) return;
    char buf[32] = ""; KeySym ks = NoSymbol; int n = 0;
    if (xic) { Status st; n = Xutf8LookupString(xic, k, buf, sizeof buf - 1, &ks, &st); if (st == XBufferOverflow) n = 0; }
    else n = XLookupString(k, buf, sizeof buf - 1, &ks, NULL);
    if (ks == XK_BackSpace) {
        size_t l = strlen(tbuf);
        if (l > 0) { l--; while (l > 0 && ((unsigned char)tbuf[l] & 0xC0) == 0x80) l--; tbuf[l] = 0; }
        return;
    }
    if (n > 0 && n < (int)sizeof buf && (unsigned char)buf[0] >= 32 && buf[0] != 127 && strlen(tbuf) + (size_t)n < sizeof tbuf - 1) { buf[n] = 0; strcat(tbuf, buf); }
}

static int in(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
static void click(int x, int y) {
    switch (state) {
    case S_MODE:
        if (in(x, y, 28, 104, 504, 124)) mode_sel = 0;
        if (in(x, y, 28, 240, 504, 124)) mode_sel = 1;
        if (in(x, y, BTN_R)) { state = S_REGION; if (!tz_tried) { tz_tried = 1; start_detect(); } }
        break;
    case S_REGION:
        for (int r = 0; r < 4; r++) {
            if (in(x, y, 28, 120 + r * 32, 504, 30) && kb_off + r < NKB) { kb_sel = kb_off + r; kb_apply(); }
            if (in(x, y, 28, 376 + r * 32, 504, 30) && tz_off + r < ntz) tz_sel = tz_off + r;
        }
        if (in(x, y, W - 28 - 52, 96, 24, 20)) scroll(&kb_off, NKB, -1);
        if (in(x, y, W - 28 - 26, 96, 24, 20)) scroll(&kb_off, NKB, 1);
        if (in(x, y, W - 28 - 52, 306, 24, 20)) scroll(&tz_off, ntz, -1);
        if (in(x, y, W - 28 - 26, 306, 24, 20)) scroll(&tz_off, ntz, 1);
        if (in(x, y, 28, 332, 210, 36)) start_detect();
        if (in(x, y, BTN_L)) { if (is_live) state = S_MODE; else { mark_done(); quit_flag = 1; } }
        if (in(x, y, BTN_R)) { region_apply(); if (mode_sel == 0) state = S_APPS; else { load_disks(); state = S_DISKS; } }
        break;
    case S_DISKS:
        for (int i = 0; i < ndisks; i++) if (in(x, y, 28, 110 + i * 66, 504, 58) && disks[i].ok) disk_sel = i;
        if (in(x, y, BTN_L)) state = S_REGION;
        if (in(x, y, BTN_R) && disk_sel >= 0) state = S_CONFIRM;
        break;
    case S_CONFIRM:
        if (in(x, y, BTN_L)) state = S_DISKS;
        if (in(x, y, BTN_R)) start_disk();
        break;
    case S_APPS:
        for (int i = 0; i < NAPPS; i++) if (in(x, y, 20, ROW_Y + i * ROW_H, W - 40, ROW_H - 4) && !apps[i].dis) apps[i].on = !apps[i].on;
        for (int i = 0; i < NTH; i++) if (in(x, y, 28 + i * 64, SW_Y, 56, 44)) { sel_theme = i; save_bg(i); }
        if (in(x, y, BTN_L)) state = S_REGION;
        if (in(x, y, BTN_R)) { save_bg(sel_theme); if (selected_count()) start_apps(); else { mark_done(); quit_flag = 1; } }
        break;
    case S_OK:
        if (job) { if (in(x, y, BTN_L)) quit_flag = 1; if (in(x, y, BTN_R2)) { if (system("sudo reboot >/dev/null 2>&1 &") != 0) {} quit_flag = 1; } }
        else if (in(x, y, BTN_R2)) { mark_done(); quit_flag = 1; }
        break;
    case S_FAIL:
        if (in(x, y, BTN_L)) quit_flag = 1;
        if (in(x, y, BTN_R2)) state = job ? S_DISKS : S_APPS;
        break;
    }
}

int main(void) {
    setlocale(LC_ALL, "");
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "txsetup: no display\n"); return 1; }
    scr = DefaultScreen(dpy); SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    struct statvfs sv; free_mb = statvfs("/", &sv) == 0 ? (int)((unsigned long long)sv.f_bavail * sv.f_frsize / 1048576) : 0;
    FILE *f = fopen("/proc/meminfo", "r"); long kb = 0;
    if (f) { char l[100]; while (fgets(l, sizeof l, f)) if (sscanf(l, "MemTotal: %ld kB", &kb) == 1) break; fclose(f); }
    ram_mb = (int)(kb / 1024);
    for (int i = 0; i < NAPPS; i++) if (apps[i].need > free_mb) { apps[i].dis = 1; apps[i].on = 0; }
    is_live = HAS_INSTALLER && (access("/run/live", F_OK) == 0 || getenv("TXSETUP_LIVE") != NULL);
    state = is_live ? S_MODE : S_REGION;

    int x = (SW - W) / 2, y = (SH - 40 - H) / 2; if (x < 0) x = 0; if (y < 0) y = 0;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), x, y, W, H, 0, 0, 0xfdfdfd);
    A_name = XInternAtom(dpy, "_NET_WM_NAME", False); A_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    A_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XChangeProperty(dpy, win, A_name, A_utf8, 8, PropModeReplace, (unsigned char *)"TX Setup", 8);
    XStoreName(dpy, win, "TX Setup");
    XSizeHints h; memset(&h, 0, sizeof h); h.flags = USPosition | PPosition | PSize; h.x = x; h.y = y; h.width = W; h.height = H;
    XSetWMNormalHints(dpy, win, &h);
    XSetWMProtocols(dpy, win, &A_delete, 1);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask);
    init_region();
    if (XSupportsLocale()) {
        XSetLocaleModifiers("");
        XIM xim = XOpenIM(dpy, NULL, NULL, NULL);
        if (xim) xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, XNFocusWindow, win, NULL);
    }
    XMapWindow(dpy, win);
    if (state == S_REGION && !tz_tried) { tz_tried = 1; start_detect(); }

    int xfd = ConnectionNumber(dpy);
    while (!quit_flag) {
        XEvent e;
        while (XPending(dpy)) {
            XNextEvent(dpy, &e);
            if (XFilterEvent(&e, None)) continue;
            if (e.type == Expose && e.xexpose.count == 0) draw();
            else if (e.type == ButtonPress && e.xbutton.button == Button1) { click(e.xbutton.x, e.xbutton.y); draw(); }
            else if (e.type == ButtonPress && (e.xbutton.button == Button4 || e.xbutton.button == Button5)) { wheel(e.xbutton.y, e.xbutton.button == Button4); draw(); }
            else if (e.type == KeyPress) { key(&e.xkey); draw(); }
            else if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == A_delete && state != S_RUN) { if (!(state == S_MODE || state == S_REGION || state == S_DISKS || state == S_CONFIRM)) mark_done(); quit_flag = 1; }
            else if (e.type == ConfigureNotify) draw();
        }
        if (quit_flag) break;
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds); int mx = xfd;
        if (pp) { FD_SET(pfd, &fds); if (pfd > mx) mx = pfd; }
        if (tzpp) { FD_SET(tzfd, &fds); if (tzfd > mx) mx = tzfd; }
        struct timeval tv = {0, 150000};
        select(mx + 1, &fds, NULL, NULL, &tv);
        if (pp) { pump(); phase++; draw(); }
        if (tzpp) { pump_tz(); draw(); }
    }
    XCloseDisplay(dpy);
    return 0;
}
