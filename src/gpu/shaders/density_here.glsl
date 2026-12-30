// A generator's expression at the texel (Here), over its bands (bands.glsl).
float expression_();
float DensityHere() {
    Noises();
    float sum = 0.0, done = 0.0;
    for (int band = 0; band < BandCount(); ++band) {
        const float end = BandEnd(band);
        if (end <= done)
            continue;
        cBand = band;
        sum += (end - done) * expression_();
        done = end;
    }
    return sum;
}
