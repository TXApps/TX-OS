/*
 * txdesk - TX OS desktop environment in one small C program.
 * Window manager (title bars, move/resize/min/max/close) + desktop icons +
 * bottom panel (TX menu, taskbar, bluetooth/wifi/clock) + start menu.
 * Only needs Xlib and Cairo. Typically ~5 MB of RAM.
 *
 * Optional config: ~/.config/txdesk/config
 *   desktop=Name|icon|command      (icons: trash terminal edit web folder)
 *   menu=Label|command             (use  menu=-  for a separator, @quit = log out)
 */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#ifdef HAVE_XCURSOR
#include <X11/Xcursor/Xcursor.h>
#endif
#include <cairo/cairo.h>
#include <cairo/cairo-xlib.h>
#include <dirent.h>
#include <fcntl.h>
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

#define PANEL_H 40
#define TITLE_H 28
#define BORDER 3
#define MAXC 64
#define MAXI 32
#define MENU_W 250
#define ITEM_H 38
#define SEP_H 12
#define CELL_W 112
#define CELL_H 112
#define ICON_S 64

#define RGB(cr, hex) cairo_set_source_rgb(cr, ((hex) >> 16 & 255) / 255.0, ((hex) >> 8 & 255) / 255.0, ((hex) & 255) / 255.0)

typedef struct {
    Window win, frame;
    char title[160];
    int x, y, w, h;          /* frame geometry */
    int sx, sy, sw, sh;      /* saved geometry before maximize */
    int iconic, max, ignore_unmap, hover;
} Client;

typedef struct { char name[48], icon[24], cmd[200]; } Item;

static Display *dpy;
static int scr, SW, SH;
static Window root, panel, desk, menu, checkwin;
static Client cl[MAXC];
static int ncl;
static Window fwin;
static Item dicons[MAXI], mitems[MAXI];
static int ndi, nmi, dsel = -1, mhover = -1, menu_h;
static int trx[MAXC], trw[MAXC], wifi_x, bt_x, vol_x, net_up, bt_present, vol_state, vol_pct;
static char last_clock[8];
static cairo_surface_t *logo;
static unsigned bg_top = 0xfdfdfd, bg_bot = 0xc5d0d8;
static volatile sig_atomic_t usr2;
static volatile sig_atomic_t usr1, running = 1;

static Atom A_proto, A_delete, A_name, A_utf8, A_clist, A_active, A_state, A_maxv, A_maxh, A_full,
    A_close, A_type, A_dock, A_chgstate, A_check, A_supported;

/* drag state */
static int dmode; /* 1 move, 2 resize */
static Window dwin;
static int dx0, dy0, dw0, dh0, drx, dry;
static Time last_title_click;
static int last_desk_item = -1;
static Time last_desk_click;

static void draw_frame(Client *c);
static void draw_panel(void);
static void draw_desk(void);
static void draw_menu(void);
static void focus_client(Client *c);

/* ---------- helpers ---------- */
static int xerr(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }
static int wm_running;
static int startup_err(Display *d, XErrorEvent *e) { (void)d; (void)e; wm_running = 1; return 0; }
static void on_usr1(int s) { (void)s; usr1 = 1; }
static void on_usr2(int s) { (void)s; usr2 = 1; }
static void on_term(int s) { (void)s; running = 0; }
static void on_chld(int s) { (void)s; while (waitpid(-1, NULL, WNOHANG) > 0) {} }

static void spawn(const char *cmd) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(1);
    }
}

static Client *find_win(Window w) { for (int i = 0; i < ncl; i++) if (cl[i].win == w) return &cl[i]; return NULL; }
static Client *find_frame(Window w) { for (int i = 0; i < ncl; i++) if (cl[i].frame == w) return &cl[i]; return NULL; }

static cairo_t *cbegin(Drawable d, int w, int h, cairo_surface_t **s) {
    *s = cairo_xlib_surface_create(dpy, d, DefaultVisual(dpy, scr), w, h);
    cairo_t *cr = cairo_create(*s);
    cairo_push_group(cr);
    return cr;
}
static void cend(cairo_t *cr, cairo_surface_t *s) {
    cairo_pop_group_to_source(cr);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
}
static void fontsel(cairo_t *cr, double size, int bold) {
    cairo_select_font_face(cr, "Roboto", CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}
static double twidth(cairo_t *cr, const char *s, double size, int bold) {
    cairo_text_extents_t e; fontsel(cr, size, bold); cairo_text_extents(cr, s, &e); return e.x_advance;
}
static double text(cairo_t *cr, const char *s, double x, double y, double size, int bold) {
    fontsel(cr, size, bold); cairo_move_to(cr, x, y); cairo_show_text(cr, s); return twidth(cr, s, size, bold);
}
static void fit(cairo_t *cr, const char *s, double maxw, double size, int bold, char *out, size_t n) {
    snprintf(out, n, "%s", s);
    if (twidth(cr, out, size, bold) <= maxw) return;
    size_t l = strlen(out);
    while (l > 1) {
        l--;
        while (l > 0 && ((unsigned char)out[l] & 0xC0) == 0x80) l--;
        out[l] = 0;
        char t[220]; snprintf(t, sizeof t, "%s…", out);
        if (twidth(cr, t, size, bold) <= maxw) { snprintf(out, n, "%s", t); return; }
    }
}
static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

/* ---------- icons (drawn with cairo, 96x96 design grid) ---------- */
static void draw_icon(cairo_t *cr, const char *kind, double x, double y, double s) {
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s / 96.0, s / 96.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    RGB(cr, 0x555555);
    if (!strcmp(kind, "trash")) {
        cairo_set_line_width(cr, 4);
        cairo_move_to(cr, 36, 18); cairo_line_to(cr, 36, 12); cairo_curve_to(cr, 36, 8, 38, 8, 40, 8);
        cairo_line_to(cr, 56, 8); cairo_curve_to(cr, 58, 8, 60, 8, 60, 12); cairo_line_to(cr, 60, 18); cairo_stroke(cr);
        cairo_set_line_width(cr, 5); cairo_move_to(cr, 14, 20); cairo_line_to(cr, 82, 20); cairo_stroke(cr);
        cairo_move_to(cr, 20, 22); cairo_line_to(cr, 76, 22); cairo_line_to(cr, 71, 84);
        cairo_curve_to(cr, 70.5, 89, 68, 89, 65, 89); cairo_line_to(cr, 31, 89);
        cairo_curve_to(cr, 28, 89, 25.5, 89, 25, 84); cairo_close_path(cr); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 3);
        cairo_move_to(cr, 38, 34); cairo_line_to(cr, 39.5, 74); cairo_stroke(cr);
        cairo_move_to(cr, 58, 34); cairo_line_to(cr, 56.5, 74); cairo_stroke(cr);
    } else if (!strcmp(kind, "terminal")) {
        rrect(cr, 8, 14, 80, 68, 3); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 3.5);
        cairo_move_to(cr, 16, 24); cairo_line_to(cr, 23, 30); cairo_line_to(cr, 16, 36); cairo_stroke(cr);
        cairo_move_to(cr, 28, 36); cairo_line_to(cr, 38, 36); cairo_stroke(cr);
    } else if (!strcmp(kind, "edit")) {
        rrect(cr, 18, 6, 60, 84, 5); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 4);
        for (int i = 0; i < 4; i++) { cairo_move_to(cr, 30, 26 + i * 16); cairo_line_to(cr, 66, 26 + i * 16); cairo_stroke(cr); }
    } else if (!strcmp(kind, "web")) {
        cairo_set_line_width(cr, 5);
        cairo_arc(cr, 48, 48, 38, 0, 2 * M_PI); cairo_stroke(cr);
        cairo_move_to(cr, 10, 48); cairo_line_to(cr, 86, 48); cairo_stroke(cr);
        cairo_save(cr); cairo_translate(cr, 48, 48); cairo_scale(cr, 0.45, 1);
        cairo_new_sub_path(cr); cairo_arc(cr, 0, 0, 38, 0, 2 * M_PI); cairo_restore(cr); cairo_stroke(cr);
    } else if (!strcmp(kind, "store")) {
        cairo_set_line_width(cr, 6); cairo_new_sub_path(cr); cairo_arc(cr, 48, 34, 20, M_PI, 2 * M_PI); cairo_stroke(cr);
        rrect(cr, 10, 32, 76, 58, 7); cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1); text(cr, "TX", 48 - twidth(cr, "TX", 34, 1) / 2, 74, 34, 1);
    } else if (!strcmp(kind, "folder")) {
        cairo_move_to(cr, 8, 22); cairo_line_to(cr, 36, 22); cairo_line_to(cr, 44, 32); cairo_line_to(cr, 88, 32);
        cairo_line_to(cr, 88, 80); cairo_line_to(cr, 8, 80); cairo_close_path(cr); cairo_fill(cr);
    } else {
        rrect(cr, 12, 12, 72, 72, 10); cairo_fill(cr);
    }
    cairo_restore(cr);
}

static void draw_bt(cairo_t *cr, double x, double y, double alpha, int off) {
    cairo_save(cr); cairo_translate(cr, x, y);
    cairo_set_source_rgba(cr, 1, 1, 1, alpha); cairo_set_line_width(cr, 2.2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 6.5, 7.5); cairo_line_to(cr, 17.5, 16.5); cairo_line_to(cr, 12, 21); cairo_line_to(cr, 12, 3);
    cairo_line_to(cr, 17.5, 7.5); cairo_line_to(cr, 6.5, 16.5); cairo_stroke(cr);
    if (off) { cairo_move_to(cr, 3, 21); cairo_line_to(cr, 21, 3); cairo_stroke(cr); }
    cairo_restore(cr);
}
static void draw_speaker(cairo_t *cr, double x, double y, double alpha, int state) {   /* 0 none, 1 muted, 2 low, 3 high */
    cairo_save(cr); cairo_translate(cr, x, y);
    cairo_set_source_rgba(cr, 1, 1, 1, alpha); cairo_set_line_width(cr, 2.2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3, 9); cairo_line_to(cr, 8, 9); cairo_line_to(cr, 13, 4); cairo_line_to(cr, 13, 20); cairo_line_to(cr, 8, 15); cairo_line_to(cr, 3, 15); cairo_close_path(cr); cairo_stroke(cr);
    if (state == 1) { cairo_move_to(cr, 17, 9); cairo_line_to(cr, 23, 15); cairo_move_to(cr, 23, 9); cairo_line_to(cr, 17, 15); cairo_stroke(cr); }
    else for (int i = 1; i <= (state == 3 ? 2 : state == 2 ? 1 : 0); i++) { cairo_new_sub_path(cr); cairo_arc(cr, 13, 12, 3.8 * i + 1.5, -M_PI / 3.2, M_PI / 3.2); cairo_stroke(cr); }
    cairo_restore(cr);
}
static void draw_wifi(cairo_t *cr, double x, double y, double alpha) {
    cairo_save(cr); cairo_translate(cr, x, y);
    cairo_set_source_rgba(cr, 1, 1, 1, alpha); cairo_set_line_width(cr, 2.4); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int i = 1; i <= 3; i++) { cairo_new_sub_path(cr); cairo_arc(cr, 12, 20, 5.5 * i, -3 * M_PI / 4, -M_PI / 4); cairo_stroke(cr); }
    cairo_arc(cr, 12, 20, 2, 0, 2 * M_PI); cairo_fill(cr);
    cairo_restore(cr);
}

/* ---------- window frames ---------- */
static int frame_hit(Client *c, int x, int y) { /* 1 min 2 max 3 close 4 title 5 grip 0 none */
    if (y < TITLE_H) {
        if (y >= 3 && y < 25) {
            int cx = c->w - BORDER - 4 - 22;
            if (x >= cx && x < cx + 22) return 3;
            if (x >= cx - 26 && x < cx - 4) return 2;
            if (x >= cx - 52 && x < cx - 30) return 1;
        }
        return 4;
    }
    if (x >= c->w - 18 && y >= c->h - 18) return 5;
    return 0;
}

static void draw_frame(Client *c) {
    /* No full-window buffer: borders are plain rectangles, only the title bar uses a small group.
       (A buffer the size of a maximized window costs several MB of GPU memory on every redraw.) */
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, c->frame, DefaultVisual(dpy, scr), c->w, c->h);
    cairo_t *cr = cairo_create(s);
    int foc = (fwin == c->win);
    RGB(cr, foc ? 0x555555 : 0x9aa3aa);
    cairo_rectangle(cr, 0, TITLE_H, BORDER, c->h - TITLE_H); cairo_rectangle(cr, c->w - BORDER, TITLE_H, BORDER, c->h - TITLE_H);
    cairo_rectangle(cr, 0, c->h - BORDER, c->w, BORDER); cairo_fill(cr);
    cairo_save(cr); cairo_rectangle(cr, 0, 0, c->w, TITLE_H); cairo_clip(cr); cairo_push_group(cr);
    RGB(cr, foc ? 0x555555 : 0x9aa3aa); cairo_paint(cr);
    char buf[200]; fit(cr, c->title, c->w - BORDER - 3 * 26 - 24, 14, 1, buf, sizeof buf);
    cairo_set_source_rgb(cr, 1, 1, 1); text(cr, buf, 12, 19.5, 14, 1);
    int cx = c->w - BORDER - 4 - 22;
    static const int kinds[3] = {3, 2, 1};
    for (int i = 0; i < 3; i++) {
        int bx = cx - 26 * i, k = kinds[i];
        if (c->hover == k) { if (k == 3) RGB(cr, 0xc0392b); else RGB(cr, foc ? 0x707070 : 0xb0b7bd); rrect(cr, bx, 3, 22, 22, 4); cairo_fill(cr); }
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_set_line_width(cr, 2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_new_path(cr);
        if (k == 1) { cairo_move_to(cr, bx + 6, 18); cairo_line_to(cr, bx + 16, 18); }
        else if (k == 2) { cairo_rectangle(cr, bx + 6, 8, 10, 10); }
        else { cairo_move_to(cr, bx + 6, 8); cairo_line_to(cr, bx + 16, 18); cairo_move_to(cr, bx + 16, 8); cairo_line_to(cr, bx + 6, 18); }
        cairo_stroke(cr);
    }
    cairo_pop_group_to_source(cr); cairo_paint(cr); cairo_restore(cr);
    if (!c->max) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.5); cairo_set_line_width(cr, 1.5);
        for (int i = 0; i < 2; i++) { int off = 6 + i * 5; cairo_move_to(cr, c->w - 3, c->h - 3 - off); cairo_line_to(cr, c->w - 3 - off, c->h - 3); }
        cairo_stroke(cr);
    }
    cairo_destroy(cr); cairo_surface_destroy(s);
}

static void send_cfg(Client *c) {
    XConfigureEvent ev; memset(&ev, 0, sizeof ev);
    ev.type = ConfigureNotify; ev.display = dpy; ev.event = c->win; ev.window = c->win;
    ev.x = c->x + BORDER; ev.y = c->y + TITLE_H; ev.width = c->w - 2 * BORDER; ev.height = c->h - TITLE_H - BORDER;
    ev.border_width = 0; ev.above = None; ev.override_redirect = False;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ev);
}
static void apply(Client *c) {
    XMoveResizeWindow(dpy, c->frame, c->x, c->y, c->w, c->h);
    XMoveResizeWindow(dpy, c->win, BORDER, TITLE_H, c->w - 2 * BORDER, c->h - TITLE_H - BORDER);
    send_cfg(c);
    draw_frame(c);
}
static void set_max(Client *c, int on) {
    if (on && !c->max) {
        c->sx = c->x; c->sy = c->y; c->sw = c->w; c->sh = c->h;
        c->x = 0; c->y = 0; c->w = SW; c->h = SH - PANEL_H; c->max = 1; apply(c);
    } else if (!on && c->max) {
        c->x = c->sx; c->y = c->sy; c->w = c->sw; c->h = c->sh; c->max = 0; apply(c);
    }
}
static void get_title(Client *c) {
    Atom t; int f; unsigned long n, after; unsigned char *d = NULL;
    c->title[0] = 0;
    if (XGetWindowProperty(dpy, c->win, A_name, 0, 100, False, A_utf8, &t, &f, &n, &after, &d) == Success && d) {
        if (n) snprintf(c->title, sizeof c->title, "%s", (char *)d);
        XFree(d);
    }
    if (!c->title[0]) { char *nm = NULL; if (XFetchName(dpy, c->win, &nm) && nm) { snprintf(c->title, sizeof c->title, "%s", nm); XFree(nm); } }
    if (!c->title[0]) strcpy(c->title, "Untitled");
}
static void update_list(void) {
    Window ws[MAXC];
    for (int i = 0; i < ncl; i++) ws[i] = cl[i].win;
    XChangeProperty(dpy, root, A_clist, XA_WINDOW, 32, PropModeReplace, (unsigned char *)ws, ncl);
}
static void focus_none(void) {
    fwin = None;
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    draw_panel();
}
static void focus_client(Client *c) {
    Window old = fwin;
    if (!c) { focus_none(); return; }
    if (c->iconic) { XMapWindow(dpy, c->frame); c->iconic = 0; }
    fwin = c->win;
    XRaiseWindow(dpy, c->frame);
    XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
    XChangeProperty(dpy, root, A_active, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&c->win, 1);
    draw_frame(c);
    if (old && old != fwin) { Client *o = find_win(old); if (o) draw_frame(o); }
    XRaiseWindow(dpy, panel);
    if (menu) XRaiseWindow(dpy, menu);
    draw_panel();
}
static void focus_last(void) {
    for (int i = ncl - 1; i >= 0; i--) if (!cl[i].iconic) { focus_client(&cl[i]); return; }
    focus_none();
}
static void iconify(Client *c) {
    XUnmapWindow(dpy, c->frame); c->iconic = 1;
    if (fwin == c->win) focus_last(); else draw_panel();
}
static void close_client(Client *c) {
    Atom *pr; int n, sent = 0;
    if (XGetWMProtocols(dpy, c->win, &pr, &n)) {
        for (int i = 0; i < n; i++) if (pr[i] == A_delete) sent = 1;
        XFree(pr);
    }
    if (sent) {
        XEvent e; memset(&e, 0, sizeof e);
        e.xclient.type = ClientMessage; e.xclient.window = c->win; e.xclient.message_type = A_proto;
        e.xclient.format = 32; e.xclient.data.l[0] = A_delete; e.xclient.data.l[1] = CurrentTime;
        XSendEvent(dpy, c->win, False, NoEventMask, &e);
    } else XKillClient(dpy, c->win);
}

static void manage(Window w, int existing) {
    XWindowAttributes a;
    static int casc;
    if (!XGetWindowAttributes(dpy, w, &a) || a.override_redirect) return;
    if (find_win(w) || w == panel || w == desk || w == menu || w == checkwin) return;
    {   /* docks / desktop windows are left alone */
        Atom t; int f; unsigned long n, after; unsigned char *d = NULL;
        if (XGetWindowProperty(dpy, w, A_type, 0, 8, False, XA_ATOM, &t, &f, &n, &after, &d) == Success && d) {
            int dock = n && ((Atom *)d)[0] == A_dock; XFree(d);
            if (dock) { XMapWindow(dpy, w); return; }
        }
    }
    if (ncl >= MAXC) { XMapWindow(dpy, w); return; }
    Client *c = &cl[ncl++]; memset(c, 0, sizeof *c); c->win = w;
    int cw = a.width, ch = a.height;
    if (cw < 80) cw = 80; if (ch < 50) ch = 50;
    if (cw > SW - 2 * BORDER) cw = SW - 2 * BORDER;
    if (ch > SH - PANEL_H - TITLE_H - BORDER) ch = SH - PANEL_H - TITLE_H - BORDER;
    c->w = cw + 2 * BORDER; c->h = ch + TITLE_H + BORDER;
    XSizeHints h; long sup; int usepos = 0;
    if (XGetWMNormalHints(dpy, w, &h, &sup) && (h.flags & (USPosition | PPosition)) && (a.x || a.y)) usepos = 1;
    if (existing || usepos) { c->x = a.x; c->y = a.y; }
    else { c->x = 170 + casc * 28; c->y = 30 + casc * 28; casc = (casc + 1) % 8; }
    if (c->x + c->w > SW) c->x = SW - c->w; if (c->x < 0) c->x = 0;
    if (c->y + c->h > SH - PANEL_H) c->y = SH - PANEL_H - c->h; if (c->y < 0) c->y = 0;
    c->frame = XCreateSimpleWindow(dpy, root, c->x, c->y, c->w, c->h, 0, 0, 0x555555);
    XSelectInput(dpy, c->frame, SubstructureRedirectMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | ExposureMask | LeaveWindowMask);
    XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask);
    XSetWindowBorderWidth(dpy, w, 0);
    XAddToSaveSet(dpy, w);
    if (a.map_state == IsViewable) c->ignore_unmap++;
    XReparentWindow(dpy, w, c->frame, BORDER, TITLE_H);
    XResizeWindow(dpy, w, c->w - 2 * BORDER, c->h - TITLE_H - BORDER);
    XGrabButton(dpy, Button1, AnyModifier, w, True, ButtonPressMask, GrabModeSync, GrabModeAsync, None, None);
    get_title(c);
    XMapWindow(dpy, w);
    XMapWindow(dpy, c->frame);
    update_list();
    focus_client(c);
}
static void unmanage(Client *c, int reparent) {
    Window w = c->win, f = c->frame; int had = (fwin == w);
    if (reparent) { XReparentWindow(dpy, w, root, c->x + BORDER, c->y + TITLE_H); XRemoveFromSaveSet(dpy, w); }
    XDestroyWindow(dpy, f);
    int i = (int)(c - cl);
    memmove(&cl[i], &cl[i + 1], (size_t)(ncl - i - 1) * sizeof(Client)); ncl--;
    if (dmode && dwin == f) { dmode = 0; XUngrabPointer(dpy, CurrentTime); }
    update_list();
    if (had) { fwin = None; focus_last(); } else draw_panel();
}

/* ---------- status / panel ---------- */
static void read_volume(void) {
    vol_state = 0; vol_pct = 0;
    FILE *f = popen("amixer sget Master 2>/dev/null || amixer sget PCM 2>/dev/null", "r"); if (!f) return;
    char l[300]; int v = -1, m = 0;
    while (fgets(l, sizeof l, f)) { char *p = strchr(l, '['); while (p) { int x; if (sscanf(p, "[%d%%]", &x) == 1) v = x; if (!strncmp(p, "[off]", 5)) m = 1; p = strchr(p + 1, '['); } }
    pclose(f);
    if (v >= 0) { vol_pct = v; vol_state = m || v == 0 ? 1 : v < 50 ? 2 : 3; }
}
static void read_status(void) {
    static int vtick;
    if (vtick++ % 3 == 0) read_volume();
    net_up = 0; bt_present = 0;
    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo")) continue;
            char p[300], st[16] = ""; snprintf(p, sizeof p, "/sys/class/net/%s/operstate", e->d_name);
            FILE *f = fopen(p, "r"); if (f) { if (fgets(st, sizeof st, f) && !strncmp(st, "up", 2)) net_up = 1; fclose(f); }
        }
        closedir(d);
    }
    d = opendir("/sys/class/bluetooth");
    if (d) { struct dirent *e; while ((e = readdir(d))) if (!strncmp(e->d_name, "hci", 3)) bt_present = 1; closedir(d); }
    if (bt_present) {   /* 1 = off, 2 = on (written by txos.bluetooth.service) */
        FILE *f = fopen("/run/txos-bluetooth.state", "r"); char st[8] = "";
        if (f) { if (fgets(st, sizeof st, f) && !strncmp(st, "on", 2)) bt_present = 2; fclose(f); }
    }
}

static void draw_panel(void) {
    cairo_surface_t *s; cairo_t *cr = cbegin(panel, SW, PANEL_H, &s);
    RGB(cr, 0x555555); cairo_paint(cr);
    /* TX logo button */
    if (logo && cairo_surface_status(logo) == CAIRO_STATUS_SUCCESS) {
        cairo_save(cr);
        double sc = (double)PANEL_H / cairo_image_surface_get_width(logo);
        cairo_scale(cr, sc, sc); cairo_set_source_surface(cr, logo, 0, 0); cairo_paint(cr);
        cairo_restore(cr);
    } else {
        cairo_set_source_rgb(cr, 1, 1, 1); cairo_arc(cr, 20, 20, 17, 0, 2 * M_PI); cairo_fill(cr);
        RGB(cr, 0x555555); text(cr, "TX", 8, 26, 17, 1);
    }
    /* clock */
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    char clk[8]; strftime(clk, sizeof clk, "%H:%M", &tm); snprintf(last_clock, sizeof last_clock, "%s", clk);
    double cw = twidth(cr, clk, 21, 1), clx = SW - 14 - cw;
    cairo_set_source_rgb(cr, 1, 1, 1); text(cr, clk, clx, 28, 21, 1);
    wifi_x = (int)clx - 14 - 24; bt_x = wifi_x - 10 - 24; vol_x = bt_x - 10 - 24;
    draw_speaker(cr, vol_x, 8, vol_state ? 1.0 : 0.3, vol_state);
    draw_bt(cr, bt_x, 8, bt_present == 2 ? 1.0 : (bt_present ? 0.55 : 0.3), bt_present == 1);
    draw_wifi(cr, wifi_x, 8, net_up ? 1.0 : 0.4);
    /* tasks */
    int left = PANEL_H + 10, right = vol_x - 14;
    if (ncl > 0) {
        int bw = (right - left) / ncl - 4; if (bw > 180) bw = 180; if (bw < 40) bw = 40;
        for (int i = 0; i < ncl; i++) {
            int x = left + i * (bw + 4); trx[i] = x; trw[i] = bw;
            int foc = (cl[i].win == fwin && !cl[i].iconic);
            if (foc) RGB(cr, 0x727272); else RGB(cr, 0x626262);
            rrect(cr, x, 5, bw, PANEL_H - 10, 4); cairo_fill(cr);
            char buf[200]; fit(cr, cl[i].title, bw - 20, 13, 0, buf, sizeof buf);
            cairo_set_source_rgba(cr, 1, 1, 1, cl[i].iconic ? 0.55 : 1.0); text(cr, buf, x + 10, 25, 13, 0);
        }
    }
    cend(cr, s);
}
static void panel_click(int x) {
    if (x < PANEL_H) { extern void toggle_menu(void); toggle_menu(); return; }
    for (int i = 0; i < ncl; i++)
        if (x >= trx[i] && x < trx[i] + trw[i]) {
            if (cl[i].win == fwin && !cl[i].iconic) iconify(&cl[i]); else focus_client(&cl[i]);
            return;
        }
    if (x >= wifi_x && x < wifi_x + 24) spawn("txapplet network");
    else if (x >= bt_x && x < bt_x + 24) spawn("txapplet bluetooth");
    else if (x >= vol_x && x < vol_x + 24) spawn("txapplet volume");
}

/* ---------- desktop ---------- */
static int rows(void) { int r = (SH - PANEL_H - 16) / CELL_H; return r < 1 ? 1 : r; }
static void cell_pos(int i, int *x, int *y) { *x = 12 + (i / rows()) * CELL_W; *y = 12 + (i % rows()) * CELL_H; }

static int bg_dirty = 1;
static void make_bg(void) {   /* 16 px wide strip, tiled by the X server: ~60 KB instead of an 8 MB buffer per redraw */
    int dh = SH - PANEL_H;
    Pixmap pm = XCreatePixmap(dpy, root, 16, (unsigned)dh, (unsigned)DefaultDepth(dpy, scr));
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, pm, DefaultVisual(dpy, scr), 16, dh);
    cairo_t *cr = cairo_create(s);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, dh);
#define CHN(h, sh) (((h) >> (sh) & 255) / 255.0)
    cairo_pattern_add_color_stop_rgb(g, 0.0, CHN(bg_top, 16), CHN(bg_top, 8), CHN(bg_top, 0));
    cairo_pattern_add_color_stop_rgb(g, 0.25, CHN(bg_top, 16), CHN(bg_top, 8), CHN(bg_top, 0));
    cairo_pattern_add_color_stop_rgb(g, 1.0, CHN(bg_bot, 16), CHN(bg_bot, 8), CHN(bg_bot, 0));
    cairo_set_source(cr, g); cairo_paint(cr); cairo_pattern_destroy(g);
    cairo_destroy(cr); cairo_surface_destroy(s);
    XSetWindowBackgroundPixmap(dpy, desk, pm); XFreePixmap(dpy, pm);
    bg_dirty = 0;
}
static void draw_desk(void) {
    int dh = SH - PANEL_H;
    if (bg_dirty) make_bg();
    XClearWindow(dpy, desk);   /* repaint the tiled gradient, then draw the icons on top (no screen-sized buffer) */
    cairo_surface_t *s = cairo_xlib_surface_create(dpy, desk, DefaultVisual(dpy, scr), SW, dh);
    cairo_t *cr = cairo_create(s);
    for (int i = 0; i < ndi; i++) {
        int x, y; cell_pos(i, &x, &y);
        if (i == dsel) { cairo_set_source_rgba(cr, 0.33, 0.33, 0.33, 0.16); rrect(cr, x, y, CELL_W - 6, CELL_H - 6, 8); cairo_fill(cr); }
        draw_icon(cr, dicons[i].icon, x + (CELL_W - 6 - ICON_S) / 2.0, y + 6, ICON_S);
        char buf[80]; fit(cr, dicons[i].name, CELL_W - 12, 15, 1, buf, sizeof buf);
        double w = twidth(cr, buf, 15, 1);
        RGB(cr, 0x555555); text(cr, buf, x + (CELL_W - 6 - w) / 2.0, y + 6 + ICON_S + 22, 15, 1);
    }
    cairo_destroy(cr); cairo_surface_destroy(s);
}
static void desk_press(XButtonEvent *b) {
    int hit = -1;
    for (int i = 0; i < ndi; i++) { int x, y; cell_pos(i, &x, &y); if (b->x >= x && b->x < x + CELL_W - 6 && b->y >= y && b->y < y + CELL_H - 6) hit = i; }
    if (b->button == Button1 && hit >= 0 && hit == last_desk_item && b->time - last_desk_click < 450) { spawn(dicons[hit].cmd); last_desk_item = -1; }
    else { last_desk_item = hit; last_desk_click = b->time; }
    if (dsel != hit) { dsel = hit; draw_desk(); }
}

/* ---------- start menu ---------- */
static int cmd_exists(const char *cmd) {
    while (*cmd == ' ') cmd++;
    if (!*cmd || *cmd == '@' || !strncmp(cmd, "sudo", 4)) return 1;
    char tok[100]; int n = 0;
    while (cmd[n] && cmd[n] != ' ' && n < 99) { tok[n] = cmd[n]; n++; }
    tok[n] = 0;
    if (strchr(tok, '/')) return access(tok, X_OK) == 0;
    const char *pe = getenv("PATH"); if (!pe) pe = "/usr/local/bin:/usr/bin:/bin";
    char pth[800]; snprintf(pth, sizeof pth, "%s", pe);
    for (char *d = strtok(pth, ":"); d; d = strtok(NULL, ":")) {
        char f[400]; snprintf(f, sizeof f, "%s/%s", d, tok);
        if (access(f, X_OK) == 0) return 1;
    }
    const char *alt = strstr(cmd, "||");
    return alt ? cmd_exists(alt + 2) : 0;
}
/* ---- installed applications: .desktop files ---- */
typedef struct { char name[64]; char exec[220]; int cat, term; } DApp;
static DApp dapps[600]; static int ndapps; static long dapps_sig = -1;
static const char *catname[] = {"Accessories", "Development", "Education", "Games", "Graphics", "Internet", "Media", "Office", "System", "Other"};
#define NCAT 10
enum { R_ITEM, R_SEP, R_CAT, R_APP, R_BACK };
typedef struct { char label[72]; int kind, idx; } Row;
static Row mrows[700]; static int nrows, menu_level, menu_scroll, menu_total;

static int map_cat(const char *c) {
    if (strstr(c, "Game")) return 3;
    if (strstr(c, "Development")) return 1;
    if (strstr(c, "Graphics")) return 4;
    if (strstr(c, "WebBrowser") || strstr(c, "Network") || strstr(c, "Email") || strstr(c, "InstantMessaging")) return 5;
    if (strstr(c, "AudioVideo") || strstr(c, "Audio") || strstr(c, "Video") || strstr(c, "Player")) return 6;
    if (strstr(c, "Office")) return 7;
    if (strstr(c, "Education") || strstr(c, "Science")) return 2;
    if (strstr(c, "System") || strstr(c, "Settings") || strstr(c, "Monitor")) return 8;
    if (strstr(c, "Utility") || strstr(c, "Accessories")) return 0;
    return 9;
}
static int app_dirs(char dirs[][300]) {
    int n = 0; const char *ov = getenv("TXDESK_APPS_DIR"), *h = getenv("HOME");
    if (ov) { char t[900]; snprintf(t, sizeof t, "%s", ov); for (char *d = strtok(t, ":"); d && n < 4; d = strtok(NULL, ":")) snprintf(dirs[n++], 300, "%s", d); return n; }
    snprintf(dirs[n++], 300, "/usr/share/applications"); snprintf(dirs[n++], 300, "/usr/local/share/applications");
    snprintf(dirs[n++], 300, "%s/.local/share/applications", h ? h : ""); return n;
}
static int cmp_dapp(const void *a, const void *b) {
    const DApp *x = a, *y = b; if (x->cat != y->cat) return x->cat - y->cat; return strcasecmp(x->name, y->name);
}
static void parse_desktop(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[700], name[64] = "", exec[220] = "", cats[240] = "", tryexec[120] = "";
    int in = 0, nodisp = 0, hidden = 0, term = 0, isapp = 0, only = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { in = !strcmp(line, "[Desktop Entry]"); continue; }
        if (!in) continue;
        if (!strncmp(line, "Name=", 5) && !name[0]) snprintf(name, sizeof name, "%s", line + 5);
        else if (!strncmp(line, "Exec=", 5) && !exec[0]) snprintf(exec, sizeof exec, "%s", line + 5);
        else if (!strncmp(line, "Categories=", 11)) snprintf(cats, sizeof cats, "%s", line + 11);
        else if (!strncmp(line, "TryExec=", 8)) snprintf(tryexec, sizeof tryexec, "%s", line + 8);
        else if (!strcmp(line, "NoDisplay=true")) nodisp = 1;
        else if (!strcmp(line, "Hidden=true")) hidden = 1;
        else if (!strcmp(line, "Terminal=true")) term = 1;
        else if (!strcmp(line, "Type=Application")) isapp = 1;
        else if (!strncmp(line, "OnlyShowIn=", 11)) only = 1;
    }
    fclose(f);
    if (!isapp || nodisp || hidden || only || !name[0] || !exec[0] || ndapps >= 600) return;
    if (tryexec[0] && !cmd_exists(tryexec)) return;
    for (int i = 0; i < ndapps; i++) if (!strcasecmp(dapps[i].name, name)) return;
    DApp *d = &dapps[ndapps]; memset(d, 0, sizeof *d); snprintf(d->name, sizeof d->name, "%s", name);
    size_t j = 0;   /* drop %f %U ... field codes */
    for (size_t i = 0; exec[i] && j < sizeof d->exec - 1; i++) {
        if (exec[i] == '%') { if (exec[i + 1] == '%') { d->exec[j++] = '%'; i++; } else if (exec[i + 1]) i++; } else d->exec[j++] = exec[i];
    }
    while (j > 0 && d->exec[j - 1] == ' ') j--; d->exec[j] = 0;
    d->cat = map_cat(cats); d->term = term; ndapps++;
}
static void scan_apps(void) {
    char dirs[4][300]; int nd = app_dirs(dirs); long sig = 0; struct stat st;
    for (int i = 0; i < nd; i++) if (stat(dirs[i], &st) == 0) sig += (long)st.st_mtime + (long)st.st_size;
    if (sig == dapps_sig) return;
    dapps_sig = sig; ndapps = 0;
    for (int i = 0; i < nd; i++) {
        DIR *d = opendir(dirs[i]); if (!d) continue; struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name); if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
            char p[700]; snprintf(p, sizeof p, "%s/%s", dirs[i], e->d_name); parse_desktop(p);
        }
        closedir(d);
    }
    qsort(dapps, (size_t)ndapps, sizeof(DApp), cmp_dapp);
}
static void add_row(const char *l, int kind, int idx) {
    if (nrows >= 700) return; if (kind == R_SEP && (nrows == 0 || mrows[nrows - 1].kind == R_SEP)) return;
    snprintf(mrows[nrows].label, sizeof mrows[nrows].label, "%s", l); mrows[nrows].kind = kind; mrows[nrows].idx = idx; nrows++;
}
static int row_h(int kind) { return kind == R_SEP ? SEP_H : ITEM_H; }
static void build_rows(void) {
    nrows = 0;
    if (menu_level == 0) {
        for (int i = 0; i < nmi; i++) {
            if (!strcmp(mitems[i].name, "-")) add_row("", R_SEP, 0);
            else if (!strcmp(mitems[i].name, "@apps")) { for (int c = 0; c < NCAT; c++) { int n = 0; for (int k = 0; k < ndapps; k++) n += dapps[k].cat == c; if (n) add_row(catname[c], R_CAT, c); } }
            else if (cmd_exists(mitems[i].cmd)) add_row(mitems[i].name, R_ITEM, i);
        }
        while (nrows && mrows[nrows - 1].kind == R_SEP) nrows--;
    } else {
        add_row("Back", R_BACK, 0);
        for (int k = 0; k < ndapps; k++) if (dapps[k].cat == menu_level - 1) add_row(dapps[k].name, R_APP, k);
    }
}
static void compute_menu_h(void) {
    int t = 12; for (int i = 0; i < nrows; i++) t += row_h(mrows[i].kind);
    int maxh = SH - PANEL_H - 24; menu_total = t; menu_h = t < maxh ? t : maxh;
    int mx = t - menu_h; if (menu_scroll > mx) menu_scroll = mx; if (menu_scroll < 0) menu_scroll = 0;
}
static int menu_item_at(int y) {
    int cy = 6 - menu_scroll;
    if (y < 0 || y >= menu_h) return -1;
    for (int i = 0; i < nrows; i++) { int h = row_h(mrows[i].kind); if (y >= cy && y < cy + h) return mrows[i].kind == R_SEP ? -1 : i; cy += h; }
    return -1;
}
static void draw_menu(void) {
    if (!menu) return;
    cairo_surface_t *s; cairo_t *cr = cbegin(menu, MENU_W, menu_h, &s);
    RGB(cr, 0x555555); cairo_paint(cr);
    int cy = 6 - menu_scroll;
    for (int i = 0; i < nrows; i++) {
        Row *r = &mrows[i]; int h = row_h(r->kind);
        if (cy + h < 0 || cy > menu_h) { cy += h; continue; }
        if (r->kind == R_SEP) { cairo_set_source_rgba(cr, 1, 1, 1, 0.25); cairo_rectangle(cr, 14, cy + SEP_H / 2, MENU_W - 28, 1); cairo_fill(cr); cy += h; continue; }
        if (i == mhover) { RGB(cr, 0x727272); rrect(cr, 6, cy, MENU_W - 12, ITEM_H, 4); cairo_fill(cr); }
        cairo_set_source_rgb(cr, 1, 1, 1);
        char buf[100]; fit(cr, r->label, MENU_W - 70, 16, 0, buf, sizeof buf);
        if (r->kind == R_BACK) {
            cairo_set_line_width(cr, 2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_move_to(cr, 26, cy + 12); cairo_line_to(cr, 19, cy + 19); cairo_line_to(cr, 26, cy + 26); cairo_stroke(cr);
            text(cr, buf, 40, cy + 25, 16, 0);
        } else {
            text(cr, buf, 20, cy + 25, 16, 0);
            if (r->kind == R_CAT) { cairo_set_line_width(cr, 2); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_move_to(cr, MENU_W - 28, cy + 12); cairo_line_to(cr, MENU_W - 21, cy + 19); cairo_line_to(cr, MENU_W - 28, cy + 26); cairo_stroke(cr); }
        }
        cy += h;
    }
    if (menu_total > menu_h) { double th = (double)menu_h * menu_h / menu_total, ty = (double)menu_scroll / (menu_total - menu_h) * (menu_h - th); cairo_set_source_rgba(cr, 1, 1, 1, 0.35); rrect(cr, MENU_W - 6, ty + 2, 4, th - 4, 2); cairo_fill(cr); }
    cend(cr, s);
}
void close_menu(void) {
    if (!menu) return;
    XUngrabPointer(dpy, CurrentTime); XDestroyWindow(dpy, menu); menu = 0; mhover = -1;
}
static void menu_rebuild(void) {
    build_rows(); compute_menu_h(); mhover = -1;
    if (menu) { XMoveResizeWindow(dpy, menu, 0, SH - PANEL_H - menu_h, MENU_W, (unsigned)menu_h); draw_menu(); }
}
void toggle_menu(void) {
    if (menu) { close_menu(); return; }
    menu_level = 0; menu_scroll = 0; scan_apps(); build_rows(); compute_menu_h();
    XSetWindowAttributes sa; sa.override_redirect = True; sa.background_pixel = 0x555555;
    sa.event_mask = ExposureMask | ButtonPressMask | PointerMotionMask;
    menu = XCreateWindow(dpy, root, 0, SH - PANEL_H - menu_h, MENU_W, menu_h, 0, CopyFromParent, InputOutput, CopyFromParent,
                         CWOverrideRedirect | CWBackPixel | CWEventMask, &sa);
    XMapRaised(dpy, menu);
    XGrabPointer(dpy, menu, False, ButtonPressMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    draw_menu();
}
static void launch_app(const DApp *d) {
    if (!d->term) { char cmd[300]; snprintf(cmd, sizeof cmd, "%s", d->exec); spawn(cmd); return; }
    char path[120]; snprintf(path, sizeof path, "/tmp/txdesk-%d-term.sh", (int)getuid());
    FILE *f = fopen(path, "w"); if (!f) return; fprintf(f, "#!/bin/sh\nexec %s\n", d->exec); fclose(f); chmod(path, 0700);
    char cmd[300]; snprintf(cmd, sizeof cmd, "if command -v lxterminal >/dev/null 2>&1; then lxterminal -e %s; else xterm -e %s; fi", path, path); spawn(cmd);
}
static void launch(const char *cmd) {
    if (!strcmp(cmd, "@quit")) running = 0; else spawn(cmd);
}

/* ---------- config ---------- */
static void add_item(Item *arr, int *n, const char *a, const char *b, const char *c) {
    if (*n >= MAXI) return;
    Item *it = &arr[(*n)++]; memset(it, 0, sizeof *it);
    snprintf(it->name, sizeof it->name, "%s", a); snprintf(it->icon, sizeof it->icon, "%s", b); snprintf(it->cmd, sizeof it->cmd, "%s", c);
}
static void defaults(void) {
    add_item(dicons, &ndi, "Trash", "trash", "txfiles trash:");
    add_item(dicons, &ndi, "Files", "folder", "txfiles");
    add_item(dicons, &ndi, "Terminal", "terminal", "lxterminal || xterm");
    add_item(dicons, &ndi, "TX Store", "store", "txstore");
    add_item(mitems, &nmi, "Terminal", "", "lxterminal || xterm");
    add_item(mitems, &nmi, "Files", "", "txfiles");
    add_item(mitems, &nmi, "Text Editor", "", "geany");
    add_item(mitems, &nmi, "TX Store", "", "txstore");
    add_item(mitems, &nmi, "-", "", "");
    add_item(mitems, &nmi, "@apps", "", "");
    add_item(mitems, &nmi, "-", "", "");
    add_item(mitems, &nmi, "Setup", "", "txsetup");
    add_item(mitems, &nmi, "-", "", "");
    add_item(mitems, &nmi, "Restart", "", "sudo reboot");
    add_item(mitems, &nmi, "Shut Down", "", "sudo poweroff");
    add_item(mitems, &nmi, "Log Out", "", "@quit");
}
static void load_config(void) {
    char path[300]; const char *h = getenv("HOME");
    snprintf(path, sizeof path, "%s/.config/txdesk/config", h ? h : "");
    FILE *f = fopen(path, "r");
    if (!f) return;
    Item d2[MAXI], m2[MAXI]; int nd = 0, nm = 0; char line[400];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "desktop=", 8)) {
            char *a = line + 8, *b = strchr(a, '|'); if (!b) continue; *b++ = 0;
            char *c = strchr(b, '|'); if (!c) continue; *c++ = 0;
            add_item(d2, &nd, a, b, c);
        } else if (!strncmp(line, "menu=", 5)) {
            char *a = line + 5, *b = strchr(a, '|');
            if (b) *b++ = 0;
            add_item(m2, &nm, a, "", b ? b : "");
        }
    }
    fclose(f);
    if (nd) { memcpy(dicons, d2, sizeof d2); ndi = nd; }
    if (nm) { memcpy(mitems, m2, sizeof m2); nmi = nm; }
}

static void load_bg(void) {
    char path[300]; const char *h = getenv("HOME");
    snprintf(path, sizeof path, "%s/.config/txdesk/config", h ? h : "");
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[400];
    while (fgets(line, sizeof line, f)) {
        unsigned t, b;
        if (!strncmp(line, "background=#", 12) && sscanf(line + 12, "%6x|#%6x", &t, &b) == 2) { bg_top = t; bg_bot = b; }
    }
    fclose(f);
}

/* ---------- events ---------- */
static void frame_press(Client *c, XButtonEvent *b) {
    if (b->button != Button1) return;
    int hit = frame_hit(c, b->x, b->y);
    focus_client(c);
    if (hit == 3) close_client(c);
    else if (hit == 2) set_max(c, !c->max);
    else if (hit == 1) iconify(c);
    else if (hit == 4) {
        if (b->time - last_title_click < 400) { set_max(c, !c->max); last_title_click = 0; return; }
        last_title_click = b->time;
        if (c->max) return;
        dmode = 1; dwin = c->frame; dx0 = b->x_root - c->x; dy0 = b->y_root - c->y;
        XGrabPointer(dpy, root, False, ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    } else if (hit == 5 && !c->max) {
        dmode = 2; dwin = c->frame; drx = b->x_root; dry = b->y_root; dw0 = c->w; dh0 = c->h;
        XGrabPointer(dpy, root, False, ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    }
}

static void handle(XEvent *e) {
    switch (e->type) {
    case MapRequest: {
        Client *c = find_win(e->xmaprequest.window);
        if (c) focus_client(c); else manage(e->xmaprequest.window, 0);
        break; }
    case ConfigureRequest: {
        XConfigureRequestEvent *r = &e->xconfigurerequest; Client *c = find_win(r->window);
        if (c) {
            if (!c->max) {
                if (r->value_mask & CWWidth) c->w = r->width + 2 * BORDER;
                if (r->value_mask & CWHeight) c->h = r->height + TITLE_H + BORDER;
            }
            apply(c);
        } else {
            XWindowChanges wc; wc.x = r->x; wc.y = r->y; wc.width = r->width; wc.height = r->height;
            wc.border_width = r->border_width; wc.sibling = r->above; wc.stack_mode = r->detail;
            XConfigureWindow(dpy, r->window, r->value_mask, &wc);
        }
        break; }
    case UnmapNotify: {
        Client *c = find_win(e->xunmap.window);
        if (!c) break;
        if (c->ignore_unmap > 0) { c->ignore_unmap--; break; }
        unmanage(c, 1);
        break; }
    case DestroyNotify: {
        Client *c = find_win(e->xdestroywindow.window);
        if (c) unmanage(c, 0);
        break; }
    case PropertyNotify: {
        Client *c = find_win(e->xproperty.window);
        if (c && (e->xproperty.atom == XA_WM_NAME || e->xproperty.atom == A_name)) { get_title(c); draw_frame(c); draw_panel(); }
        break; }
    case ClientMessage: {
        XClientMessageEvent *m = &e->xclient; Client *c = find_win(m->window);
        if (!c) break;
        if (m->message_type == A_state) {
            Atom a1 = m->data.l[1], a2 = m->data.l[2];
            if (a1 == A_maxv || a1 == A_maxh || a1 == A_full || a2 == A_maxv || a2 == A_maxh || a2 == A_full) {
                int act = m->data.l[0]; set_max(c, act == 2 ? !c->max : act == 1);
            }
        } else if (m->message_type == A_chgstate && m->data.l[0] == IconicState) iconify(c);
        else if (m->message_type == A_active) focus_client(c);
        else if (m->message_type == A_close) close_client(c);
        break; }
    case Expose: {
        if (e->xexpose.count) break;
        Window w = e->xexpose.window; Client *c;
        if (w == panel) draw_panel(); else if (w == desk) draw_desk(); else if (w == menu) draw_menu();
        else if ((c = find_frame(w))) draw_frame(c);
        break; }
    case ButtonPress: {
        XButtonEvent *b = &e->xbutton; Client *c;
        if (menu && b->window == menu) {
            if (b->button == Button4 || b->button == Button5) { menu_scroll += b->button == Button4 ? -2 * ITEM_H : 2 * ITEM_H; compute_menu_h(); draw_menu(); break; }
            int inside = b->x >= 0 && b->x < MENU_W && b->y >= 0 && b->y < menu_h;
            int it = inside ? menu_item_at(b->y) : -1;
            if (it >= 0 && b->button == Button1) {
                Row r = mrows[it];
                if (r.kind == R_CAT) { menu_level = r.idx + 1; menu_scroll = 0; menu_rebuild(); }
                else if (r.kind == R_BACK) { menu_level = 0; menu_scroll = 0; menu_rebuild(); }
                else if (r.kind == R_APP) { DApp d = dapps[r.idx]; close_menu(); launch_app(&d); }
                else { char cmd[200]; snprintf(cmd, sizeof cmd, "%s", mitems[r.idx].cmd); close_menu(); launch(cmd); }
            } else close_menu();
        } else if (b->window == panel) {
            if (b->button == Button1) panel_click(b->x);
            else if ((b->button == Button4 || b->button == Button5) && b->x >= vol_x - 4 && b->x < vol_x + 28) {
                spawn(b->button == Button4 ? "amixer -q sset Master 5%+ unmute || amixer -q sset PCM 5%+ unmute" : "amixer -q sset Master 5%- unmute || amixer -q sset PCM 5%- unmute");
                read_volume(); draw_panel();
            }
        }
        else if (b->window == desk) desk_press(b);
        else if ((c = find_win(b->window))) { focus_client(c); XAllowEvents(dpy, ReplayPointer, b->time); }
        else if ((c = find_frame(b->window))) frame_press(c, b);
        break; }
    case ButtonRelease:
        if (dmode) {
            dmode = 0; XUngrabPointer(dpy, CurrentTime);
            Client *c = find_frame(dwin); if (c) send_cfg(c);
        }
        break;
    case MotionNotify: {
        XEvent n; while (XCheckTypedWindowEvent(dpy, e->xmotion.window, MotionNotify, &n)) *e = n;
        XMotionEvent *m = &e->xmotion;
        if (menu && m->window == menu) {
            int it = (m->x >= 0 && m->x < MENU_W) ? menu_item_at(m->y) : -1;
            if (it != mhover) { mhover = it; draw_menu(); }
        } else if (dmode) {
            Client *c = find_frame(dwin);
            if (!c) { dmode = 0; break; }
            if (dmode == 1) {
                c->x = m->x_root - dx0; c->y = m->y_root - dy0;
                if (c->y < 0) c->y = 0; if (c->y > SH - PANEL_H - TITLE_H) c->y = SH - PANEL_H - TITLE_H;
                XMoveWindow(dpy, c->frame, c->x, c->y);
            } else {
                c->w = dw0 + m->x_root - drx; c->h = dh0 + m->y_root - dry;
                if (c->w < 140) c->w = 140; if (c->h < 90) c->h = 90;
                apply(c);
            }
        } else {
            Client *c = find_frame(m->window);
            if (c) { int h = frame_hit(c, m->x, m->y); if (h > 3) h = 0; if (h != c->hover) { c->hover = h; draw_frame(c); } }
        }
        break; }
    case LeaveNotify: {
        Client *c = find_frame(e->xcrossing.window);
        if (c && c->hover) { c->hover = 0; draw_frame(c); }
        break; }
    case KeyPress: {
        if (!(e->xkey.state & Mod1Mask)) break;
        KeySym ks = XKeycodeToKeysym(dpy, e->xkey.keycode, 0);
        Client *c = find_win(fwin);
        if (ks == XK_F4 && c) close_client(c);
        else if (ks == XK_Tab && ncl) {
            int cur = c ? (int)(c - cl) : -1;
            focus_client(&cl[(cur + 1) % ncl]);
        }
        break; }
    }
}

static void grab_key(KeySym ks) {
    KeyCode kc = XKeysymToKeycode(dpy, ks);
    unsigned int mods[4] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
    for (int i = 0; i < 4; i++) XGrabKey(dpy, kc, Mod1Mask | mods[i], root, True, GrabModeAsync, GrabModeAsync);
}

int main(void) {
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "txdesk: cannot open display\n"); return 1; }
    scr = DefaultScreen(dpy); root = RootWindow(dpy, scr);
    SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);
    XSetErrorHandler(startup_err);
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask);
    XSync(dpy, False);
    if (wm_running) { fprintf(stderr, "txdesk: another window manager is running\n"); return 1; }
    XSetErrorHandler(xerr);
    fcntl(ConnectionNumber(dpy), F_SETFD, FD_CLOEXEC);

    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_chld; sa.sa_flags = SA_RESTART | SA_NOCLDSTOP; sigaction(SIGCHLD, &sa, NULL);
    signal(SIGUSR1, on_usr1); signal(SIGUSR2, on_usr2); signal(SIGTERM, on_term); signal(SIGINT, on_term);

    A_proto = XInternAtom(dpy, "WM_PROTOCOLS", False); A_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    A_name = XInternAtom(dpy, "_NET_WM_NAME", False); A_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    A_clist = XInternAtom(dpy, "_NET_CLIENT_LIST", False); A_active = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    A_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    A_maxv = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False); A_maxh = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    A_full = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False); A_close = XInternAtom(dpy, "_NET_CLOSE_WINDOW", False);
    A_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False); A_dock = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
    A_chgstate = XInternAtom(dpy, "WM_CHANGE_STATE", False); A_check = XInternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", False);
    A_supported = XInternAtom(dpy, "_NET_SUPPORTED", False);

    /* EWMH basics */
    checkwin = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
    XChangeProperty(dpy, root, A_check, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&checkwin, 1);
    XChangeProperty(dpy, checkwin, A_check, XA_WINDOW, 32, PropModeReplace, (unsigned char *)&checkwin, 1);
    XChangeProperty(dpy, checkwin, A_name, A_utf8, 8, PropModeReplace, (unsigned char *)"txdesk", 6);
    Atom sup[] = {A_clist, A_active, A_state, A_maxv, A_maxh, A_full, A_close, A_check};
    XChangeProperty(dpy, root, A_supported, XA_ATOM, 32, PropModeReplace, (unsigned char *)sup, 8);

#ifdef HAVE_XCURSOR
    Cursor cur = XcursorLibraryLoadCursor(dpy, "left_ptr");
    if (!cur) cur = XCreateFontCursor(dpy, XC_left_ptr);
#else
    Cursor cur = XCreateFontCursor(dpy, XC_left_ptr);
#endif
    XDefineCursor(dpy, root, cur);
    XSetWindowBackground(dpy, root, 0xc5d0d8); XClearWindow(dpy, root);

    defaults(); load_config(); load_bg();
    spawn("amixer -q sset Master 70% unmute; amixer -q sset Speaker unmute; amixer -q sset PCM 100% unmute");
    const char *lp = getenv("TX_LOGO"); logo = cairo_image_surface_create_from_png(lp ? lp : "/usr/share/tx-os/TX.png");
    read_status();

    XSetWindowAttributes at; at.override_redirect = True; at.background_pixel = 0xfdfdfd;
    at.event_mask = ExposureMask | ButtonPressMask;
    desk = XCreateWindow(dpy, root, 0, 0, SW, SH - PANEL_H, 0, CopyFromParent, InputOutput, CopyFromParent,
                         CWOverrideRedirect | CWBackPixel | CWEventMask, &at);
    at.background_pixel = 0x555555;
    panel = XCreateWindow(dpy, root, 0, SH - PANEL_H, SW, PANEL_H, 0, CopyFromParent, InputOutput, CopyFromParent,
                          CWOverrideRedirect | CWBackPixel | CWEventMask, &at);
    XMapWindow(dpy, desk); XMapWindow(dpy, panel); XLowerWindow(dpy, desk);
    grab_key(XK_F4); grab_key(XK_Tab);
    XSelectInput(dpy, root, SubstructureRedirectMask | SubstructureNotifyMask | KeyPressMask);

    Window r, p, *kids; unsigned int nk;
    if (XQueryTree(dpy, root, &r, &p, &kids, &nk)) {
        for (unsigned i = 0; i < nk; i++) {
            XWindowAttributes a;
            if (kids[i] != desk && kids[i] != panel && kids[i] != checkwin && XGetWindowAttributes(dpy, kids[i], &a) && !a.override_redirect && a.map_state == IsViewable)
                manage(kids[i], 1);
        }
        if (kids) XFree(kids);
    }
    draw_desk(); draw_panel();

    int xfd = ConnectionNumber(dpy);
    while (running) {
        XEvent e;
        while (XPending(dpy)) { XNextEvent(dpy, &e); handle(&e); }
        if (usr1) { usr1 = 0; toggle_menu(); }
        if (usr2) { usr2 = 0; load_bg(); bg_dirty = 1; draw_desk(); }
        XFlush(dpy);
        fd_set fds; FD_ZERO(&fds); FD_SET(xfd, &fds);
        struct timeval tv = {1, 0};
        if (select(xfd + 1, &fds, NULL, NULL, &tv) == 0) {
            int on = net_up, bp = bt_present, vs = vol_state, vp = vol_pct; read_status();
            time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); char clk[8]; strftime(clk, sizeof clk, "%H:%M", &tm);
            if (on != net_up || bp != bt_present || vs != vol_state || vp != vol_pct || strcmp(clk, last_clock)) draw_panel();
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
