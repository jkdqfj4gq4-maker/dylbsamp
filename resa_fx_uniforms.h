/* resa_fx_uniforms.h  --  PHASE 1: live ReShade-FX uniform registry.
 *
 * #include it in resa_ao.c right after fx_uniform_settable() (before fx_apply_uniforms()).
 * Needs: gl, logf_, g_dir, CUSTOM_MAX_PASSES, CUSTOM_MAX_FILES, CUSTOM_NAME_MAX, FxModule / FxUniformDesc (resa_fx_api.h), FXU_FLOAT/INT/BOOL.
 *
 * What it does
 *   - every settable .fx uniform (not arrays, not mat4, not uint ...) gets one entry in g_fu[] with: default, live value, slider range
 *   - the live value is uploaded to every pass that uses the uniform, whenever g_fu_ver changes (panel / ini edit)
 *   - changed values are saved to Documents/fx_values.ini, section [file.fx#hash], and re-applied after every (re)load
 *   - host-supplied uniforms (every FxUniformDesc.source: timer, frametime, framecount, date, pingpong, random, bufready_depth, zero) are refreshed every frame
 *
 * Threads: the render thread loads / clears the registry (under g_fu_mx) and uploads; the UI (main thread) edits values under g_fu_mx.
 * Values are plain 32-bit floats, so the render thread reads them without the lock (a torn read cannot happen on arm64). */
#ifndef RESA_FX_UNIFORMS_H
#define RESA_FX_UNIFORMS_H

#define FXU_MAX   128
#define FXU_NAME  96
#include <time.h>
#define FXU_MODS  CUSTOM_MAX_FILES

typedef struct {
    char  name[FXU_NAME];      /* GLSL name (FxUniformDesc.glname): the key in the ini */
    char  label[FXU_NAME];     /* what the panel shows */
    int   base;                /* FXU_FLOAT / FXU_INT / FXU_BOOL */
    int   rows;                /* components 1..4 (int / bool: 1..2) */
    int   builtin;             /* 1 = host-supplied (source != FXS_NONE): refreshed every frame, not shown in the panel */
    int   ui;                  /* 1 = shown in the panel */
    int   mod;                 /* index into g_fum */
    int   source;              /* FxSource of the uniform (FXS_NONE = ordinary setting) */
    int   uitype;              /* 0 slider, 1 combo / radio (int, items[] holds the names) */
    int   nitems;
    float lo, hi;              /* slider range */
    float smin, smax, sstep;   /* pingpong / random annotations */
    char  items[512];          /* combo entries, each ended by '\0', list ended by an empty entry (copy of FxUniformDesc.items) */
    float val[4], def[4];
} FxuEntry;

typedef struct {
    char file[CUSTOM_NAME_MAX];
    char key[CUSTOM_NAME_MAX + 16];     /* "fg.fx#1a2b3c4d": file name + hash of its uniform list, so another effect saved under the same name does not inherit the values */
    int  first, n;                      /* its entries are g_fu[first .. first+n-1] */
} FxuMod;

static FxuEntry g_fu[FXU_MAX];
static int      g_fu_n;
static FxuMod   g_fum[FXU_MODS];
static int      g_fum_n;
static GLint    g_fu_loc[CUSTOM_MAX_PASSES][FXU_MAX];   /* uniform location of entry e in the program of chain slot s (-1 = unused there) */
static int      g_fu_pas[CUSTOM_MAX_PASSES];            /* chain slot -> module index + 1 (0 = not an FX pass) */
static unsigned g_fu_pver[CUSTOM_MAX_PASSES];           /* g_fu_ver this slot's program last got */
static atomic_uint g_fu_ver = 1;                        /* bumped on every value change */
static atomic_uint g_fu_gen = 1;                        /* bumped when the entry list itself changes (load / reload): the panel rebuilds then */
static pthread_mutex_t g_fu_mx = PTHREAD_MUTEX_INITIALIZER;

/* ---- what the registry can handle + slider metadata (all from FxUniformDesc: ui_label, ui_min/ui_max, ui_type, items, source) ---- */
static int fxu_supported(const FxUniformDesc *u) {
    if (!u->glname[0] || u->array_len > 0) return 0;
    if (u->source != FXS_NONE) {                         /* host-supplied: needs no .fx default, any plain scalar / vector type */
        if (u->cols != 1 || u->rows < 1 || u->rows > 4) return 0;
        if (u->base == FXU_FLOAT) return 1;
        if (u->base == FXU_UINT) return u->rows == 1;    /* glUniform1ui only */
        return u->rows <= 2;
    }
    if (u->base == FXU_FLOAT && u->cols == 4 && u->rows == 4) return 0;     /* mat4: keeps its default, no slider */
    return fx_uniform_settable(u);
}

static int fxu_count_items(const char *items) {          /* "A\0B\0C\0\0" -> 3 */
    int n = 0;
    const char *p = items;
    while (n < 64 && p < items + 512 && *p) { n++; p += strlen(p) + 1; }
    return n;
}
__attribute__((unused)) static const char *fxu_item(const FxuEntry *e, int idx) {
    const char *p = e->items;
    for (int i = 0; i < e->nitems && p < e->items + 512 && *p; i++, p += strlen(p) + 1)
        if (i == idx) return p;
    return "?";
}

static void fxu_meta(const FxUniformDesc *u, FxuEntry *e) {
    snprintf(e->label, sizeof e->label, "%.95s", u->label[0] ? u->label : u->glname);
    if (e->base == FXU_BOOL) { e->lo = 0.0f; e->hi = 1.0f; return; }
    if (e->base == FXU_INT && (!strcmp(u->ui_type, "combo") || !strcmp(u->ui_type, "radio")) && fxu_count_items(u->items) > 0) {
        memcpy(e->items, u->items, sizeof e->items);
        e->items[sizeof e->items - 1] = 0;
        e->nitems = fxu_count_items(e->items);
        e->uitype = 1;
        e->lo = 0.0f;
        e->hi = (float)(e->nitems - 1);
        return;
    }
    float m = 0.0f;
    int neg = 0;
    for (int c = 0; c < e->rows; c++) { if (fabsf(e->def[c]) > m) m = fabsf(e->def[c]); if (e->def[c] < 0.0f) neg = 1; }
    float hi, lo;
    if (e->base == FXU_INT) hi = m * 4.0f > 10.0f ? m * 4.0f : 10.0f;
    else                    hi = m * 4.0f > 1.0f ? m * 4.0f : 1.0f;
    if (!strcmp(u->ui_type, "color")) hi = 1.0f;
    lo = neg ? -hi : 0.0f;
    if (u->has_min) lo = u->ui_min;
    if (u->has_max) hi = u->ui_max;
    if (hi <= lo) hi = lo + 1.0f;
    e->lo = lo;
    e->hi = hi;
}

/* ---- Documents/fx_values.ini ---- */
static void fxu_ini_path(char *out, size_t n, const char *suffix) { snprintf(out, n, "%s/fx_values.ini%s", g_dir, suffix); }

static char *fxu_read_all(const char *path, size_t *len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    char *b = (char *)malloc(256 * 1024 + 1);
    if (!b) { fclose(fp); return NULL; }
    size_t n = fread(b, 1, 256 * 1024, fp);
    fclose(fp);
    b[n] = 0;
    *len = n;
    return b;
}

/* is the line starting at p (a '[' line) the header of section `key`? */
static int fxu_is_header(const char *p, const char *key) {
    const size_t kl = strlen(key);
    return p[0] == '[' && !strncmp(p + 1, key, kl) && p[1 + kl] == ']';
}

static void fxu_ini_load(int mi) {                       /* caller holds g_fu_mx */
    char path[700];
    size_t len = 0;
    fxu_ini_path(path, sizeof path, "");
    char *buf = fxu_read_all(path, &len);
    if (!buf) return;
    const FxuMod *m = &g_fum[mi];
    int in = 0, applied = 0;
    for (char *p = buf; *p; ) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        size_t sl = strlen(s);
        while (sl && (s[sl - 1] == '\r' || s[sl - 1] == ' ')) s[--sl] = 0;
        if (*s == '[') in = fxu_is_header(s, m->key);
        else if (in && *s && *s != ';' && *s != '#') {
            char *eq = strchr(s, '=');
            if (eq) {
                *eq = 0;
                for (int e = m->first; e < m->first + m->n; e++) {
                    FxuEntry *u = &g_fu[e];
                    if (!u->ui || strcmp(u->name, s) != 0) continue;
                    char *q = eq + 1;
                    for (int c = 0; c < u->rows && c < 4; c++) {
                        char *end = q;
                        float v = strtof(q, &end);
                        if (end == q) break;
                        q = end;
                        if (u->base == FXU_INT) v = roundf(v);
                        if (u->base == FXU_BOOL) v = v != 0.0f;
                        u->val[c] = v;
                        if (v < u->lo) u->lo = v;
                        if (v > u->hi) u->hi = v;
                    }
                    applied++;
                    break;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);
    if (applied) logf_("fx uniforms: %d saved value(s) for '%s' applied from fx_values.ini\n", applied, m->file);
}

static void fxu_ini_save_locked(int mi) {                /* caller holds g_fu_mx; rewrites the file without this module's old section, then appends the new one */
    if (mi < 0 || mi >= g_fum_n) return;
    char path[700], tmp[720];
    size_t len = 0;
    fxu_ini_path(path, sizeof path, "");
    fxu_ini_path(tmp, sizeof tmp, ".tmp");
    char *old = fxu_read_all(path, &len);
    FILE *fp = fopen(tmp, "w");
    if (!fp) { free(old); return; }
    const FxuMod *m = &g_fum[mi];
    if (old) {
        int skip = 0;
        for (char *p = old; *p; ) {
            char *nl = strchr(p, '\n');
            if (p[0] == '[') skip = fxu_is_header(p, m->key);
            if (!skip) {
                if (nl) fwrite(p, 1, (size_t)(nl - p) + 1, fp);
                else { fputs(p, fp); fputc('\n', fp); }
            }
            if (!nl) break;
            p = nl + 1;
        }
        free(old);
    }
    int any = 0;
    for (int e = m->first; e < m->first + m->n; e++) {
        const FxuEntry *u = &g_fu[e];
        if (!u->ui || !memcmp(u->val, u->def, sizeof(float) * (size_t)u->rows)) continue;
        if (!any) { fprintf(fp, "[%s]\n", m->key); any = 1; }
        fprintf(fp, "%s=", u->name);
        for (int c = 0; c < u->rows; c++) fprintf(fp, "%s%.7g", c ? " " : "", (double)u->val[c]);
        fputc('\n', fp);
    }
    fclose(fp);
    rename(tmp, path);
}

__attribute__((unused)) static void fxu_save(int mi) {                           /* for the UI thread */
    pthread_mutex_lock(&g_fu_mx);
    fxu_ini_save_locked(mi);
    pthread_mutex_unlock(&g_fu_mx);
}

/* ---- registration (render thread, while a chain is loading) ---- */
static int fxu_add_module(const FxModule *mod, const char *file) {
    pthread_mutex_lock(&g_fu_mx);
    if (g_fum_n >= FXU_MODS) { pthread_mutex_unlock(&g_fu_mx); return -1; }
    const int mi = g_fum_n++;
    FxuMod *m = &g_fum[mi];
    snprintf(m->file, sizeof m->file, "%s", file);
    m->first = g_fu_n;
    m->n = 0;
    unsigned h = 2166136261u;
    int nb = 0;
    for (int i = 0; mod->uni && i < mod->nuni; i++) {
        const FxUniformDesc *u = &mod->uni[i];
        if (!fxu_supported(u)) continue;
        if (g_fu_n >= FXU_MAX) { logf_("fx uniforms: more than %d uniforms, the rest keep their defaults\n", FXU_MAX); break; }
        FxuEntry *e = &g_fu[g_fu_n];
        memset(e, 0, sizeof *e);
        snprintf(e->name, sizeof e->name, "%s", u->glname);
        e->base = u->base;
        e->rows = u->rows > 4 ? 4 : u->rows;
        e->mod = mi;
        GLfloat f[16];
        GLint   v[2];
        memcpy(f, u->init, sizeof f);
        memcpy(v, u->init, sizeof v);
        for (int c = 0; c < e->rows; c++) e->def[c] = u->base == FXU_FLOAT ? f[c] : (u->base == FXU_BOOL ? (float)(v[c] != 0) : (float)v[c]);
        e->source = u->source;
        e->smin = u->src_min; e->smax = u->src_max; e->sstep = u->src_step;
        e->builtin = u->source != FXS_NONE;
        e->ui = !e->builtin;
        fxu_meta(u, e);
        memcpy(e->val, e->def, sizeof e->val);
        for (const char *c = e->name; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
        h = (h ^ (unsigned)e->base) * 16777619u;
        h = (h ^ (unsigned)e->rows) * 16777619u;
        if (e->builtin) { nb++; logf_("fx uniforms: '%s' is host-supplied (source %d), refreshed every frame\n", e->name, e->source); }
        g_fu_n++;
        m->n++;
    }
    snprintf(m->key, sizeof m->key, "%s#%08x", file, h);
    fxu_ini_load(mi);
    atomic_fetch_add(&g_fu_gen, 1);
    atomic_fetch_add(&g_fu_ver, 1);
    logf_("fx uniforms: '%s': %d uniform(s) registered (%d host-supplied), key [%s]\n", file, m->n, nb, m->key);
    pthread_mutex_unlock(&g_fu_mx);
    return mi;
}

static void fxu_upload(GLint loc, const FxuEntry *e) {
    if (loc < 0) return;
    if (e->base == FXU_FLOAT) {
        if      (e->rows == 1) gl.Uniform1fv(loc, 1, e->val);
        else if (e->rows == 2) gl.Uniform2fv(loc, 1, e->val);
        else if (e->rows == 3) gl.Uniform3fv(loc, 1, e->val);
        else                   gl.Uniform4fv(loc, 1, e->val);
    } else if (e->base == FXU_UINT) {
        gl.Uniform1ui(loc, (GLuint)lroundf(e->val[0] < 0.0f ? 0.0f : e->val[0]));
    } else {
        GLint v0 = (GLint)lroundf(e->val[0]), v1 = (GLint)lroundf(e->val[1]);
        if (e->base == FXU_BOOL) { v0 = e->val[0] != 0.0f; v1 = e->val[1] != 0.0f; }
        if (e->rows == 1) gl.Uniform1i(loc, v0);
        else              gl.Uniform2i(loc, v0, v1);
    }
}

/* right after a pass's program was linked (and fx_apply_uniforms gave it the .fx defaults): look up its locations, upload the CURRENT values */
static void fxu_wire_pass(int slot, GLuint pr, int mi, const FxModule *mod) {
    (void)mod;
    if (mi < 0 || slot < 0 || slot >= CUSTOM_MAX_PASSES) return;
    const FxuMod *m = &g_fum[mi];
    int used = 0;
    gl.UseProgram(pr);
    for (int e = 0; e < FXU_MAX; e++) g_fu_loc[slot][e] = -1;
    for (int e = m->first; e < m->first + m->n; e++) {
        const GLint loc = gl.GetUniformLocation(pr, g_fu[e].name);
        g_fu_loc[slot][e] = loc;
        if (loc >= 0) { fxu_upload(loc, &g_fu[e]); used++; }
    }
    g_fu_pas[slot] = used ? mi + 1 : 0;
    g_fu_pver[slot] = atomic_load(&g_fu_ver);
}

/* once per frame, before the chain runs: refresh every host-supplied uniform (FxUniformDesc.source) */
static void fxu_tick(float t_now) {
    static float last = -1.0f;
    static unsigned rng = 2463534242u, frame;
    const float ft = last < 0.0f ? 16.7f : (t_now - last) * 1000.0f;
    last = t_now;
    frame++;
    for (int i = 0; i < g_fu_n; i++) {
        FxuEntry *u = &g_fu[i];
        if (!u->builtin) continue;
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        switch (u->source) {
            case FXS_TIMER:      u->val[0] = t_now * 1000.0f; break;                 /* ms since start */
            case FXS_FRAMETIME:  u->val[0] = ft; break;                              /* ms */
            case FXS_FRAMECOUNT: u->val[0] = (float)(frame & 0xFFFFFFu); break;
            case FXS_BUFREADY_DEPTH: u->val[0] = 1.0f; break;                        /* we always have the depth copy */
            case FXS_DATE: {
                time_t tt = time(NULL);
                struct tm tmv;
                localtime_r(&tt, &tmv);
                u->val[0] = (float)(tmv.tm_year + 1900); u->val[1] = (float)(tmv.tm_mon + 1); u->val[2] = (float)tmv.tm_mday;
                u->val[3] = (float)(tmv.tm_hour * 3600 + tmv.tm_min * 60 + tmv.tm_sec);
                break;
            }
            case FXS_PINGPONG: {                                                     /* val[0] = value in min..max, val[1] = direction; sstep = units per second (smoothing is not modelled) */
                float lo = u->smin, hi = u->smax;
                if (hi <= lo) { lo = 0.0f; hi = 1.0f; }
                float dir = u->val[1] < 0.0f ? -1.0f : 1.0f;
                float v = u->val[0] + dir * (u->sstep > 0.0f ? u->sstep : 1.0f) * ft * 0.001f;
                if (v > hi) { v = hi; dir = -1.0f; }
                if (v < lo) { v = lo; dir = 1.0f; }
                u->val[0] = v; u->val[1] = dir;
                break;
            }
            case FXS_RANDOM: {
                const float lo = u->smin, hi = u->smax;
                if (u->base == FXU_FLOAT) u->val[0] = (hi > lo ? lo : 0.0f) + (float)(rng & 0xFFFFFFu) / 16777216.0f * (hi > lo ? hi - lo : 1.0f);
                else if (hi > lo) u->val[0] = (float)((int)lo + (int)((rng >> 8) % (unsigned)((int)hi - (int)lo + 1)));
                else u->val[0] = (float)((rng >> 8) & 0x7FFFu);
                break;
            }
            default: u->val[0] = 0.0f; break;                                        /* FXS_ZERO: key, mouse, overlay ... */
        }
    }
}

/* in the chain loop, right after glUseProgram(cp->prog): upload what changed (and the host values, every frame) */
static void fxu_apply_pass(int slot) {
    if (slot < 0 || slot >= CUSTOM_MAX_PASSES || !g_fu_pas[slot]) return;
    const FxuMod *m = &g_fum[g_fu_pas[slot] - 1];
    const unsigned ver = atomic_load(&g_fu_ver);
    const int all = g_fu_pver[slot] != ver;
    for (int e = m->first; e < m->first + m->n; e++) {
        const GLint loc = g_fu_loc[slot][e];
        if (loc >= 0 && (all || g_fu[e].builtin)) fxu_upload(loc, &g_fu[e]);
    }
    g_fu_pver[slot] = ver;
}

/* the chain was dropped / the context changed: forget everything (no GL objects here, nothing to delete) */
static void fxu_clear(void) {
    pthread_mutex_lock(&g_fu_mx);
    memset(g_fu, 0, sizeof g_fu);
    memset(g_fum, 0, sizeof g_fum);
    memset(g_fu_pas, 0, sizeof g_fu_pas);
    memset(g_fu_pver, 0, sizeof g_fu_pver);
    g_fu_n = g_fum_n = 0;
    atomic_fetch_add(&g_fu_gen, 1);
    atomic_fetch_add(&g_fu_ver, 1);
    pthread_mutex_unlock(&g_fu_mx);
}
static void fxu_forget(void) { fxu_clear(); }

#endif /* RESA_FX_UNIFORMS_H */
