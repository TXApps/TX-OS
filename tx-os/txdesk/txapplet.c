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
    cairo_new_sub_path(cr); cairo_arc(cr, tx + tw * val / 100.0, ty, 9, 0, 2 * M_PI); cairo_fill(cr);
    addhit(tx - 10, ty - 16, tw + 20, 32, H_SLIDER, 0);
    RGB(cr, 0x999999); text(cr, "Arrow keys or mouse wheel also work. M = mute.", 24, 124, 12, 0);
}

/* ---------- network ---------- */
static void net_refresh(void) {
    static char *argv[] = {"sh", "-c", "nmcli -t -f DEVICE,TYPE,STATE,CONNECTION dev status 2>&1; echo ---; nmcli -t radio wifi 2>&1; echo ---; nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY dev wifi list 2>/dev/null", NULL};
    job_start(&jstat, argv);
}
static void net_parse(void) {
    ndev = 0; naps = 0; nm_ok = 1; have_wifi = 0; wifi_on = 0;
    char *buf = jstat.buf; int sect = 0;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        if (!strcmp(line, "---")) { sect++; continue; }
        if (sect == 0) {
            char *f[4]; int n = split_nm(line, f, 4);
            if (n < 3) { nm_ok = 0; continue; }
            if (!strcmp(f[1], "loopback") || ndev >= 8) continue;
            Dev *d = &devs[ndev++]; snprintf(d->dev, sizeof d->dev, "%s", f[0]); snprintf(d->type, sizeof d->type, "%s", f[1]); snprintf(d->state, sizeof d->state, "%s", f[2]); snprintf(d->conn, sizeof d->conn, "%s", n > 3 ? f[3] : "");
            if (!strcmp(f[1], "wifi")) have_wifi = 1;
        } else if (sect == 1) { wifi_on = !strncmp(line, "enabled", 7); }
        else if (naps < 40) {
            char *f[4]; int n = split_nm(line, f, 4); if (n < 3 || !f[1][0]) continue;
            int dup = 0; for (int i = 0; i < naps; i++) if (!strcmp(aps[i].ssid, f[1])) dup = 1; if (dup) continue;
            Ap *a = &aps[naps++]; snprintf(a->ssid, sizeof a->ssid, "%s", f[1]); a->signal = atoi(f[2]); a->secure = n > 3 && f[3][0] && strcmp(f[3], "--"); a->inuse = f[0][0] == '*';
        }
    }
    if (!ndev && jstat.len > 0) nm_ok = 0;
    for (int i = 0; i < naps; i++) for (int j = i + 1; j < naps; j++) if (aps[j].signal > aps[i].signal) { Ap t = aps[i]; aps[i] = aps[j]; aps[j] = t; }
}
static void net_connect(const char *ssid, const char *pass) {
    static char a0[] = "nmcli", a1[] = "--wait", a2[] = "25", a3[] = "dev", a4[] = "wifi", a5[] = "connect", a6[] = "password";
    static char sbuf[80], pbuf[100]; snprintf(sbuf, sizeof sbuf, "%s", ssid); snprintf(pbuf, sizeof pbuf, "%s", pass);
    char *argv[] = {a0, a1, a2, a3, a4, a5, sbuf, pass[0] ? a6 : NULL, pass[0] ? pbuf : NULL, NULL};
    if (job_start(&jact, argv)) snprintf(status, sizeof status, "Connecting to %s...", ssid);
}
static void net_simple(char *a, char *b, char *c, char *d, const char *msg) {
    char *argv[] = {"nmcli", a, b, c, d, NULL}; for (int i = 4; i > 0 && !argv[i]; i--) {}
    if (job_start(&jact, argv)) snprintf(status, sizeof status, "%s", msg);
}
#define ROW 44
static int net_rows_h(void) { return ndev * 30 + (have_wifi ? 34 + (naps ? (naps > 6 ? 6 : naps) * ROW : 40) : 0); }
static void draw_network(cairo_t *cr) {
    RGB(cr, 0x555555); text(cr, "Network", 24, 38, 18, 1);
    if (!nm_ok && !jstat.running && jstat.len >= 0 && ndev == 0) { RGB(cr, 0xc0392b); text(cr, "Network service is not available.", 24, 78, 15, 1); RGB(cr, 0x888888); text(cr, "NetworkManager (nmcli) did not answer.", 24, 102, 13, 0); return; }
    if (have_wifi) { toggle(cr, W - 24 - 46, 18, wifi_on); addhit(W - 24 - 46, 18, 46, 24, H_SWITCH, 0); RGB(cr, 0x888888); text(cr, "Wi-Fi", W - 24 - 46 - 12 - twidth(cr, "Wi-Fi", 14, 0), 36, 14, 0); }
    int y = 56;
    if (sel_prompt >= 0) {
        RGB(cr, 0x555555); char t[120]; snprintf(t, sizeof t, "Password for %s", aps[sel_prompt].ssid); char b[140]; fit(cr, t, W - 48, 15, 1, b, sizeof b); text(cr, b, 24, y + 22, 15, 1);
        RGB(cr, 0xf2f4f5); rrect(cr, 24, y + 36, W - 48, 38, 8); cairo_fill(cr);
        char dots[100] = ""; for (size_t i = 0; i < strlen(pw) && i < 40; i++) strcat(dots, "*"); RGB(cr, 0x555555); text(cr, dots, 36, y + 61, 16, 0);
        button(cr, 24, y + 92, 130, 36, "Cancel", 0); addhit(24, y + 92, 130, 36, H_CANCEL, 0);
        button(cr, W - 24 - 130, y + 92, 130, 36, "Connect", 1); addhit(W - 24 - 130, y + 92, 130, 36, H_OK, 0);
        return;
    }
    for (int i = 0; i < ndev; i++) {
        Dev *d = &devs[i]; int up = !strcmp(d->state, "connected");
        RGB(cr, up ? 0x2e9e5b : 0xaaaaaa); cairo_new_sub_path(cr); cairo_arc(cr, 32, y + 14, 5, 0, 2 * M_PI); cairo_fill(cr);
        char l[140]; snprintf(l, sizeof l, "%s", !strcmp(d->type, "ethernet") ? "Ethernet" : !strcmp(d->type, "wifi") ? "Wi-Fi" : d->type);
        RGB(cr, 0x555555); text(cr, l, 46, y + 19, 15, 1);
        snprintf(l, sizeof l, "%s%s%s", up ? "Connected" : d->state, (up && d->conn[0]) ? " - " : "", up ? d->conn : "");
        char b[160]; fit(cr, l, W - 48 - 130, 13, 0, b, sizeof b); RGB(cr, 0x888888); text(cr, b, W - 24 - twidth(cr, b, 13, 0), y + 19, 13, 0);
        y += 30;
    }
    if (have_wifi) {
        RGB(cr, 0xe6e9eb); cairo_rectangle(cr, 24, y + 4, W - 48, 1); cairo_fill(cr); y += 12;
        RGB(cr, 0x888888); text(cr, "AVAILABLE NETWORKS", 24, y + 14, 12, 1);
        button(cr, W - 24 - 80, y - 2, 80, 24, "Rescan", 0); addhit(W - 24 - 80, y - 2, 80, 24, H_RESCAN, 0); y += 22;
        if (!wifi_on) { RGB(cr, 0x888888); text(cr, "Wi-Fi is turned off.", 24, y + 24, 14, 0); }
        else if (!naps) { RGB(cr, 0x888888); text(cr, jstat.running ? "Scanning..." : "No networks found.", 24, y + 24, 14, 0); }
        for (int i = net_scroll; i < naps && i < net_scroll + 6; i++) {
            Ap *a = &aps[i]; int ry = y + (i - net_scroll) * ROW;
            if (a->inuse) { RGB(cr, 0xf2f4f5); rrect(cr, 16, ry, W - 32, ROW - 4, 6); cairo_fill(cr); }
            addhit(16, ry, W - 32, ROW - 4, H_ROW, i);
            bars(cr, 28, ry + 10, a->signal);
            char b[120]; RGB(cr, 0x555555); fit(cr, a->ssid, W - 150, 15, a->inuse, b, sizeof b); text(cr, b, 62, ry + 27, 15, a->inuse);
            if (a->inuse) { RGB(cr, 0x2e9e5b); text(cr, "Connected", W - 24 - twidth(cr, "Connected", 12, 1), ry + 26, 12, 1); }
            else if (a->secure) { RGB(cr, 0x888888); rrect(cr, W - 24 - 14, ry + 21, 12, 9, 2); cairo_fill(cr); cairo_set_line_width(cr, 1.8); cairo_new_sub_path(cr); cairo_arc(cr, W - 24 - 8, ry + 21, 4, M_PI, 2 * M_PI); cairo_stroke(cr); }
        }
    }
}
static void net_click(int id, int arg) {
    if (id == H_SWITCH) { char *a = "radio", *b = "wifi", *c = wifi_on ? "off" : "on"; net_simple(a, b, c, NULL, wifi_on ? "Turning Wi-Fi off..." : "Turning Wi-Fi on..."); }
    else if (id == H_RESCAN) { char *a = "dev", *b = "wifi", *c = "rescan"; net_simple(a, b, c, NULL, "Scanning..."); }
    else if (id == H_ROW) {
        Ap *a = &aps[arg];
        if (a->inuse) { for (int i = 0; i < ndev; i++) if (!strcmp(devs[i].type, "wifi")) { char *x = "dev", *y = "disconnect", *z = devs[i].dev; net_simple(x, y, z, NULL, "Disconnecting..."); break; } }
        else if (a->secure) { sel_prompt = arg; pw[0] = 0; }
        else net_connect(a->ssid, "");
    }
    else if (id == H_CANCEL) sel_prompt = -1;
    else if (id == H_OK && sel_prompt >= 0) { net_connect(aps[sel_prompt].ssid, pw); sel_prompt = -1; pw[0] = 0; }
}

/* ---------- bluetooth ---------- */
static Job jbt;
static void bt_state(void) {
    bt_adapter = 0; bt_powered = 0;
    const char *bsys = getenv("TXAPPLET_BT_SYS"); DIR *d = opendir(bsys ? bsys : "/sys/class/bluetooth"); if (d) { struct dirent *e; while ((e = readdir(d))) if (!strncmp(e->d_name, "hci", 3)) bt_adapter = 1; closedir(d); }
    const char *bst = getenv("TXAPPLET_BT_STATE"); FILE *f = fopen(bst ? bst : "/run/txos-bluetooth.state", "r"); char s[8] = ""; if (f) { if (fgets(s, sizeof s, f) && !strncmp(s, "on", 2)) bt_powered = 1; fclose(f); }
}
static void bt_refresh(void) {
    static char *argv[] = {"sh", "-c", "bluetoothctl devices 2>/dev/null | while read -r _ mac name; do i=$(bluetoothctl info \"$mac\" 2>/dev/null); echo \"$mac|$name|$(echo \"$i\" | grep -c 'Paired: yes')|$(echo \"$i\" | grep -c 'Connected: yes')\"; done", NULL};
    if (bt_adapter && bt_powered) job_start(&jstat, argv);
}
static void bt_parse(void) {
    nbt = 0; char *buf = jstat.buf;
    for (char *line = strtok(buf, "\n"); line && nbt < 24; line = strtok(NULL, "\n")) {
        char *f[4]; int n = 0; char *c = line; f[n++] = c; while (*c && n < 4) { if (*c == '|') { *c = 0; f[n++] = c + 1; } c++; }
        if (n < 4 || strlen(f[0]) != 17) continue;
        BtDev *d = &bts[nbt++]; snprintf(d->mac, sizeof d->mac, "%s", f[0]); snprintf(d->name, sizeof d->name, "%s", f[1]); d->paired = atoi(f[2]) > 0; d->connected = atoi(f[3]) > 0;
    }
}
static int valid_mac(const char *m) {
    if (strlen(m) != 17) return 0;
    for (int i = 0; i < 17; i++) { if (i % 3 == 2) { if (m[i] != ':') return 0; } else if (!isxdigit((unsigned char)m[i])) return 0; }
    return 1;
}
static void bt_action(int i) {
    BtDev *d = &bts[i]; if (!valid_mac(d->mac)) return;
    static char script[400];
    if (d->connected) snprintf(script, sizeof script, "bluetoothctl disconnect %s", d->mac);
    else snprintf(script, sizeof script, "bluetoothctl --timeout 25 pair %s; bluetoothctl trust %s; bluetoothctl --timeout 15 connect %s", d->mac, d->mac, d->mac);
    char *argv[] = {"sh", "-c", script, NULL};
    if (job_start(&jact, argv)) snprintf(status, sizeof status, d->connected ? "Disconnecting..." : "Connecting to %s...", d->name);
}
static void draw_bluetooth(cairo_t *cr) {
    RGB(cr, 0x555555); text(cr, "Bluetooth", 24, 38, 18, 1);
    if (!bt_adapter) {
        RGB(cr, 0xc0392b); text(cr, "No Bluetooth adapter found.", 24, 78, 15, 1);
        RGB(cr, 0x888888); text(cr, "In VMware: VM > Removable Devices >", 24, 102, 13, 0); text(cr, "Bluetooth > Connect, then reopen this.", 24, 120, 13, 0); return;
    }
    toggle(cr, W - 24 - 46, 18, bt_powered); addhit(W - 24 - 46, 18, 46, 24, H_SWITCH, 0);
    if (!bt_powered) { RGB(cr, 0x888888); text(cr, "Bluetooth is turned off.", 24, 82, 14, 0); return; }
    RGB(cr, 0x888888); text(cr, "DEVICES", 24, 66, 12, 1);
    button(cr, W - 24 - 90, 50, 90, 24, scanning ? "Scanning..." : "Scan", 0); addhit(W - 24 - 90, 50, 90, 24, H_SCAN, 0);
    if (!nbt) { RGB(cr, 0x888888); text(cr, scanning ? "Looking for devices..." : "No devices yet. Press Scan.", 24, 106, 14, 0); }
    for (int i = bt_scroll; i < nbt && i < bt_scroll + 6; i++) {
        BtDev *d = &bts[i]; int ry = 82 + (i - bt_scroll) * ROW;
        if (d->connected) { RGB(cr, 0xf2f4f5); rrect(cr, 16, ry, W - 32, ROW - 4, 6); cairo_fill(cr); }
        addhit(16, ry, W - 32, ROW - 4, H_ROW, i);
        char b[120]; RGB(cr, 0x555555); fit(cr, d->name[0] ? d->name : d->mac, W - 170, 15, d->connected, b, sizeof b); text(cr, b, 28, ry + 27, 15, d->connected);
        const char *st = d->connected ? "Connected" : d->paired ? "Paired" : ""; if (d->connected) RGB(cr, 0x2e9e5b); else RGB(cr, 0x888888);
        text(cr, st, W - 24 - twidth(cr, st, 12, 1), ry + 26, 12, 1);
    }
}
static void bt_click(int id, int arg) {
    if (id == H_SWITCH) { static char *argv[] = {"sudo", "service", "txos.bluetooth.service", "toggle", NULL}; if (job_start(&jact, argv)) snprintf(status, sizeof status, bt_powered ? "Turning Bluetooth off..." : "Turning Bluetooth on..."); }
    else if (id == H_SCAN && !scanning) { static char *argv[] = {"bluetoothctl", "--timeout", "8", "scan", "on", NULL}; if (job_start(&jact, argv)) { scanning = 1; snprintf(status, sizeof status, "Scanning for devices..."); } }
    else if (id == H_ROW && arg < nbt) bt_action(arg);
}

/* ---------- window ---------- */
static void compute_size(void) {
    if (mode == M_VOL) { W = 320; H = 142; }
    else if (mode == M_NET) { W = 380; int h = 70 + (sel_prompt >= 0 ? 150 : net_rows_h() + 8); H = h < 150 ? 150 : h; if (!nm_ok && ndev == 0 && !jstat.running) H = 130; }
    else { W = 380; H = bt_adapter && bt_powered ? 100 + (nbt ? (nbt > 6 ? 6 : nbt) * ROW : 40) : 130; }
    if (status[0]) H += 26;
}
static void draw(void) {
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), W, H);
    cairo_t *cr = cairo_create(s); cairo_push_group(cr);
    RGB(cr, 0xfdfdfd); cairo_paint(cr); nhits = 0;
    if (mode == M_VOL) draw_volume(cr); else if (mode == M_NET) draw_network(cr); else draw_bluetooth(cr);
    if (status[0]) { RGB(cr, 0x888888); char b[160]; fit(cr, status, W - 48, 13, 0, b, sizeof b); text(cr, b, 24, H - 12, 13, 0); }
    RGB(cr, 0x555555); cairo_set_line_width(cr, 3); cairo_rectangle(cr, 1.5, 1.5, W - 3, H - 3); cairo_stroke(cr);
    cairo_pop_group_to_source(cr); cairo_paint(cr); cairo_destroy(cr); cairo_surface_destroy(s);
}
static void relayout(void) {
    int oh = H, ow = W; compute_size();
    if (oh != H || ow != W) { XMoveResizeWindow(dpy, win, SW - W - 8, SH - PANEL_H - H - 6, (unsigned)W, (unsigned)H); }
}
static void click(int x, int y) {
    if (x < 0 || y < 0 || x >= W || y >= H) { quit_flag = 1; return; }
    for (int i = nhits - 1; i >= 0; i--) {
        Hit *h = &hits[i]; if (x < h->x || x >= h->x + h->w || y < h->y || y >= h->y + h->h) continue;
        if (mode == M_VOL) {
            if (h->id == H_MUTE) mixer_toggle();
            else if (h->id == H_SLIDER) { drag_slider = 1; int tx = 70, tw = W - 70 - 28; mixer_set((int)((x - tx) * 100.0 / tw + 0.5)); }
        } else if (mode == M_NET) net_click(h->id, h->arg); else bt_click(h->id, h->arg);
        return;
    }
}
static void motion(int x) { if (mode == M_VOL && drag_slider) { int tx = 70, tw = W - 70 - 28; mixer_set((int)((x - tx) * 100.0 / tw + 0.5)); } }
static void wheel(int up) {
    if (mode == M_VOL && have_mixer) mixer_set(vol + (up ? 5 : -5));
    else if (mode == M_NET) { net_scroll += up ? -1 : 1; if (net_scroll > naps - 6) net_scroll = naps - 6; if (net_scroll < 0) net_scroll = 0; }
    else if (mode == M_BT) { bt_scroll += up ? -1 : 1; if (bt_scroll > nbt - 6) bt_scroll = nbt - 6; if (bt_scroll < 0) bt_scroll = 0; }
}
static void key(XKeyEvent *k) {
    char buf[32] = ""; KeySym ks = NoSymbol; int n;
    if (xic) { Status st; n = Xutf8LookupString(xic, k, buf, sizeof buf - 1, &ks, &st); if (st == XBufferOverflow) n = 0; } else n = XLookupString(k, buf, sizeof buf - 1, &ks, NULL);
    if (ks == XK_Escape) { if (mode == M_NET && sel_prompt >= 0) sel_prompt = -1; else quit_flag = 1; return; }
    if (mode == M_VOL && have_mixer) {
        if (ks == XK_Up || ks == XK_Right) mixer_set(vol + 5); else if (ks == XK_Down || ks == XK_Left) mixer_set(vol - 5);
        else if (ks == XK_m || ks == XK_M) mixer_toggle();
        return;
    }
    if (mode == M_NET && sel_prompt >= 0) {
        if (ks == XK_Return || ks == XK_KP_Enter) { net_connect(aps[sel_prompt].ssid, pw); sel_prompt = -1; pw[0] = 0; }
        else if (ks == XK_BackSpace) { size_t l = strlen(pw); if (l > 0) { l--; while (l > 0 && ((unsigned char)pw[l] & 0xC0) == 0x80) l--; pw[l] = 0; } }
        else if (n > 0 && n < (int)sizeof buf && (unsigned char)buf[0] >= 32 && buf[0] != 127 && strlen(pw) + (size_t)n < sizeof pw - 1) { buf[n] = 0; strcat(pw, buf); }
    }
}
static void tick(void) {
    int rc = 0; static time_t last;
    if (job_pump(&jstat, &rc)) { if (mode == M_NET) net_parse(); else if (mode == M_BT) bt_parse(); }
    if (job_pump(&jact, &rc)) {
        if (mode == M_BT) scanning = 0;
        char l[200]; last_line(jact.buf, l, sizeof l);
        if (mode == M_NET) snprintf(status, sizeof status, "%s", rc == 0 ? (l[0] ? l : "Done.") : (l[0] ? l : "Failed."));
        else snprintf(status, sizeof status, "%s", rc == 0 && !l[0] ? "" : l);
        if (mode == M_BT) { bt_state(); }
        last = 0;
    }
    time_t now = time(NULL);
    if (mode != M_VOL && !jstat.running && now - last >= (scanning ? 2 : 5)) { last = now; if (mode == M_NET) net_refresh(); else { bt_state(); bt_refresh(); } }
    if (mode == M_VOL) { static time_t lv; if (now - lv >= 1 && !drag_slider) { lv = now; mixer_read(); } }
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    const char *m = argc > 1 ? argv[1] : "volume";
    mode = !strcmp(m, "network") ? M_NET : !strcmp(m, "bluetooth") ? M_BT : M_VOL;
    dpy = XOpenDisplay(NULL); if (!dpy) { fprintf(stderr, "txapplet: no display\n"); return 1; }
    scr = DefaultScreen(dpy); SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_chld; sa.sa_flags = SA_RESTART | SA_NOCLDSTOP; sigaction(SIGCHLD, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    if (mode == M_VOL) { mixer_detect(); mixer_read(); } else if (mode == M_BT) { bt_state(); bt_refresh(); } else net_refresh();
    compute_size();
    XSetWindowAttributes at; at.override_redirect = True; at.background_pixel = 0xfdfdfd; at.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;
    win = XCreateWindow(dpy, RootWindow(dpy, scr), SW - W - 8, SH - PANEL_H - H - 6, (unsigned)W, (unsigned)H, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &at);
    if (XSupportsLocale()) { XSetLocaleModifiers(""); XIM xim = XOpenIM(dpy, NULL, NULL, NULL); if (xim) xic = XCreateIC(xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win, XNFocusWindow, win, NULL); }
    XMapRaised(dpy, win);
    int ok = 0;   /* the panel click that started us may still hold the pointer: retry briefly */
    for (int i = 0; i < 40 && !ok; i++) {
        if (XGrabPointer(dpy, win, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess) ok = 1; else usleep(50000);
    }
    XGrabKeyboard(dpy, win, False, GrabModeAsync, GrabModeAsync, CurrentTime);
    XSetInputFocus(dpy, win, RevertToParent, CurrentTime);
    int xfd = ConnectionNumber(dpy); draw();
    while (!quit_flag) {
        XEvent e;
        while (XPending(dpy)) {
            XNextEvent(dpy, &e); if (XFilterEvent(&e, None)) continue;
            if (e.type == Expose && e.xexpose.count == 0) draw();
            else if (e.type == ButtonPress && e.xbutton.button == Button1) { click(e.xbutton.x, e.xbutton.y); relayout(); draw(); }
            else if (e.type == ButtonPress && (e.xbutton.button == Button4 || e.xbutton.button == Button5)) { wheel(e.xbutton.button == Button4); relayout(); draw(); }
            else if (e.type == ButtonRelease) drag_slider = 0;
            else if (e.type == MotionNotify) { while (XCheckTypedEvent(dpy, MotionNotify, &e)) {} motion(e.xmotion.x); draw(); }
            else if (e.type == KeyPress) { key(&e.xkey); relayout(); draw(); }
        }
        if (quit_flag) break;
        XFlush(dpy);
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds); struct timeval tv = {0, 300000};
        if (select(xfd + 1, &fds, NULL, NULL, &tv) == 0) { tick(); relayout(); draw(); }
    }
    XUngrabPointer(dpy, CurrentTime); XUngrabKeyboard(dpy, CurrentTime); XCloseDisplay(dpy);
    return 0;
}
