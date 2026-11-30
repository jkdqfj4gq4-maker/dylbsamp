// sky_dome.frag - replaces the game's sky with the RealSkybox dome texture, fixed in the world (needs uView: apply_view_uniform.py).
// The sky picture is the PNG named by custom_lut= in resa_ao.ini (uLut), e.g.  custom_lut=extrasunny_1.png  (make PNGs with txd2png.py).
// Change the line to switch weather: the file reloads by itself.   custom_shader=sky_dome.frag   use_custom_shader=1   auto_fx=0 (or keep your .fx after it)
#define CLOUD_SPEED 0.4     // degrees per second the cloud dome turns (the PC mod turns it slowly); 0 = frozen
#define OPACITY     1.0     // 0..1  strength of the picture's alpha (clouds are drawn OVER the game's own sky, as in the PC mod)
#define SHOW_ALPHA  0       // 1 = show the picture's alpha as grey (diagnosis: all white = the PNG has no alpha)
#define TINT        0.5     // 0..1  how much of the game's own sky colour is multiplied into the picture (dusk / dawn follow the game)
#define EXPOSURE    1.0     // 0..1  how much the picture follows the game's sky BRIGHTNESS (night darkens a day picture); 0 = picture as it is
#define DAY_LUM     0.55    // brightness of the game's sky at midday: the picture is at full brightness there
#define HORIZON_LO  (-1.0)  // degrees: below this the game's own sky pixels stay (they match the fog)
#define HORIZON_HI  9.0     // degrees: above this the picture is 100 %; in between it fades in, no seam against the fogged distance

// dome UVs measured from skybox.dff: azimuthal.  u = 0.5 + rho*cos(yaw), v = 0.5 - rho*sin(yaw), rho depends on the elevation (table below)
const float E[11] = float[11](-6.7, -0.1, 7.5, 18.2, 22.6, 32.0, 36.6, 47.7, 53.7, 67.2, 90.0);
const float P[11] = float[11](0.498, 0.398, 0.330, 0.283, 0.273, 0.232, 0.215, 0.165, 0.142, 0.087, 0.0);
float rhoOf(float el){
    el = clamp(el, E[0], 90.0);
    for (int i = 0; i < 10; i++) if (el <= E[i + 1]) return mix(P[i], P[i + 1], (el - E[i]) / (E[i + 1] - E[i]));
    return 0.0;
}

bool isSky(ivec2 p){ return texelFetch(uDepth, clampP(p), 0).r >= 0.999999; }

void main(){
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 scn = texelFetch(uScene, ip, 0);
    if (!isSky(ip)) { oColor = scn; return; }

    vec3 r = resaWorldRay(gl_FragCoord.xy);
    float el = degrees(asin(clamp(r.z, -1.0, 1.0)));
    float yaw = atan(r.y, r.x) + radians(uTime * CLOUD_SPEED);                    // the dome slowly turns: clouds drift
    vec2 xy = vec2(cos(yaw), sin(yaw));
    vec2 uv = 0.5 + rhoOf(el) * vec2(xy.x, -xy.y);
    vec4 tex = texture(uLut, uv);
#if SHOW_ALPHA
    oColor = vec4(vec3(tex.a), scn.a); return;
#endif

    // the game's own sky colour: 12 samples over the upper screen (only pixels that really are sky)
    vec3 es = vec3(0.0); float n = 0.0;
    for (int j = 0; j < 3; j++) for (int i = 0; i < 4; i++) {
        ivec2 q = ivec2(uSize.xy * vec2((float(i) + 0.5) / 4.0, 0.45 + 0.5 * (float(j) + 0.5) / 3.0));
        if (isSky(q)) { es += texelFetch(uScene, q, 0).rgb; n += 1.0; }
    }
    vec3 cl = tex.rgb;
    if (n > 0.0) {
        es /= n;
        float lum = max(dot(es, vec3(0.299, 0.587, 0.114)), 1e-3);
        cl *= mix(vec3(1.0), es / lum, TINT);                                    // hue of the game's sky
        cl *= mix(1.0, clamp(lum / DAY_LUM, 0.06, 1.25), EXPOSURE);              // its brightness
    }
    // clouds are an alpha layer over the game's own sky (kept: its blue gradient, dusk colours and fog)
    float a = tex.a * OPACITY * smoothstep(HORIZON_LO, HORIZON_HI, el);
    oColor = vec4(mix(scn.rgb, cl, a), scn.a);
}