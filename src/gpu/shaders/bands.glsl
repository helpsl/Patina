// A texel judged in bands. Where texels are far larger than an edge's wear, what is measured round them is measured wider
// (surface.hpp's Reach): as strong as it is, but over more of the surface. Only `WideShare` of that is really so near the
// edge. So the texel is judged as if all of it were, and as if none of it were, and is so much of each: a threshold in a
// material then leaves as much worn as it does with fine texels. Shared by C++ (bands.hpp), Vulkan and WebGL2, which have
// MapAt (a map as it was measured), WideShare and cBand.
// The bands, each inside the next: 0 near by all measures, 1 not by the fine ones (convex, crease), 2 nor broadConvex,
// 3 nor occlusion (kSurfaceMaps' order).

// (ONE_BAND: a WebGL2 shader for texels fine enough to need no more. With a loop round it the driver writes the material out
// twice, and a browser gives up on a shader that takes it too long.)
#ifdef ONE_BAND
float map_(const int i) { return MapAt(i); }
int BandCount() { return 1; }
float BandEnd(const int band) { return 1.0f; }
bool BandWhole(const int band) { return false; }
int BandPoints(const int band, const int samples) { return samples; }
#else
// A map in the band being judged.
float map_(const int i) {
    return i < 4 && cBand > (i < 2 ? 0 : i - 1) ? 0.0f : MapAt(i);
}
// How many bands there are: with texels fine enough for the finest measure, the one.
int BandCount() { return WideShare(0) < 1.0f ? 4 : 1; }
// How much of the texel the bands to this one are (0: nothing in it to speak of that the next has not; a
// great round tank is a little convex everywhere).
float BandEnd(const int band) {
    if (band == BandCount() - 1)
        return 1.0f;
    const float most = band == 0 ? max(MapAt(0), MapAt(1)) : MapAt(band + 1);
    return most > 0.02f ? WideShare(band) : 0.0f;
}
// At how many points a side the texel is judged in a band. Near an edge it can't show, at several, with the noise as it is
// at each (cPoint) and not faded for being finer than texels: a chip cut where noise is over a threshold is then as often cut.
bool BandWhole(const int band) { return band < 3 && WideShare(0) < 1.0f; }
int BandPoints(const int band, const int samples) { return BandWhole(band) ? max(samples, 4) : samples; }
#endif
