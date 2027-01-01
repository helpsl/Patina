// A texel's look, from the body written of the material (`material_`): shared by Vulkan (material.comp) and WebGL2
// (src/gl/material.frag).
struct Look {
    vec4 albedo;    // and the mask's noise
    vec4 rough;     // detail, roughness, metalness, detail
    vec4 extra;     // a film's amount and thickness, or when a growth arrives and how thick it gets; the light let through scattered, and straight
    vec3 mask;
    float height;
};
Look oLook;
float oPlacement;
// What the written body gives, by number (spirv_graph.cpp's LookOutput).
void out1_(const int what, const float v) {
    switch (what) {
    case 0: oLook.albedo.w = v; break;
    case 1: oLook.rough.x = v; break;
    case 2: oLook.rough.y = v; break;
    case 3: oLook.rough.z = v; break;
    case 4: oLook.rough.w = v; break;
    case 5: oLook.height = v; break;
    case 6: oPlacement = v; break;
    case 7: oLook.mask.x = v; break;
    case 8: oLook.mask.y = v; break;
    case 9: oLook.mask.z = v; break;
    case 10: oLook.extra.x = v; break;
    case 11: oLook.extra.y = v; break;
    case 12: oLook.extra.z = v; break;
    case 13: oLook.extra.w = v; break;
    }
}
void out3_(const vec3 v) { oLook.albedo.xyz = v; }
void material_();

// A step across the texel along one of the atlas's axes, on the solid.
vec3 Across(uint idx, uint by, bool hasBefore, bool hasAfter) {
    const int chart = ChartOf(idx);
    const bool before = hasBefore && ChartOf(idx - by) == chart, after = hasAfter && ChartOf(idx + by) == chart;
    if (!before && !after)
        return vec3(0);
    const vec3 a = vec3(PositionOf(before ? idx - by : idx)), b = vec3(PositionOf(after ? idx + by : idx));
    return (b - a) * (before && after ? 0.5 : 1.0);
}

Look cLooks[2];
float cPlacement;
#ifdef SOME_POINTS
// (Vulkan: of all the texel's points, in all its bands, those worked out now, and how many there are)
int cFrom, cTo, cPoints;
#endif
// What a texel's look is worked out from: its middle, steps across it, and its size.
struct Spot {
    vec3 centre, dx, dy;
    float texel;
};
// The look in one band (bands.glsl), which is `part` of the texel, added to cLooks.
void WorkOutBand(const Spot spot, const int band, const float part, const int from, const int to) {
    const int n = BandPoints(band, int(P.samples));
    const float share = Div(part, float(n * n));
    cBand = band;
    cPoint = BandWhole(band);
    cTexel = Div(spot.texel, float(n));   // (the share one point covers)
    // (the placement mask's let is the centre's)
    int s = P.maskOn != 0u && n > 1 ? -1 : 0, end = n * n;
#ifdef SOME_POINTS
    const int before = cPoints - s;
    cPoints += end - s;
    s = max(s, cFrom - before), end = min(end, cTo - before);
#endif
    for (; s < end; ++s) {
        cPosition = s < 0 || n == 1 ? spot.centre : spot.centre + spot.dx * (Div(float(s % n) + 0.5, float(n)) - 0.5) + spot.dy * (Div(float(s / n) + 0.5, float(n)) - 0.5);
        Noises();
        for (int pass = from; pass < to; ++pass) {
            cNeutral = P.split != 0u && pass == 0;
            oLook = Look(vec4(0, 0, 0, 1), vec4(1, 1, 0, 1), vec4(0, 0, 0, 1), vec3(0), 0.0);
            oPlacement = 0.0;
            material_();
            if ((s < 0 || n == 1) && pass == to - 1)
                cPlacement += part * oPlacement;
            if (s < 0)
                continue;
            cLooks[pass].albedo += share * oLook.albedo;
            cLooks[pass].rough += share * oLook.rough;
            cLooks[pass].extra += share * oLook.extra;
            cLooks[pass].mask += share * oLook.mask;
            cLooks[pass].height += share * oLook.height;
        }
    }
}
// The look of texel `idx` (at `at`) in passes from..to - 1: 0 as the part is by itself (with a split), 1 where it is placed.
void WorkOut(uint idx, uvec2 at, int from, int to) {
    Here(idx);
    Spot spot = Spot(cPosition, vec3(0), vec3(0), cTexel);
    if (BandPoints(0, int(P.samples)) > 1) {
        spot.dx = Across(idx, 1u, at.x > 0u, at.x + 1u < P.width);
        spot.dy = Across(idx, P.width, at.y > 0u, at.y + 1u < P.height2);
    }
#ifdef SOME_POINTS
    cPoints = 0;
    if (cFrom == 0)   // (else they have what the points before came to)
#endif
    {
        cLooks[0] = cLooks[1] = Look(vec4(0), vec4(0), vec4(0), vec3(0), 0.0);
        cPlacement = 0.0;
    }
#ifdef ONE_BAND
    WorkOutBand(spot, 0, 1.0, from, to);
#else
    float done = 0.0;
    for (int band = 0; band < BandCount(); ++band) {
        const float end = BandEnd(band);
        if (end <= done)
            continue;
        WorkOutBand(spot, band, end - done, from, to);
        done = end;
    }
#endif
}
