/* resa_hud_probe.h  --  v1.8 HUD draw probe + HUD hider (post-scene AND scene-FBO).
 *
 * Include it in resa_ao.c, PART D, right after maybe_summary() and BEFORE hk_glInvalidateFramebuffer.
 * It needs: gl (GLF), g_gl_ready, gl_load(), g_cfg.hud_probe / hud_hide / hud_hide_tex[] / hud_hide_tex_n, logf_(), since_s(), now_us(), g_t0,
 *           orig_of(), hook_first(), F_glDraw* (FN_LIST).
 *
 * THE FRAME, AS THE v1.6 LOG SHOWED IT (this replaces the v1.6 model: the 3-attribute invalidate is at the END of the full-res pass, not the start)
 *     scene draws into the scene FBO (47)
 *     glInvalidateFramebuffer(2: DEPTH,STENCIL) on the scene FBO       <- "post-scene phase" starts here (this is where AO runs)
 *     draw #0   up-scale of the scene texture into the full-res FBO (2 or 3, alternating)      (prog 162, 4-vertex fan, tex 264 in the log)
 *     draw #1.. the UI: every HUD / text / touch-control batch of the frame (prog 39, a handful of draws)
 *     glInvalidateFramebuffer(3: COLOR0,DEPTH,STENCIL) on the OTHER full-res FBO   <- the post-scene phase ends here, back to scene draws
 *
 * PROBE (ini hud_probe=N, 0 = off): N frames per burst, first burst 12 s after launch, then every 20 s, at most 10 bursts.  Every post-scene draw is
 *   logged with draw FBO, program, textures on units 0..3, viewport, blend + blend func, scissor, depth, cull, mode, index count.  Draws with
 *   identical state are merged into one line.  Index numbers (#a..b) count from 0 = the up-scale.
 *
 * HIDER (ini, live, off by default; it SKIPS draw calls, which is the only thing in this file that changes the picture):
 *   hud_hide=1             skip every post-scene draw except #0 (the up-scale): the whole UI of the engine disappears
 *   hud_hide_tex=9, 924    skip only the draws whose texture on unit 0 is one of these ids (up to 8; the ids are in the probe lines)
 *   Draw #0 is never skipped, and nothing is skipped unless the draw FBO is NOT the scene FBO, so a phase that failed to end can never blank the world.
 *
 * v1.8: THE HUD IS INSIDE THE SCENE.  hud_hide=1 hid all 19 post-scene draws and the HUD stayed, so it is drawn into the scene FBO before the seam.
 *   SCENE TAIL (part of hud_probe): in every frame after a captured one, the last HP_RING draws into the scene FBO before the seam are logged
 *     ("hud-probe scene sN ..."), identical neighbours merged.  The HUD is normally the very last thing drawn, so look at the tail.
 *   SCENE HIDER (ini, live): hud_scene_tex=ids / hud_scene_prog=ids skip draws INTO the scene FBO by unit-0 texture / program;
 *     hud_scene_nodepth=1 skips every scene draw with the depth test off.  Only draws whose FBO is the scene FBO are ever skipped.
 *
 * SAFETY: render thread only (the thread of the first scene invalidate), the probe only reads GL state and puts back the active texture unit it moves,
 *         hard line cap, switches itself off if the GL functions cannot be resolved.
 */
#ifndef RESA_HUD_PROBE_H
#define RESA_HUD_PROBE_H

#define HP_MAX_BURSTS 10
#define HP_LINE_CAP   1000
#define HP_RING       40

typedef struct {                       /* only ints: memcmp-able, no padding */
    int      fbo, prog, tex[4], vp[4];
    int      blend, bsrc, bdst, scissor, depth, cull;
    int      skipped;                  /* 1 = the hider dropped this draw */
    unsigned mode, kind;               /* kind: 0 = arrays, 1 = elements (instanced included) */
} HpSig;

static struct {
    int      phase;                    /* 0 = scene / idle, 1 = post-scene (up-scale + UI) */
    int      capturing, frames_left, scene_fbo, dead, th_set;
    unsigned bursts, lines, frame_no, n[2], hidden, hidden_total;
    uint64_t next_burst_us;
    pthread_t th;
    HpSig    last;
    int      sc_active;                /* the scene phase now running records its tail */
    struct { HpSig s; unsigned idx; unsigned long long count; } ring[HP_RING];
    unsigned ring_n, sc_no, scene_hidden_total;
    int      have_last;
    unsigned run, run_first;
    unsigned long long run_verts;
} g_hp;

#define HP_LOG(...) do { if (g_hp.lines < HP_LINE_CAP) { g_hp.lines++; logf_(__VA_ARGS__); } } while (0)

static void hp_flush_run(void) {
    if (!g_hp.have_last || !g_hp.run) return;
    const HpSig *s = &g_hp.last;
    HP_LOG("hud-probe f%u #%u..%u fbo=%d prog=%d tex=[%d,%d,%d,%d] vp=%dx%d@%d,%d blend=%d(0x%x->0x%x) scissor=%d depth=%d cull=%d draws=%u indices=%llu %s/mode 0x%x%s\n",
           g_hp.frame_no, g_hp.run_first, g_hp.run_first + g_hp.run - 1, s->fbo, s->prog, s->tex[0], s->tex[1], s->tex[2], s->tex[3],
           s->vp[2], s->vp[3], s->vp[0], s->vp[1], s->blend, (unsigned)s->bsrc, (unsigned)s->bdst, s->scissor, s->depth, s->cull, g_hp.run,
           g_hp.run_verts, s->kind ? "elements" : "arrays", s->mode, s->skipped ? "  [HIDDEN]" : "");
    g_hp.run = 0;
    g_hp.have_last = 0;
}

static void hp_scene_flush(unsigned scene_total) {
    const unsigned n = g_hp.ring_n < HP_RING ? g_hp.ring_n : HP_RING;
    const unsigned start = g_hp.ring_n - n;
    HP_LOG("hud-probe scene-tail s%u: last %u of %u scene draws before the seam\n", ++g_hp.sc_no, n, scene_total);
    unsigned i = 0;
    while (i < n) {
        const unsigned ei = (start + i) % HP_RING;
        unsigned j = i + 1;
        unsigned long long ind = g_hp.ring[ei].count;
        while (j < n && !memcmp(&g_hp.ring[ei].s, &g_hp.ring[(start + j) % HP_RING].s, sizeof(HpSig))) { ind += g_hp.ring[(start + j) % HP_RING].count; j++; }
        const HpSig *s = &g_hp.ring[ei].s;
        HP_LOG("hud-probe scene s%u #%u..%u fbo=%d prog=%d tex=[%d,%d,%d,%d] vp=%dx%d@%d,%d blend=%d(0x%x->0x%x) scissor=%d depth=%d cull=%d draws=%u indices=%llu %s/mode 0x%x%s\n",
               g_hp.sc_no, g_hp.ring[ei].idx, g_hp.ring[ei].idx + (j - i) - 1, s->fbo, s->prog, s->tex[0], s->tex[1], s->tex[2], s->tex[3], s->vp[2], s->vp[3], s->vp[0], s->vp[1],
               s->blend, (unsigned)s->bsrc, (unsigned)s->bdst, s->scissor, s->depth, s->cull, j - i, ind, s->kind ? "elements" : "arrays", s->mode, s->skipped ? "  [HIDDEN]" : "");
        i = j;
    }
    g_hp.ring_n = 0;
}

static void hp_frame_end(const char *why) {
    hp_flush_run();
    HP_LOG("hud-probe f%u end (%s): post-scene draws=%u hidden=%u\n", g_hp.frame_no, why, g_hp.n[1], g_hp.hidden);
    g_hp.capturing = 0;
    g_hp.phase = 0;
    g_hp.n[1] = 0;
    g_hp.hidden = 0;
}

static void hp_sig(HpSig *s, GLenum mode, unsigned kind) {
    GLint act = 0;
    memset(s, 0, sizeof *s);
    gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &s->fbo);
    gl.GetIntegerv(GLC_CURRENT_PROGRAM, &s->prog);
    gl.GetIntegerv(GLC_VIEWPORT, s->vp);
    gl.GetIntegerv(GLC_ACTIVE_TEXTURE, &act);
    for (int u = 0; u < 4; u++) {
        gl.ActiveTexture(GLC_TEXTURE0 + (GLenum)u);
        gl.GetIntegerv(GLC_TEXTURE_BINDING_2D, &s->tex[u]);
    }
    gl.ActiveTexture((GLenum)act);                        /* put the engine's active unit back */
    s->blend   = gl.IsEnabled(GLC_BLEND) ? 1 : 0;
    s->scissor = gl.IsEnabled(GLC_SCISSOR_TEST) ? 1 : 0;
    s->depth   = gl.IsEnabled(GLC_DEPTH_TEST) ? 1 : 0;
    s->cull    = gl.IsEnabled(GLC_CULL_FACE) ? 1 : 0;
    if (s->blend) {
        gl.GetIntegerv(FXGL_BLEND_SRC_RGB, &s->bsrc);
        gl.GetIntegerv(FXGL_BLEND_DST_RGB, &s->bdst);
    }
    s->mode = (unsigned)mode;
    s->kind = kind;
}

/* cheap version for the scene hider: only what the skip rules look at (fbo, program, unit-0 texture, depth test) */
static void hp_sig_lite(HpSig *s) {
    GLint act = 0;
    memset(s, 0, sizeof *s);
    gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &s->fbo);
    gl.GetIntegerv(GLC_CURRENT_PROGRAM, &s->prog);
    gl.GetIntegerv(GLC_ACTIVE_TEXTURE, &act);
    if (act != (GLint)GLC_TEXTURE0) gl.ActiveTexture(GLC_TEXTURE0);
    gl.GetIntegerv(GLC_TEXTURE_BINDING_2D, &s->tex[0]);
    if (act != (GLint)GLC_TEXTURE0) gl.ActiveTexture((GLenum)act);
    s->depth = gl.IsEnabled(GLC_DEPTH_TEST) ? 1 : 0;
}

/* scene phase (phase 0): count, record the tail when armed, skip by the scene rules.  Returns 1 = drop this draw. */
static int hp_scene_draw(unsigned kind, GLenum mode, GLsizei count, GLsizei inst) {
    const unsigned di = g_hp.n[0]++;
    const int hide_on = g_cfg.hud_scene_tex_n > 0 || g_cfg.hud_scene_prog_n > 0 || g_cfg.hud_scene_nodepth;
    if (!g_hp.sc_active && !(hide_on && g_hp.scene_fbo)) return 0;
    HpSig s;
    if (g_hp.sc_active) hp_sig(&s, mode, kind); else hp_sig_lite(&s);
    int skip = 0;
    if (hide_on && g_hp.scene_fbo && s.fbo == g_hp.scene_fbo) {
        if (g_cfg.hud_scene_nodepth && !s.depth) skip = 1;
        for (int i = 0; !skip && i < g_cfg.hud_scene_tex_n; i++)  if (s.tex[0] == g_cfg.hud_scene_tex[i])  skip = 1;
        for (int i = 0; !skip && i < g_cfg.hud_scene_prog_n; i++) if (s.prog == g_cfg.hud_scene_prog[i]) skip = 1;
    }
    s.skipped = skip;
    if (skip && ++g_hp.scene_hidden_total <= 3) HP_LOG("hud-hide: hiding SCENE draw #%u prog=%d tex=%d depth=%d indices=%d\n", di, s.prog, s.tex[0], s.depth, (int)count);
    if (g_hp.sc_active) {
        const unsigned e = g_hp.ring_n % HP_RING;
        g_hp.ring[e].s = s;
        g_hp.ring[e].idx = di;
        g_hp.ring[e].count = (unsigned long long)(count > 0 ? count : 0) * (unsigned long long)(inst > 0 ? inst : 1);
        g_hp.ring_n++;
    }
    return skip;
}

/* Called by every draw hook BEFORE the engine's call.  Returns 1 = the hider wants this draw dropped (the hook then does not call the engine). */
static int hp_draw(unsigned kind, GLenum mode, GLsizei count, GLsizei inst) {
    if (!g_hp.th_set || !g_gl_ready || !pthread_equal(pthread_self(), g_hp.th)) return 0;
    if (g_hp.phase == 0) return hp_scene_draw(kind, mode, count, inst);   /* scene draws: counted, tail recorded, scene hider */
    const unsigned di = g_hp.n[1]++;                                    /* 0 = the up-scale */
    const int hide_on = g_cfg.hud_hide || g_cfg.hud_hide_tex_n > 0;
    if (!g_hp.capturing && !hide_on) return 0;

    HpSig s;
    hp_sig(&s, mode, kind);
    if (s.fbo == g_hp.scene_fbo) {                                      /* the scene FBO is drawn again: the phase did not end by itself, this is the next frame */
        if (g_hp.capturing) { g_hp.n[1]--; hp_frame_end("scene FBO drawn again"); }
        g_hp.phase = 0;
        g_hp.n[0] = 1;
        g_hp.n[1] = 0;
        return 0;
    }

    int skip = 0;
    if (di >= 1) {
        if (g_cfg.hud_hide) skip = 1;
        else for (int i = 0; i < g_cfg.hud_hide_tex_n; i++) if (s.tex[0] == g_cfg.hud_hide_tex[i]) { skip = 1; break; }
    }
    s.skipped = skip;
    if (skip) {
        g_hp.hidden++;
        if (++g_hp.hidden_total <= 3) HP_LOG("hud-hide: hiding draw #%u prog=%d tex=[%d,%d,%d,%d] indices=%d\n", di, s.prog, s.tex[0], s.tex[1], s.tex[2], s.tex[3], (int)count);
    }
    if (g_hp.capturing) {
        const unsigned long long v = (unsigned long long)(count > 0 ? count : 0) * (unsigned long long)(inst > 0 ? inst : 1);
        if (g_hp.have_last && !memcmp(&s, &g_hp.last, sizeof s)) { g_hp.run++; g_hp.run_verts += v; }
        else {
            hp_flush_run();
            g_hp.last = s;
            g_hp.run = 1;
            g_hp.run_first = di;
            g_hp.run_verts = v;
            g_hp.have_last = 1;
        }
    }
    return skip;
}

/* called at the top of hk_glInvalidateFramebuffer with the hook's own arguments, before AO and before the engine's call */
static void hp_on_invalidate(GLenum target, GLsizei n, const GLenum *att) {
    if (g_hp.dead || !att) return;
    if (g_cfg.hud_probe <= 0 && !g_cfg.hud_hide && g_cfg.hud_hide_tex_n <= 0 && !g_hp.capturing && !g_hp.sc_active
        && g_cfg.hud_scene_tex_n <= 0 && g_cfg.hud_scene_prog_n <= 0 && !g_cfg.hud_scene_nodepth) return;
    int hasD = 0, hasS = 0, hasC = 0;
    for (int i = 0; i < n && i < 8; i++) { hasD |= att[i] == GLC_DEPTH_ATTACHMENT; hasS |= att[i] == GLC_STENCIL_ATTACHMENT; hasC |= att[i] == GLC_COLOR_ATTACHMENT0; }
    const int scene = n == 2 && hasD && hasS && (target == GLC_FRAMEBUFFER || target == GLC_DRAW_FRAMEBUFFER);

    if (scene) {                                                                            /* the seam: world complete, up-scale + UI come next */
        if (!g_hp.th_set) { g_hp.th = pthread_self(); g_hp.th_set = 1; }
        if (!pthread_equal(pthread_self(), g_hp.th)) return;
        if (!g_gl_ready) {
            if (!gl_load()) { g_hp.dead = 1; logf_("hud-probe: a GL function could not be resolved - probe and hider off\n"); return; }
            g_gl_ready = 1;
        }
        if (g_hp.capturing) hp_frame_end("next scene invalidate");
        const unsigned scene_draws = g_hp.n[0];
        if (g_hp.sc_active) { hp_scene_flush(scene_draws); g_hp.sc_active = 0; }
        const uint64_t t = now_us();
        if (!g_hp.next_burst_us) g_hp.next_burst_us = g_t0 + 12000000ull;                   /* first burst 12 s after start */
        if (g_cfg.hud_probe > 0 && g_hp.frames_left <= 0 && g_hp.bursts < HP_MAX_BURSTS && t >= g_hp.next_burst_us) {
            g_hp.frames_left = g_cfg.hud_probe;
            g_hp.bursts++;
            g_hp.next_burst_us = t + 20000000ull;                                          /* then every 20 s: stand in different situations */
            HP_LOG("hud-probe: burst #%u start, %d frames, t=%.1fs\n", g_hp.bursts, g_hp.frames_left, since_s());
        }
        g_hp.n[0] = 0;
        g_hp.n[1] = 0;
        g_hp.hidden = 0;
        g_hp.phase = 1;
        {
            GLint f = 0;
            gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &f);
            g_hp.scene_fbo = f;                                                             /* the hider needs it every frame */
            if (g_cfg.hud_probe > 0 && g_hp.frames_left > 0) {
                g_hp.frames_left--;
                g_hp.capturing = 1;
                g_hp.frame_no++;
                g_hp.have_last = 0;
                g_hp.run = 0;
                g_hp.sc_active = 1;                                                         /* the NEXT scene phase records its tail */
                HP_LOG("hud-probe f%u: scene invalidate on fbo %d (scene draws of this frame: %u)\n", g_hp.frame_no, f, scene_draws);
            }
        }
        return;
    }
    if (!g_hp.th_set || !pthread_equal(pthread_self(), g_hp.th)) return;
    if (n == 3 && hasC && hasD && hasS) {                                                   /* end of the full-res pass: back to scene draws */
        if (g_hp.capturing) {
            GLint f = 0;
            gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &f);
            HP_LOG("hud-probe f%u: invalidate of fbo %d (COLOR0,DEPTH,STENCIL) after %u post-scene draws = end of the frame\n", g_hp.frame_no, f, g_hp.n[1]);
            hp_frame_end("3-attachment invalidate");
        }
        g_hp.phase = 0;
        g_hp.n[1] = 0;
        return;
    }
    if (!g_hp.capturing) return;
    {                                                                                       /* any other invalidate inside a captured frame */
        GLint f = 0;
        gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &f);
        HP_LOG("hud-probe f%u: other invalidate target=0x%x n=%d [0x%x 0x%x 0x%x 0x%x] draw fbo=%d (after %u post-scene draws)\n", g_hp.frame_no, (unsigned)target, (int)n,
               n > 0 ? (unsigned)att[0] : 0u, n > 1 ? (unsigned)att[1] : 0u, n > 2 ? (unsigned)att[2] : 0u, n > 3 ? (unsigned)att[3] : 0u, f, g_hp.n[1]);
    }
}

/* ---- the draw hooks: count always, record / hide only after the scene seam, then the engine's own call ---- */
typedef void (*fn_DrawArrays)(GLenum, GLint, GLsizei);
typedef void (*fn_DrawElements)(GLenum, GLsizei, GLenum, const void *);
typedef void (*fn_DrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei);
typedef void (*fn_DrawElementsInstanced)(GLenum, GLsizei, GLenum, const void *, GLsizei);
typedef void (*fn_DrawRangeElements)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);

static void hk_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    hook_first(F_glDrawArrays);
    if (hp_draw(0, mode, count, 0)) return;
    fn_DrawArrays o = (fn_DrawArrays)orig_of(F_glDrawArrays);
    if (o) o(mode, first, count);
}
static void hk_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx) {
    hook_first(F_glDrawElements);
    if (hp_draw(1, mode, count, 0)) return;
    fn_DrawElements o = (fn_DrawElements)orig_of(F_glDrawElements);
    if (o) o(mode, count, type, idx);
}
static void hk_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei inst) {
    hook_first(F_glDrawArraysInstanced);
    if (hp_draw(0, mode, count, inst)) return;
    fn_DrawArraysInstanced o = (fn_DrawArraysInstanced)orig_of(F_glDrawArraysInstanced);
    if (o) o(mode, first, count, inst);
}
static void hk_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei inst) {
    hook_first(F_glDrawElementsInstanced);
    if (hp_draw(1, mode, count, inst)) return;
    fn_DrawElementsInstanced o = (fn_DrawElementsInstanced)orig_of(F_glDrawElementsInstanced);
    if (o) o(mode, count, type, idx, inst);
}
static void hk_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *idx) {
    hook_first(F_glDrawRangeElements);
    if (hp_draw(1, mode, count, 0)) return;
    fn_DrawRangeElements o = (fn_DrawRangeElements)orig_of(F_glDrawRangeElements);
    if (o) o(mode, start, end, count, type, idx);
}

#endif /* RESA_HUD_PROBE_H */
