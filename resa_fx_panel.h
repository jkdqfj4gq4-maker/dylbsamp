/* resa_fx_panel.h  --  PHASE 2: native UIKit slider panel for the live uniforms of resa_fx_uniforms.h.
 *
 * #include it in resa_ao.c inside the "#ifndef RESA_TEST" ObjC block, right after touches_active() (it uses the MSG() macro defined there).
 * Pure C + the ObjC runtime: UIKit classes are looked up by name at run time, so the dylib still links against nothing but libSystem/libobjc.
 * Everything here runs on the MAIN thread (the touch hook and UIKit callbacks).  The panel only touches the registry under g_fu_mx.
 *
 * Open / close:  hold all five fingers for 3 s or more, then lift (the hook returns 3 from gest_feed).  The panel also has a Close button.
 * Controls:      float / int uniform -> one slider per component, bool -> switch.  Live while you drag; saved to fx_values.ini when you let go.
 *                "Reset" puts every value back to the .fx default. */

#include <dispatch/dispatch.h>

typedef struct { double x, y, w, h; } FRect;       /* CGRect on 64-bit iOS */
typedef struct { double w, h; } FSize;             /* CGSize */

#define PANEL_TAG_CLOSE 100000L
#define PANEL_TAG_RESET 100001L
#define PANEL_TAG_FX    200000L      /* + index into g_fxa_all: the on / off switch of one effect file */
#define PANEL_TAG_BTN   300000L      /* the "floating button visible" switch */
static void btn_set_shown(int show);                    /* resa_fx_button.h (included at the end of this file) */
static void btn_set_invisible(int inv);
static int  btn_is_invisible(void);
static void h_btn_tap(id self, SEL cmd, id g);
static void h_btn_pan(id self, SEL cmd, id g);

static id       g_panel;                            /* the container view, nil = closed */
static id       g_panel_target;                     /* instance of our ObjC target class (kept alive by this static) */
static id       g_vlabel[FXU_MAX * 4];              /* value labels, indexed entry*4+component */
static unsigned g_panel_gen;                        /* g_fu_gen the panel was built for */

static SEL  pn(const char *s)  { return sel_registerName(s); }
static id   pc(const char *s)  { return (id)objc_getClass(s); }
static id   nsstr(const char *s) { return MSG(id, id, SEL, const char *)(pc("NSString"), pn("stringWithUTF8String:"), s); }
static id   pview(const char *cls, FRect r) { id o = MSG(id, id, SEL)(pc(cls), pn("alloc")); return MSG(id, id, SEL, FRect)(o, pn("initWithFrame:"), r); }
static void padd(id parent, id child) { MSG(void, id, SEL, id)(parent, pn("addSubview:"), child); }
static id   pcolor(double w, double a) { return MSG(id, id, SEL, double, double)(pc("UIColor"), pn("colorWithWhite:alpha:"), w, a); }
static void pbg(id v, id c) { MSG(void, id, SEL, id)(v, pn("setBackgroundColor:"), c); }
static void ptag(id v, long t) { MSG(void, id, SEL, long)(v, pn("setTag:"), t); }

static id plabel(FRect r, const char *text, double size, double white) {
    id l = pview("UILabel", r);
    MSG(void, id, SEL, id)(l, pn("setText:"), nsstr(text));
    MSG(void, id, SEL, id)(l, pn("setTextColor:"), pcolor(white, 1.0));
    MSG(void, id, SEL, id)(l, pn("setFont:"), MSG(id, id, SEL, double)(pc("UIFont"), pn("systemFontOfSize:"), size));
    return l;
}
static void ptarget(id ctl, const char *sel, unsigned long events) {
    MSG(void, id, SEL, id, SEL, unsigned long)(ctl, pn("addTarget:action:forControlEvents:"), g_panel_target, pn(sel), events);
}
static id pbutton(FRect r, const char *title, long tag, const char *sel) {
    id b = MSG(id, id, SEL, long)(pc("UIButton"), pn("buttonWithType:"), 1L);          /* UIButtonTypeSystem */
    MSG(void, id, SEL, FRect)(b, pn("setFrame:"), r);
    MSG(void, id, SEL, id, unsigned long)(b, pn("setTitle:forState:"), nsstr(title), 0UL);
    ptag(b, tag);
    ptarget(b, sel, 64UL);                                                              /* UIControlEventTouchUpInside */
    return b;
}

static int pseg(const FxuEntry *e) { return e->uitype == 1 && e->nitems > 0 && e->nitems <= 4; }      /* few items: a segmented control, more: slider + name */

static void pvalue_text(const FxuEntry *e, int c, char *out, size_t n) {
    if (e->uitype == 1) snprintf(out, n, "%s", fxu_item(e, (int)lroundf(e->val[c])));
    else if (e->base == FXU_FLOAT) snprintf(out, n, "%.3f", (double)e->val[c]);
    else snprintf(out, n, "%d", (int)lroundf(e->val[c]));
}

static void panel_close(void) {
    if (!g_panel) return;
    MSG(void, id, SEL)(g_panel, pn("removeFromSuperview"));
    MSG(void, id, SEL)(g_panel, pn("release"));
    g_panel = nil;
    memset(g_vlabel, 0, sizeof g_vlabel);
    btn_set_shown(1);
}

static id panel_window(void) {
    id app = MSG(id, id, SEL)(pc("UIApplication"), pn("sharedApplication"));
    if (!app) return nil;
    id w = MSG(id, id, SEL)(app, pn("keyWindow"));
    if (w) return w;
    id arr = MSG(id, id, SEL)(app, pn("windows"));
    return arr && MSG(unsigned long, id, SEL)(arr, pn("count")) ? MSG(id, id, SEL, unsigned long)(arr, pn("objectAtIndex:"), 0UL) : nil;
}

static void panel_build(void);

/* after an effect was switched on / off the chain reloads within ~1 s: rebuild the panel then, so its sliders belong to the new chain */
static void panel_refresh_run(void *ctx) { (void)ctx; if (g_panel) panel_build(); }
static void panel_refresh_later(void) { dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 2200000000ll), dispatch_get_main_queue(), NULL, panel_refresh_run); }

/* ---- the ObjC target: UISlider / UISwitch / UIButton call these ---- */
static void h_changed(id self, SEL cmd, id sender) {         /* value changed (live) */
    (void)self; (void)cmd;
    const long tag = MSG(long, id, SEL)(sender, pn("tag"));
    if (tag == PANEL_TAG_BTN) { btn_set_invisible(!MSG(BOOL, id, SEL)(sender, pn("isOn"))); return; }
    if (tag >= PANEL_TAG_FX) {
        const int fi = (int)(tag - PANEL_TAG_FX);
        const BOOL on = MSG(BOOL, id, SEL)(sender, pn("isOn"));
        char nm[CUSTOM_NAME_MAX];
        nm[0] = 0;
        pthread_mutex_lock(&g_fu_mx);
        if (fi >= 0 && fi < g_fxa_n) snprintf(nm, sizeof nm, "%s", g_fxa_all[fi]);
        pthread_mutex_unlock(&g_fu_mx);
        if (nm[0]) { fxa_set_enabled(nm, on != 0); g_custom_next_us = 0; panel_refresh_later(); }
        return;
    }
    if (tag >= PANEL_TAG_CLOSE) return;
    const int e = (int)(tag / 8), c = (int)(tag % 8);
    int stale = 0;
    pthread_mutex_lock(&g_fu_mx);
    if (g_panel_gen != atomic_load(&g_fu_gen) || e < 0 || e >= g_fu_n || c >= g_fu[e].rows) stale = 1;
    else {
        FxuEntry *u = &g_fu[e];
        float v;
        if (u->base == FXU_BOOL) v = MSG(BOOL, id, SEL)(sender, pn("isOn")) ? 1.0f : 0.0f;
        else if (pseg(u)) v = (float)MSG(long, id, SEL)(sender, pn("selectedSegmentIndex"));
        else {
            v = MSG(float, id, SEL)(sender, pn("value"));
            if (u->base == FXU_INT) v = roundf(v);
        }
        u->val[c] = v;
        atomic_fetch_add(&g_fu_ver, 1);
        if (g_vlabel[e * 4 + c]) { char t[32]; pvalue_text(u, c, t, sizeof t); MSG(void, id, SEL, id)(g_vlabel[e * 4 + c], pn("setText:"), nsstr(t)); }
        if (u->base == FXU_BOOL || pseg(u)) fxu_ini_save_locked(u->mod);        /* a switch / segmented control has no "touch up": save at once */
    }
    pthread_mutex_unlock(&g_fu_mx);
    if (stale) panel_build();                                         /* the effect was reloaded since the panel was built */
}

static void h_commit(id self, SEL cmd, id sender) {          /* finger lifted from a slider: save */
    (void)self; (void)cmd;
    const long tag = MSG(long, id, SEL)(sender, pn("tag"));
    pthread_mutex_lock(&g_fu_mx);
    if (tag < PANEL_TAG_CLOSE && g_panel_gen == atomic_load(&g_fu_gen)) {
        const int e = (int)(tag / 8);
        if (e >= 0 && e < g_fu_n) fxu_ini_save_locked(g_fu[e].mod);
    }
    pthread_mutex_unlock(&g_fu_mx);
}

static void h_button(id self, SEL cmd, id sender) {
    (void)self; (void)cmd;
    const long tag = MSG(long, id, SEL)(sender, pn("tag"));
    if (tag == PANEL_TAG_CLOSE) { panel_close(); return; }
    if (tag == PANEL_TAG_RESET) {
        pthread_mutex_lock(&g_fu_mx);
        for (int e = 0; e < g_fu_n; e++) if (g_fu[e].ui) memcpy(g_fu[e].val, g_fu[e].def, sizeof g_fu[e].val);
        atomic_fetch_add(&g_fu_ver, 1);
        for (int m = 0; m < g_fum_n; m++) fxu_ini_save_locked(m);
        pthread_mutex_unlock(&g_fu_mx);
        panel_build();
    }
}

static void panel_make_target(void) {
    if (g_panel_target) return;
    Class c = objc_getClass("ResaFxTarget");
    if (!c) {
        c = objc_allocateClassPair(objc_getClass("NSObject"), "ResaFxTarget", 0);
        if (!c) return;
        class_addMethod(c, pn("changed:"), (IMP)h_changed, "v@:@");
        class_addMethod(c, pn("commit:"),  (IMP)h_commit,  "v@:@");
        class_addMethod(c, pn("button:"),  (IMP)h_button,  "v@:@");
        class_addMethod(c, pn("btnTap:"),  (IMP)h_btn_tap, "v@:@");
        class_addMethod(c, pn("btnPan:"),  (IMP)h_btn_pan, "v@:@");
        objc_registerClassPair(c);
    }
    g_panel_target = MSG(id, id, SEL)(MSG(id, id, SEL)((id)c, pn("alloc")), pn("init"));
}

static void panel_build(void) {
    panel_close();
    panel_make_target();
    id win = panel_window();
    if (!win || !g_panel_target || !pc("UISlider") || !pc("UIScrollView")) { logf_("panel: no window / UIKit classes yet\n"); return; }
    const FRect wb = MSG(FRect, id, SEL)(win, pn("bounds"));
    const double pw = wb.w * 0.48 < 460.0 ? wb.w * 0.48 : 460.0;
    const FRect fr = { wb.w - pw, 0.0, pw, wb.h };
    id root = pview("UIView", fr);
    pbg(root, pcolor(0.06, 0.88));
    padd(root, plabel((FRect){ 12, 10, pw - 150, 26 }, "FX settings", 17.0, 1.0));
    padd(root, pbutton((FRect){ pw - 140, 8, 64, 30 }, "Reset", PANEL_TAG_RESET, "button:"));
    padd(root, pbutton((FRect){ pw - 72, 8, 64, 30 }, "Close", PANEL_TAG_CLOSE, "button:"));
    id sv = pview("UIScrollView", (FRect){ 0, 44, pw, wb.h - 44 });
    padd(root, sv);

    pthread_mutex_lock(&g_fu_mx);
    g_panel_gen = atomic_load(&g_fu_gen);
    double y = 6.0;
    int shown = 0;
    padd(sv, plabel((FRect){ 12, y + 5, pw - 90, 22 }, "Floating button visible", 13.0, 1.0));
    {
        id bsw = MSG(id, id, SEL, FRect)(MSG(id, id, SEL)(pc("UISwitch"), pn("alloc")), pn("initWithFrame:"), (FRect){ pw - 63, y, 51, 31 });
        MSG(void, id, SEL, BOOL)(bsw, pn("setOn:"), btn_is_invisible() == 0);
        ptag(bsw, PANEL_TAG_BTN);
        ptarget(bsw, "changed:", 4096UL);
        padd(sv, bsw);
    }
    y += 44;
    if (g_fxa_n > 0) {                                                       /* one switch per .fx file found in Documents */
        padd(sv, plabel((FRect){ 12, y, pw - 24, 22 }, "Effects (alphabetical = run order)", 14.0, 0.7));
        y += 28;
        for (int i = 0; i < g_fxa_n; i++) {
            padd(sv, plabel((FRect){ 12, y + 5, pw - 90, 22 }, g_fxa_all[i], 13.0, 1.0));
            id sw = MSG(id, id, SEL, FRect)(MSG(id, id, SEL)(pc("UISwitch"), pn("alloc")), pn("initWithFrame:"), (FRect){ pw - 63, y, 51, 31 });
            MSG(void, id, SEL, BOOL)(sw, pn("setOn:"), g_fxa_on[i] != 0);
            ptag(sw, PANEL_TAG_FX + i);
            ptarget(sw, "changed:", 4096UL);
            padd(sv, sw);
            y += 38;
        }
        y += 8;
    }
    for (int m = 0; m < g_fum_n; m++) {
        int head = 0;
        for (int e = g_fum[m].first; e < g_fum[m].first + g_fum[m].n; e++) {
            const FxuEntry *u = &g_fu[e];
            if (!u->ui) continue;
            if (!head) { padd(sv, plabel((FRect){ 12, y, pw - 24, 22 }, g_fum[m].file, 14.0, 0.7)); y += 26; head = 1; }
            padd(sv, plabel((FRect){ 12, y, pw - 24, 20 }, u->label, 13.0, 1.0));
            y += 20;
            for (int c = 0; c < u->rows; c++) {
                char t[32];
                pvalue_text(u, c, t, sizeof t);
                if (u->base == FXU_BOOL) {
                    id sw = MSG(id, id, SEL, FRect)(MSG(id, id, SEL)(pc("UISwitch"), pn("alloc")), pn("initWithFrame:"), (FRect){ 12, y, 51, 31 });
                    MSG(void, id, SEL, BOOL)(sw, pn("setOn:"), u->val[c] != 0.0f);
                    ptag(sw, (long)e * 8 + c);
                    ptarget(sw, "changed:", 4096UL);                         /* UIControlEventValueChanged */
                    padd(sv, sw);
                    y += 36;
                    continue;
                }
                if (pseg(u)) {
                    id arr = MSG(id, id, SEL)(pc("NSMutableArray"), pn("array"));
                    for (int k = 0; k < u->nitems; k++) MSG(void, id, SEL, id)(arr, pn("addObject:"), nsstr(fxu_item(u, k)));
                    id sg = MSG(id, id, SEL, id)(MSG(id, id, SEL)(pc("UISegmentedControl"), pn("alloc")), pn("initWithItems:"), arr);
                    MSG(void, id, SEL, FRect)(sg, pn("setFrame:"), (FRect){ 12, y, pw - 24, 30 });
                    MSG(void, id, SEL, long)(sg, pn("setSelectedSegmentIndex:"), (long)lroundf(u->val[c]));
                    ptag(sg, (long)e * 8 + c);
                    ptarget(sg, "changed:", 4096UL);
                    padd(sv, sg);
                    y += 36;
                    continue;
                }
                id sl = pview("UISlider", (FRect){ 12, y, pw - 100, 28 });
                MSG(void, id, SEL, float)(sl, pn("setMinimumValue:"), u->lo);
                MSG(void, id, SEL, float)(sl, pn("setMaximumValue:"), u->hi);
                MSG(void, id, SEL, float)(sl, pn("setValue:"), u->val[c]);
                ptag(sl, (long)e * 8 + c);
                ptarget(sl, "changed:", 4096UL);
                ptarget(sl, "commit:", 64UL | 128UL);                        /* touch up inside / outside */
                padd(sv, sl);
                id vl = plabel((FRect){ pw - 80, y + 3, 68, 22 }, t, 12.0, 0.8);
                g_vlabel[e * 4 + c] = vl;
                padd(sv, vl);
                y += 32;
            }
            y += 6;
            shown++;
        }
    }
    pthread_mutex_unlock(&g_fu_mx);
    if (!shown) padd(sv, plabel((FRect){ 12, 10, pw - 24, 60 }, "No ReShade .fx effect is loaded, or it has no tweakable uniforms.", 13.0, 0.8));
    MSG(void, id, SEL, FSize)(sv, pn("setContentSize:"), (FSize){ pw, y + 30 });
    padd(win, root);
    g_panel = root;                                                          /* the alloc'd reference is ours; panel_close() releases it */
    logf_("panel: opened with %d uniform group(s)\n", shown);
    btn_set_shown(0);
}

static void panel_toggle(void) {
    if (g_panel) panel_close();
    else panel_build();
}

/* open_panel=1 / 0 in resa_ao.ini (called from cfg_load, any thread): UIKit work is handed to the main queue.
 * Opening waits 1.5 s so a panel requested from an ini that is already set at game start finds its window. */
static atomic_int g_panel_want;
static void panel_run(void *ctx) {
    (void)ctx;
    if (atomic_load(&g_panel_want)) { if (!g_panel) panel_build(); }
    else panel_close();
}
static void panel_request(int open) {
    atomic_store(&g_panel_want, open);
    if (open) dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 1500000000ll), dispatch_get_main_queue(), NULL, panel_run);
    else      dispatch_async_f(dispatch_get_main_queue(), NULL, panel_run);
}

#include "resa_fx_button.h"   /* the round on-screen button */
