/* resa_fx_button.h  --  round on-screen button that opens the FX panel.
 *
 * Included at the END of resa_fx_panel.h (apply_fx_button.py does that), so it can use the panel's helpers (pview, padd, pcolor, ...).
 * Everything here runs on the MAIN thread, except btn_request(), which cfg_load() may call from any thread (it only hands work to the main queue).
 *
 *   - 48 pt semi-transparent circle ("FX") on the key window, default: left edge, 40% down
 *   - drag it anywhere; the position (fractions of the screen) is saved to Documents/fx_button.ini
 *   - tap = open the panel; the circle hides while the panel is open and comes back when it closes
 *   - panel switch "Floating button visible" off = the circle turns fully invisible but stays where it was: tapping that spot still opens the panel
 *     (it cannot be dragged while invisible: switch it on again in the panel, or use fx_button_reset=1)
 *   - resa_ao.ini:  fx_button=1/0 (0 removes it completely)   fx_button_reset=1 (back to the default spot, visible; set it to 0 afterwards) */
#ifndef RESA_FX_BUTTON_H
#define RESA_FX_BUTTON_H

typedef struct { double x, y; } FPoint;                 /* CGPoint */
#define BTN_SIZE 48.0

static id          g_btn;                               /* the circle, nil = not made */
static id          g_btn_pan;                           /* its pan recognizer (the view owns it) */
static id          g_btn_lbl;
static double      g_btn_fx = 0.04, g_btn_fy = 0.40;    /* position as fractions of the free travel range */
static int         g_btn_inv;                           /* 1 = invisible (still tappable) */
static int         g_btn_loaded;
static atomic_int  g_btn_want = 1, g_btn_reset;

static double btn_clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

static void btn_path(char *out, size_t n) { snprintf(out, n, "%s/fx_button.ini", g_dir); }

static void btn_load(void) {
    g_btn_loaded = 1;
    char path[700];
    btn_path(path, sizeof path);
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    char line[96];
    double v;
    while (fgets(line, sizeof line, fp)) {
        if      (sscanf(line, "x=%lf", &v) == 1)      g_btn_fx = btn_clamp01(v);
        else if (sscanf(line, "y=%lf", &v) == 1)      g_btn_fy = btn_clamp01(v);
        else if (sscanf(line, "hidden=%lf", &v) == 1) g_btn_inv = v != 0.0;
    }
    fclose(fp);
}

static void btn_save(void) {
    char path[700], tmp[720];
    btn_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "x=%.4f\ny=%.4f\nhidden=%d\n", g_btn_fx, g_btn_fy, g_btn_inv);
    fclose(fp);
    rename(tmp, path);
}

static void btn_style(void) {
    if (!g_btn) return;
    id layer = MSG(id, id, SEL)(g_btn, pn("layer"));
    if (g_btn_inv) {
        pbg(g_btn, MSG(id, id, SEL)(pc("UIColor"), pn("clearColor")));      /* a clear view still takes touches (alpha would not) */
        MSG(void, id, SEL, double)(layer, pn("setBorderWidth:"), 0.0);
    } else {
        pbg(g_btn, pcolor(0.1, 0.55));
        MSG(void, id, SEL, double)(layer, pn("setBorderWidth:"), 2.0);
        MSG(void, id, SEL, id)(layer, pn("setBorderColor:"), MSG(id, id, SEL)(pcolor(1.0, 0.6), pn("CGColor")));
    }
    if (g_btn_lbl) MSG(void, id, SEL, BOOL)(g_btn_lbl, pn("setHidden:"), g_btn_inv != 0);
    if (g_btn_pan) MSG(void, id, SEL, BOOL)(g_btn_pan, pn("setEnabled:"), g_btn_inv == 0);
}

static void btn_place(void) {
    if (!g_btn) return;
    id sup = MSG(id, id, SEL)(g_btn, pn("superview"));
    if (!sup) return;
    const FRect wb = MSG(FRect, id, SEL)(sup, pn("bounds"));
    const FPoint c = { btn_clamp01(g_btn_fx) * (wb.w - BTN_SIZE) + BTN_SIZE / 2, btn_clamp01(g_btn_fy) * (wb.h - BTN_SIZE) + BTN_SIZE / 2 };
    MSG(void, id, SEL, FPoint)(g_btn, pn("setCenter:"), c);
}

static void btn_set_shown(int show) { if (g_btn) MSG(void, id, SEL, BOOL)(g_btn, pn("setHidden:"), show ? 0 : 1); }
static int  btn_is_invisible(void) { return g_btn_inv; }
static void btn_set_invisible(int inv) { g_btn_inv = inv != 0; btn_save(); btn_style(); }

static void h_btn_tap(id self, SEL cmd, id g) {
    (void)self; (void)cmd; (void)g;
    if (!g_panel) panel_build();
}

static void h_btn_pan(id self, SEL cmd, id g) {
    (void)self; (void)cmd;
    if (!g_btn) return;
    id sup = MSG(id, id, SEL)(g_btn, pn("superview"));
    if (!sup) return;
    const FRect wb = MSG(FRect, id, SEL)(sup, pn("bounds"));
    const FPoint t = MSG(FPoint, id, SEL, id)(g, pn("translationInView:"), sup);
    FPoint c = MSG(FPoint, id, SEL)(g_btn, pn("center"));
    const double lo = BTN_SIZE / 2;
    c.x += t.x; c.y += t.y;
    if (c.x < lo) c.x = lo;
    if (c.y < lo) c.y = lo;
    if (c.x > wb.w - lo) c.x = wb.w - lo;
    if (c.y > wb.h - lo) c.y = wb.h - lo;
    MSG(void, id, SEL, FPoint)(g_btn, pn("setCenter:"), c);
    MSG(void, id, SEL, FPoint, id)(g, pn("setTranslation:inView:"), (FPoint){ 0.0, 0.0 }, sup);
    if (MSG(long, id, SEL)(g, pn("state")) >= 3L) {                           /* ended / cancelled / failed: remember the spot */
        g_btn_fx = btn_clamp01((c.x - lo) / (wb.w - BTN_SIZE));
        g_btn_fy = btn_clamp01((c.y - lo) / (wb.h - BTN_SIZE));
        btn_save();
    }
}

static void btn_build(void) {
    if (g_btn) return;
    panel_make_target();
    id win = panel_window();
    if (!win || !g_panel_target || !pc("UIPanGestureRecognizer") || !pc("UITapGestureRecognizer")) return;
    if (!g_btn_loaded) btn_load();
    g_btn = pview("UIView", (FRect){ 0, 0, BTN_SIZE, BTN_SIZE });
    id layer = MSG(id, id, SEL)(g_btn, pn("layer"));
    MSG(void, id, SEL, double)(layer, pn("setCornerRadius:"), BTN_SIZE / 2);
    g_btn_lbl = plabel((FRect){ 0, 0, BTN_SIZE, BTN_SIZE }, "FX", 14.0, 1.0);
    MSG(void, id, SEL, long)(g_btn_lbl, pn("setTextAlignment:"), 1L);          /* centred */
    padd(g_btn, g_btn_lbl);
    id tap = MSG(id, id, SEL)(pc("UITapGestureRecognizer"), pn("alloc"));
    tap = MSG(id, id, SEL, id, SEL)(tap, pn("initWithTarget:action:"), g_panel_target, pn("btnTap:"));
    MSG(void, id, SEL, id)(g_btn, pn("addGestureRecognizer:"), tap);
    MSG(void, id, SEL)(tap, pn("release"));                                     /* the view keeps it */
    g_btn_pan = MSG(id, id, SEL)(pc("UIPanGestureRecognizer"), pn("alloc"));
    g_btn_pan = MSG(id, id, SEL, id, SEL)(g_btn_pan, pn("initWithTarget:action:"), g_panel_target, pn("btnPan:"));
    MSG(void, id, SEL, id)(g_btn, pn("addGestureRecognizer:"), g_btn_pan);
    padd(win, g_btn);
    btn_style();
    btn_place();
    if (g_panel) btn_set_shown(0);
    logf_("fx button: shown at %.3f/%.3f%s\n", g_btn_fx, g_btn_fy, g_btn_inv ? " (invisible, tap the spot)" : "");
}

static void btn_remove(void) {
    if (!g_btn) return;
    MSG(void, id, SEL)(g_btn, pn("removeFromSuperview"));
    MSG(void, id, SEL)(g_btn_pan, pn("release"));
    MSG(void, id, SEL)(g_btn, pn("release"));
    g_btn = g_btn_pan = g_btn_lbl = nil;
}

static void btn_tick(void *ctx);
static int g_btn_armed;                                                         /* main thread only: one heartbeat in flight */
static void btn_arm(void) {
    if (g_btn_armed) return;
    g_btn_armed = 1;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 1000000000ll), dispatch_get_main_queue(), NULL, btn_tick);
}

/* runs once a second while the button is wanted: the game makes its own window / view when you join a server, so follow the key window */
static void btn_run(void *ctx) {
    (void)ctx;
    if (atomic_exchange(&g_btn_reset, 0)) {
        g_btn_fx = 0.04; g_btn_fy = 0.40; g_btn_inv = 0;
        g_btn_loaded = 1;
        btn_save();
        btn_style();
        btn_place();
        logf_("fx button: reset to the default spot\n");
    }
    if (!atomic_load(&g_btn_want)) { btn_remove(); return; }
    if (!g_btn) btn_build();
    if (g_btn) {
        id win = panel_window();
        id sup = MSG(id, id, SEL)(g_btn, pn("superview"));
        if (win && sup != win) {
            padd(win, g_btn);
            btn_place();
            logf_("fx button: moved to the current window\n");
        }
        if (win) MSG(void, id, SEL, id)(win, pn("bringSubviewToFront:"), g_btn);
    }
    btn_arm();
}
static void btn_tick(void *ctx) { g_btn_armed = 0; btn_run(ctx); }

/* fx_button= / fx_button_reset= in resa_ao.ini (called from cfg_load, any thread) */
static void btn_request(int on, int reset) {
    atomic_store(&g_btn_want, on);
    if (reset) atomic_store(&g_btn_reset, 1);
    if (on) dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 2000000000ll), dispatch_get_main_queue(), NULL, btn_run);
    else    dispatch_async_f(dispatch_get_main_queue(), NULL, btn_run);
}
#endif /* RESA_FX_BUTTON_H */
