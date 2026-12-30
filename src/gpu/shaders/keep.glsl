// Called by the bodies the graph's code replaces, so the compiler keeps everything it may call.
float KeepNodes() {
    const uint64_t one = 1UL;
    const Grain g = grains_(cPosition, 1.0, one, 1.0, vec3(1), 1.0);
    const vec3 v = position_() + uv_() + stock_() + normal_() + stockNormal_() + layers_(1.0, 1.0, 1.0, one) + g.at + g.local + image_(0, 1.0, 1.0, 1.0);
#ifdef REPEAT
    const Grain by = grainsBy_(cPosition, 1.0, one, 1.0, vec3(1), 1.0, v, v);
    const float more = noiseBy_(cPosition, 1, 1, one, v, v) + randEvery_(1, one, 1) + layersEvery_(1, 1, 1, one, 1).x + by.at.x + by.local.x;
#else
    const float more = 0.0;
#endif
    const vec2 s = specks_(1.0, 1.0, one);
    return v.x + v.y + v.z + uniform_(0) + map_(0) + div_(1, 1) + sqrt_(1) + smooth_(0, 1, 0.5) + pow_(1, 1) + sin_(1) + cos_(1) + noiseMade_(0) + atan2_(1, 1) +
           fbm_(1, 1, one) + fbm6_(1, 1, one, 1, 1, 1) + noise_(cPosition, 1, 1, one) + wave_(cPosition, 1, 1, 1) + inside_(1, 1) + line_(1, 1, 1) + grainEdge_(g, cNormal) + s.x + s.y + rand_(1, one) + imageCover_(0, 1.0, 1.0, 1.0) + more;
}
