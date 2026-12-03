/* resa_hud_probe.h  --  v1.6 HUD draw probe.  LOG ONLY: nothing on screen changes, no draw call is skipped or altered.
 *
 * Include it in resa_ao.c, PART D, right after maybe_summary() and BEFORE hk_glInvalidateFramebuffer (see the edit list in the reply).
 * It needs: gl (GLF), g_gl_ready, gl_load(), g_cfg.hud_probe, logf_(), since_s(), now_us(), g_t0, orig_of(), hook_first(), F_glDraw* (FN_LIST).
 *
 * WHAT IT DOES
 *   The engine draws a frame like this (from the v3 probe log):
 *       scene draws -> glInvalidateFramebuffer(2: DEPTH,STENCIL) on the scene FBO      <- "phase 1" starts here
 *       bind full-res target, glInvalidateFramebuffer(3: COLOR0,DEPTH,STENCIL)         <- "phase 2" starts here (upscale + HUD)
 *       upscale quad, HUD draws ...  -> next frame's scene draws (draw FBO == scene FBO again) = end of the frame.
 *   For a few frames every ~20 s (ini: hud_probe=N frames per burst, 0 = off) every draw call of phase 1 and 2 is recorded with the
 *   state that tells HUD sprites from the upscale: draw FBO, program, textures on units 0..3, viewport, blend + blend func, scissor,
 *   depth test, cull, primitive mode, vertex count.  Consecutive draws with identical state are merged into one line (draws=N).
 *   Lines look like:
 *       hud-probe f2 p2 #14..#37 fbo=2 prog=61 tex=[88,0,0,0] vp=2556x1179@0,0 blend=1(0x302->0x303) scissor=0 depth=0 cull=0 draws=24 verts=144 arrays/mode 4
 *
 * HOW TO READ IT (what we need from the log)
 *   - the line(s) with fbo = the full-res target and the very first draws = the up-scale of the scene texture (big viewport, 1 draw, 3 verts)
 *   - everything after it with blend=1 = HUD / touch controls.  Different (prog, tex) groups = different atlases (hud, fonts, buttons, radar ...).
 *   - texture ids are stable per run, so "tex=[88,..]" in every burst is the same atlas; that is what we will whitelist / suppress in v1.7.
 *
 * SAFETY: render thread only (the thread of the first scene invalidate), reads GL state only, restores the active texture unit it moves,
 *         never writes any other state, hard line cap, switches itself off if the GL functions cannot be resolved.
 */
#ifndef RESA_HUD_PROBE_H
#define RESA_HUD_PROBE_H

#define HP_MAX_BURSTS 10
#define HP_LINE_CAP   400

typedef struct {                       /* only ints: memcmp-able, no padding */
    int      fbo, prog, tex[4], vp[4];
    int      blend, bsrc, bdst, scissor, depth, cull;
    unsigned mode, kind;               /* kind: 0 = arrays, 1 = elements (instanced included) */
} HpSig;

static struct {
    int      phase;                    /* 0 = scene / idle, 1 = after the scene invalidate, 2 = after the full-res invalidate */
    int      capturing, frames_left, scene_fbo, dead, th_set;
    unsigned bursts, lines, frame_no, idx, n[3];
    uint64_t next_burst_us;
    pthread_t th;
    HpSig    last;
    int      have_last, run_phase;
    unsigned run, run_first;
    unsigned long long run_verts;
} g_hp;

#define HP_LOG(...) do { if (g_hp.lines < HP_LINE_CAP) { g_hp.lines++; logf_(__VA_ARGS__); } } while (0)

static void hp_flush_run(void) {
    if (!g_hp.have_last || !g_hp.run) return;
    const HpSig *s = &g_hp.last;
    HP_LOG("hud-probe f%u p%d #%u..%u fbo=%d prog=%d tex=[%d,%d,%d,%d] vp=%dx%d@%d,%d blend=%d(0x%x->0x%x) scissor=%d depth=%d cull=%d draws=%u verts=%llu %s/mode 0x%x\n",
           g_hp.frame_no, g_hp.run_phase, g_hp.run_first, g_hp.run_first + g_hp.run - 1, s->fbo, s->prog, s->tex[0], s->tex[1], s->tex[2], s->tex[3],
           s->vp[2], s->vp[3], s->vp[0], s->vp[1], s->blend, (unsigned)s->bsrc, (unsigned)s->bdst, s->scissor, s->depth, s->cull, g_hp.run,
           g_hp.run_verts, s->kind ? "elements" : "arrays", s->mode);
    g_hp.run = 0;
    g_hp.have_last = 0;
}

static void hp_frame_end(const char *why) {
    hp_flush_run();
    HP_LOG("hud-probe f%u end (%s): draws phase1=%u phase2=%u\n", g_hp.frame_no, why, g_hp.n[1], g_hp.n[2]);
    g_hp.capturing = 0;
    g_hp.phase = 0;
    g_hp.n[0] = g_hp.n[1] = g_hp.n[2] = 0;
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

/* called by every draw hook, before the engine's call */
static void hp_draw(unsigned kind, GLenum mode, GLsizei count, GLsizei inst) {
    if (!g_hp.th_set || !pthread_equal(pthread_self(), g_hp.th)) return;
    const int ph = g_hp.phase;
    if (ph > 2) return;
    g_hp.n[ph]++;
    if (!g_hp.capturing || ph == 0 || !g_gl_ready) return;
    HpSig s;
    hp_sig(&s, mode, kind);
    if (ph == 2 && s.fbo == g_hp.scene_fbo) {             /* the scene FBO is drawn again: this was the next frame's first scene draw */
        g_hp.n[2]--;
        hp_frame_end("scene FBO drawn again");
        return;
    }
    const unsigned long long v = (unsigned long long)(count > 0 ? count : 0) * (unsigned long long)(inst > 0 ? inst : 1);
    if (g_hp.have_last && ph == g_hp.run_phase && !memcmp(&s, &g_hp.last, sizeof s)) { g_hp.run++; g_hp.run_verts += v; g_hp.idx++; return; }
    hp_flush_run();
    g_hp.last = s;
    g_hp.run_phase = ph;
    g_hp.run = 1;
    g_hp.run_first = g_hp.idx++;
    g_hp.run_verts = v;
    g_hp.have_last = 1;
}

/* called at the top of hk_glInvalidateFramebuffer with the hook's own arguments, before AO and before the engine's call */
static void hp_on_invalidate(GLenum target, GLsizei n, const GLenum *att) {
    if (g_hp.dead || g_cfg.hud_probe <= 0 || !att) return;
    int hasD = 0, hasS = 0, hasC = 0;
    for (int i = 0; i < n && i < 8; i++) { hasD |= att[i] == GLC_DEPTH_ATTACHMENT; hasS |= att[i] == GLC_STENCIL_ATTACHMENT; hasC |= att[i] == GLC_COLOR_ATTACHMENT0; }
    const int scene = n == 2 && hasD && hasS && (target == GLC_FRAMEBUFFER || target == GLC_DRAW_FRAMEBUFFER);

    if (scene) {
        if (!g_hp.th_set) { g_hp.th = pthread_self(); g_hp.th_set = 1; }
        if (!pthread_equal(pthread_self(), g_hp.th)) return;
        if (!g_gl_ready) {
            if (!gl_load()) { g_hp.dead = 1; logf_("hud-probe: a GL function could not be resolved - probe off\n"); return; }
            g_gl_ready = 1;
        }
        if (g_hp.capturing) hp_frame_end("next scene invalidate");
        const unsigned scene_draws = g_hp.n[0];
        const uint64_t t = now_us();
        if (!g_hp.next_burst_us) g_hp.next_burst_us = g_t0 + 12000000ull;               /* first burst 12 s after start */
        if (g_hp.frames_left <= 0 && g_hp.bursts < HP_MAX_BURSTS && t >= g_hp.next_burst_us) {
            g_hp.frames_left = g_cfg.hud_probe;
            g_hp.bursts++;
            g_hp.next_burst_us = t + 20000000ull;                                          /* then every 20 s: stand in different situations */
            HP_LOG("hud-probe: burst #%u start, %d frames, t=%.1fs\n", g_hp.bursts, g_hp.frames_left, since_s());
        }
        g_hp.n[0] = g_hp.n[1] = g_hp.n[2] = 0;
        g_hp.phase = 1;
        if (g_hp.frames_left > 0) {
            GLint f = 0;
            g_hp.frames_left--;
            g_hp.capturing = 1;
            g_hp.frame_no++;
            g_hp.idx = 0;
            g_hp.have_last = 0;
            g_hp.run = 0;
            gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &f);
            g_hp.scene_fbo = f;
            HP_LOG("hud-probe f%u: scene invalidate on fbo %d (scene draws of the previous frame: %u)\n", g_hp.frame_no, f, scene_draws);
        }
        return;
    }
    if (!g_hp.capturing || !pthread_equal(pthread_self(), g_hp.th)) return;
    {                                                                                       /* any other invalidate inside a captured frame */
        GLint f = 0;
        gl.GetIntegerv(GLC_DRAW_FRAMEBUFFER_BINDING, &f);
        HP_LOG("hud-probe f%u: invalidate target=0x%x n=%d [0x%x 0x%x 0x%x 0x%x] draw fbo=%d (after %u phase-1 draws)\n", g_hp.frame_no, (unsigned)target, (int)n,
               n > 0 ? (unsigned)att[0] : 0u, n > 1 ? (unsigned)att[1] : 0u, n > 2 ? (unsigned)att[2] : 0u, n > 3 ? (unsigned)att[3] : 0u, f, g_hp.n[1]);
    }
    if (n == 3 && hasC && hasD && hasS) {                                                   /* the full-res target: up-scale + HUD follow */
        hp_flush_run();
        g_hp.phase = 2;
    }
}

/* ---- the draw hooks: count always, record only in captured frames, then the engine's own call ---- */
typedef void (*fn_DrawArrays)(GLenum, GLint, GLsizei);
typedef void (*fn_DrawElements)(GLenum, GLsizei, GLenum, const void *);
typedef void (*fn_DrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei);
typedef void (*fn_DrawElementsInstanced)(GLenum, GLsizei, GLenum, const void *, GLsizei);
typedef void (*fn_DrawRangeElements)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);

static void hk_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    hook_first(F_glDrawArrays);
    hp_draw(0, mode, count, 0);
    fn_DrawArrays o = (fn_DrawArrays)orig_of(F_glDrawArrays);
    if (o) o(mode, first, count);
}
static void hk_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx) {
    hook_first(F_glDrawElements);
    hp_draw(1, mode, count, 0);
    fn_DrawElements o = (fn_DrawElements)orig_of(F_glDrawElements);
    if (o) o(mode, count, type, idx);
}
static void hk_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei inst) {
    hook_first(F_glDrawArraysInstanced);
    hp_draw(0, mode, count, inst);
    fn_DrawArraysInstanced o = (fn_DrawArraysInstanced)orig_of(F_glDrawArraysInstanced);
    if (o) o(mode, first, count, inst);
}
static void hk_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei inst) {
    hook_first(F_glDrawElementsInstanced);
    hp_draw(1, mode, count, inst);
    fn_DrawElementsInstanced o = (fn_DrawElementsInstanced)orig_of(F_glDrawElementsInstanced);
    if (o) o(mode, count, type, idx, inst);
}
static void hk_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *idx) {
    hook_first(F_glDrawRangeElements);
    hp_draw(1, mode, count, 0);
    fn_DrawRangeElements o = (fn_DrawRangeElements)orig_of(F_glDrawRangeElements);
    if (o) o(mode, start, end, count, type, idx);
}

#endif /* RESA_HUD_PROBE_H */
