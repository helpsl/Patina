// How open a texel is (generators.cpp's DrawExposure): the share of `rays` ways, from `lift` off it, that meet nothing within
// `reach`. `around`: they are round its normal, else in the scene. An API has WayAt and Stopped.
float Openness(vec3 p, vec3 n, uint rays, bool around, float lift, float reach) {
    const vec3 t = Aside(n), b = Cross(n, t), origin = p + n * lift;
    uint open = 0u;
    for (uint k = 0u; k < rays; ++k) {
        vec3 d = WayAt(k);
        if (around)
            d = t * d.x + b * d.y + n * d.z;
        if (Dot(d, n) <= 0.0)
            continue;   // into the surface
        if (!Stopped(origin, d, lift * 0.5, reach))
            ++open;
    }
    return Div(float(open), float(rays));
}
