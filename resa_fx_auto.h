/* resa_fx_auto.h  --  auto-detect: every *.fx in Documents joins the chain, no ini editing.
 *
 * #include it right before load_custom_shader() (apply_auto_fx.py does that).  Needs resa_fx_uniforms.h (g_fu_mx) and CUSTOM_* / g_dir.
 *
 *   - files run in alphabetical order (prefix them 01_, 02_ ... to choose the order)
 *   - Documents/fx_off.txt lists the effects that are switched off, one file name per line (the panel's switches edit it; you can too)
 *   - names still listed in custom_shader= keep working; a listed name that does not exist is skipped, not an error (auto_fx=1 only)
 *   - dropping a new .fx into Documents, deleting one, or flipping a switch reloads the chain within about a second */
#ifndef RESA_FX_AUTO_H
#define RESA_FX_AUTO_H
#include <dirent.h>
#include <strings.h>

#define FXA_MAX 32
static char g_fxa_all[FXA_MAX][CUSTOM_NAME_MAX];   /* every .fx found in Documents (for the panel) */
static int  g_fxa_on[FXA_MAX];                     /* 1 = in the chain */
static int  g_fxa_n;

static void fxa_off_path(char *out, size_t n, const char *suffix) { snprintf(out, n, "%s/fx_off.txt%s", g_dir, suffix); }

static int fxa_is_fx(const char *n) {
    const size_t l = strlen(n);
    return l > 3 && n[l - 3] == '.' && (n[l - 2] | 32) == 'f' && (n[l - 1] | 32) == 'x';
}

static int fxa_read_off(char off[][CUSTOM_NAME_MAX], int max) {
    char path[700];
    fxa_off_path(path, sizeof path, "");
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    int n = 0;
    char line[CUSTOM_NAME_MAX + 8];
    while (n < max && fgets(line, sizeof line, fp)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t')) line[--l] = 0;
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#' || *s == ';' || strlen(s) >= CUSTOM_NAME_MAX) continue;
        snprintf(off[n++], CUSTOM_NAME_MAX, "%s", s);
    }
    fclose(fp);
    return n;
}

static int fxa_in(char list[][CUSTOM_NAME_MAX], int n, const char *name) {
    for (int i = 0; i < n; i++) if (!strcasecmp(list[i], name)) return 1;
    return 0;
}

static int fxa_cmp(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

/* names[0..nf) = what custom_shader= listed.  Keeps the ones that exist, appends every enabled .fx of Documents, returns the new count (= *total). */
static int fxa_collect(char names[][CUSTOM_NAME_MAX], int nf, int *total) {
    char off[FXA_MAX][CUSTOM_NAME_MAX];
    const int noff = fxa_read_off(off, FXA_MAX);
    int k = 0;
    for (int i = 0; i < nf; i++) {                                  /* explicit names: a missing one is skipped */
        char path[CUSTOM_PATH_MAX];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", g_dir, names[i]);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (k != i) memcpy(names[k], names[i], CUSTOM_NAME_MAX);
        k++;
    }
    const int explicit_n = k;
    char found[FXA_MAX][CUSTOM_NAME_MAX];
    int nfound = 0;
    DIR *d = opendir(g_dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && nfound < FXA_MAX) {
            const char *n = de->d_name;
            char path[CUSTOM_PATH_MAX];
            struct stat st;
            if (n[0] == '.' || !fxa_is_fx(n) || strlen(n) >= CUSTOM_NAME_MAX || strchr(n, ',')) continue;
            snprintf(path, sizeof path, "%s/%s", g_dir, n);
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            snprintf(found[nfound++], CUSTOM_NAME_MAX, "%s", n);
        }
        closedir(d);
    }
    qsort(found, (size_t)nfound, CUSTOM_NAME_MAX, fxa_cmp);

    pthread_mutex_lock(&g_fu_mx);
    g_fxa_n = 0;
    static int warned;
    for (int i = 0; i < nfound; i++) {
        const int listed = fxa_in(names, explicit_n, found[i]);
        int on = listed || !fxa_in(off, noff, found[i]);
        if (on && !listed) {
            if (k < CUSTOM_MAX_FILES) { snprintf(names[k++], CUSTOM_NAME_MAX, "%s", found[i]); }
            else { on = 0; if (warned != nfound + 1) { warned = nfound + 1; logf_("auto fx: at most %d files fit in the chain, '%s' and later ones are left out (switch some off)\n", CUSTOM_MAX_FILES, found[i]); } }
        }
        memcpy(g_fxa_all[g_fxa_n], found[i], CUSTOM_NAME_MAX);
        g_fxa_on[g_fxa_n++] = on;
    }
    pthread_mutex_unlock(&g_fu_mx);
    *total = k;
    return k;
}

/* panel switch: add / remove the name in fx_off.txt */
__attribute__((unused)) static void fxa_set_enabled(const char *name, int on) {
    pthread_mutex_lock(&g_fu_mx);
    char off[FXA_MAX][CUSTOM_NAME_MAX];
    int n = fxa_read_off(off, FXA_MAX - 1), j = 0;
    for (int i = 0; i < n; i++) if (strcasecmp(off[i], name) != 0) { if (j != i) memcpy(off[j], off[i], CUSTOM_NAME_MAX); j++; }
    n = j;
    if (!on) snprintf(off[n++], CUSTOM_NAME_MAX, "%s", name);
    char path[700], tmp[720];
    fxa_off_path(path, sizeof path, "");
    fxa_off_path(tmp, sizeof tmp, ".tmp");
    FILE *fp = fopen(tmp, "w");
    if (fp) {
        for (int i = 0; i < n; i++) fprintf(fp, "%s\n", off[i]);
        fclose(fp);
        rename(tmp, path);
    }
    pthread_mutex_unlock(&g_fu_mx);
}
#endif
