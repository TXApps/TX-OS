/*
 * txapplet - panel pop-ups for TX OS:  txapplet volume | network | bluetooth
 * Override-redirect pop-up window above the panel (bottom right). Closes when you click
 * outside of it or press Esc. Volume uses ALSA (amixer), network uses NetworkManager (nmcli),
 * Bluetooth uses bluetoothctl and the txos.bluetooth.service init script.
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
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FONT "Roboto"
#define PANEL_H 40
#define RGB(cr, hex) cairo_set_source_rgb(cr, ((hex) >> 16 & 255) / 255.0, ((hex) >> 8 & 255) / 255.0, ((hex) & 255) / 255.0)
enum { M_VOL, M_NET, M_BT };
enum { H_MUTE, H_SLIDER, H_SWITCH, H_ROW, H_RESCAN, H_SCAN, H_CONNECT, H_CANCEL, H_OK };

typedef struct { int x, y, w, h, id, arg; } Hit;
typedef struct { pid_t pid; int fd; char buf[16384]; int len; int running; } Job;
typedef struct { char dev[24], type[16], state[24], conn[64]; } Dev;
typedef struct { char ssid[64]; int signal, secure, inuse; } Ap;
typedef struct { char mac[20], name[64]; int paired, connected; } BtDev;

static Display *dpy; static int scr, SW, SH, W = 320, H = 140, mode;
static Window win; static XIC xic;
static Hit hits[200]; static int nhits;
static volatile sig_atomic_t quit_flag;
static char status[160];
static int drag_slider;

/* ---- volume ---- */
static char vctl[40]; static int vol, muted, have_mixer;
/* ---- network ---- */
static Dev devs[8]; static int ndev; static Ap aps[40]; static int naps, have_wifi, wifi_on, nm_ok, sel_prompt = -1, net_scroll;
static char pw[80];
static Job jstat, jact;
/* ---- bluetooth ---- */
static BtDev bts[24]; static int nbt, bt_adapter, bt_powered, scanning, bt_scroll;

/* ---------- drawing helpers ---------- */
static void fontsel(cairo_t *cr, double size, int bold) {
    cairo_select_font_face(cr, FONT, CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL); cairo_set_font_size(cr, size);
}
static double twidth(cairo_t *cr, const char *s, double size, int bold) { cairo_text_extents_t e; fontsel(cr, size, bold); cairo_text_extents(cr, s, &e); return e.x_advance; }
static double text(cairo_t *cr, const char *s, double x, double y, double size, int bold) { fontsel(cr, size, bold); cairo_move_to(cr, x, y); cairo_show_text(cr, s); return twidth(cr, s, size, bold); }
static void fit(cairo_t *cr, const char *s, double maxw, double size, int bold, char *out, size_t n) {
    snprintf(out, n, "%s", s); if (twidth(cr, out, size, bold) <= maxw) return;
    size_t l = strlen(out);
    while (l > 1) { l--; while (l > 0 && ((unsigned char)out[l] & 0xC0) == 0x80) l--; out[l] = 0; char t[260]; snprintf(t, sizeof t, "%s...", out); if (twidth(cr, t, size, bold) <= maxw) { snprintf(out, n, "%s", t); return; } }
}
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr); cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0); cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI); cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2); cairo_close_path(cr);
}
static void addhit(int x, int y, int w, int h, int id, int arg) { if (nhits < 200) hits[nhits++] = (Hit){x, y, w, h, id, arg}; }
static void button(cairo_t *cr, int x, int y, int w, int h, const char *label, int primary) {
    if (primary) { RGB(cr, 0x555555); rrect(cr, x, y, w, h, 5); cairo_fill(cr); cairo_set_source_rgb(cr, 1, 1, 1); }
    else { RGB(cr, 0x555555); cairo_set_line_width(cr, 1.6); rrect(cr, x + 0.8, y + 0.8, w - 1.6, h - 1.6, 5); cairo_stroke(cr); }
    double tw = twidth(cr, label, 14, 1); text(cr, label, x + (w - tw) / 2, y + h / 2 + 5, 14, 1);
}
static void toggle(cairo_t *cr, int x, int y, int on) {
    if (on) RGB(cr, 0x555555); else RGB(cr, 0xc8ccd0); rrect(cr, x, y, 46, 24, 12); cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 1, 1); cairo_new_sub_path(cr); cairo_arc(cr, on ? x + 34 : x + 12, y + 12, 9, 0, 2 * M_PI); cairo_fill(cr);
}
static void speaker(cairo_t *cr, double x, double y, int level, int mute, double s) {   /* level 0..3 */
    cairo_save(cr); cairo_translate(cr, x, y); cairo_scale(cr, s / 24.0, s / 24.0);
    cairo_set_line_width(cr, 2.2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3, 9); cairo_line_to(cr, 8, 9); cairo_line_to(cr, 13, 4); cairo_line_to(cr, 13, 20); cairo_line_to(cr, 8, 15); cairo_line_to(cr, 3, 15); cairo_close_path(cr); cairo_stroke(cr);
    if (mute) { cairo_move_to(cr, 17, 9); cairo_line_to(cr, 23, 15); cairo_move_to(cr, 23, 9); cairo_line_to(cr, 17, 15); cairo_stroke(cr); }
    else for (int i = 1; i <= level; i++) { cairo_new_sub_path(cr); cairo_arc(cr, 13, 12, 3.5 * i + 1, -M_PI / 3.2, M_PI / 3.2); cairo_stroke(cr); }
    cairo_restore(cr);
}
static void bars(cairo_t *cr, int x, int y, int signal) {
    int n = signal >= 75 ? 4 : signal >= 50 ? 3 : signal >= 25 ? 2 : 1;
    for (int i = 0; i < 4; i++) { if (i < n) RGB(cr, 0x555555); else RGB(cr, 0xd0d3d6); cairo_rectangle(cr, x + i * 6, y + 14 - (i + 1) * 4, 4, (i + 1) * 4); cairo_fill(cr); }
}

/* ---------- processes ---------- */
static void on_chld(int s) { (void)s; }
static int job_start(Job *j, char *const argv[]) {
    if (j->running) return 0;
    int p[2]; if (pipe(p) < 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return 0; }
    if (pid == 0) {
        setsid(); dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
        int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0);
        execvp(argv[0], argv); _exit(127);
    }
    close(p[1]); j->pid = pid; j->fd = p[0]; j->len = 0; j->buf[0] = 0; j->running = 1;
    fcntl(j->fd, F_SETFL, fcntl(j->fd, F_GETFL) | O_NONBLOCK);
    return 1;
}
/* returns 1 when the job has just finished; exit code in *rc */
static int job_pump(Job *j, int *rc) {
    if (!j->running) return 0;
    ssize_t n;
    while ((n = read(j->fd, j->buf + j->len, sizeof j->buf - 1 - (size_t)j->len)) > 0) j->len += (int)n;
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        int st = 0; waitpid(j->pid, &st, 0); close(j->fd); j->running = 0; j->buf[j->len] = 0;
        if (rc) *rc = WIFEXITED(st) ? WEXITSTATUS(st) : 1; return 1;
    }
    return 0;
}
static void last_line(const char *buf, char *out, size_t n) {
    out[0] = 0; char tmp[400]; snprintf(tmp, sizeof tmp, "%s", buf); size_t l = strlen(tmp);
    while (l > 0 && (tmp[l - 1] == '\n' || tmp[l - 1] == '\r' || tmp[l - 1] == ' ')) tmp[--l] = 0;
    char *p = strrchr(tmp, '\n'); snprintf(out, n, "%s", p ? p + 1 : tmp);
}
static int split_nm(char *line, char *f[], int max) {   /* nmcli -t: ':' separated, '\:' and '\\' escaped */
    int n = 0; char *w = line, *r = line; f[n++] = w;
    while (*r && n <= max) {
        if (*r == '\\' && (r[1] == ':' || r[1] == '\\')) { *w++ = r[1]; r += 2; }
        else if (*r == ':') { *w++ = 0; r++; if (n < max) f[n++] = w; else break; }
        else *w++ = *r++;
    }
    *w = 0; return n;
}

/* ---------- volume ---------- */
static void mixer_detect(void) {
    FILE *f = popen("amixer scontrols 2>/dev/null", "r"); if (!f) return;
    char l[200], found[8][40]; int n = 0;
    while (fgets(l, sizeof l, f) && n < 8) { char *a = strchr(l, '\''), *b = a ? strchr(a + 1, '\'') : NULL; if (a && b) { *b = 0; snprintf(found[n++], 40, "%s", a + 1); } }
    pclose(f); if (!n) return;
    const char *pref[] = {"Master", "PCM", "Speaker", "Headphone"};
    for (int p = 0; p < 4 && !have_mixer; p++) for (int i = 0; i < n; i++) if (!strcmp(found[i], pref[p])) { snprintf(vctl, sizeof vctl, "%s", found[i]); have_mixer = 1; break; }
    if (!have_mixer) { snprintf(vctl, sizeof vctl, "%s", found[0]); have_mixer = 1; }
    for (char *c = vctl; *c; c++) if (!isalnum((unsigned char)*c) && *c != ' ' && *c != '-' && *c != '_') *c = '_';
}
static void mixer_read(void) {
    if (!have_mixer) return;
    char cmd[120]; snprintf(cmd, sizeof cmd, "amixer sget '%s' 2>/dev/null", vctl);
    FILE *f = popen(cmd, "r"); if (!f) return;
    char l[300]; int v = -1, m = 0;
    while (fgets(l, sizeof l, f)) { char *p = strchr(l, '['); while (p) { int x; if (sscanf(p, "[%d%%]", &x) == 1) v = x; if (!strncmp(p, "[off]", 5)) m = 1; p = strchr(p + 1, '['); } }
    pclose(f); if (v >= 0) vol = v; muted = m;
}
static void mixer_set(int v) {
    if (v < 0) v = 0; if (v > 100) v = 100; vol = v; char cmd[160];
    snprintf(cmd, sizeof cmd, "amixer -q sset '%s' %d%% unmute >/dev/null 2>&1", vctl, v); if (system(cmd) != 0) {} muted = 0;
}
static void mixer_toggle(void) { char cmd[120]; snprintf(cmd, sizeof cmd, "amixer -q sset '%s' toggle >/dev/null 2>&1", vctl); if (system(cmd) != 0) {} mixer_read(); }

static void draw_volume(cairo_t *cr) {
    RGB(cr, 0x555555); text(cr, "Volume", 24, 38, 18, 1);
    if (!have_mixer) { RGB(cr, 0xc0392b); text(cr, "No sound card found.", 24, 76, 15, 1); RGB(cr, 0x888888); text(cr, "Enable a sound device in your VM or PC.", 24, 100, 13, 0); return; }
    char p[16]; snprintf(p, sizeof p, "%d%%", muted ? 0 : vol); RGB(cr, 0x555555); text(cr, p, W - 24 - twidth(cr, p, 18, 1), 38, 18, 1);
    RGB(cr, 0x555555); speaker(cr, 22, 62, vol > 66 ? 3 : vol > 33 ? 2 : 1, muted || vol == 0, 34); addhit(14, 54, 50, 46, H_MUTE, 0);
    int tx = 70, tw = W - 70 - 28, ty = 80;
    RGB(cr, 0xdfe2e5); rrect(cr, tx, ty - 3, tw, 6, 3); cairo_fill(cr);
    int val = muted ? 0 : vol; RGB(cr, 0x555555); rrect(cr, tx, ty - 3, tw * val / 100.0, 6, 3); cairo_fill(cr);
