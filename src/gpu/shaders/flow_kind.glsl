// How drops run (flow.glsl), for C++ and Vulkan.
struct FlowKind {
    vec3 up;               // against gravity
    float seeds, len;      // drops a square centimetre where the source is 1; metres one runs
    float trail, pool;     // metres its trail and its last pool reach
    float meander;
};
// A drop on its way: where it is and the normal there, its water (kDry and less: it is over), how far it strays, its draws.
struct Drop {
    vec3 p, n;
    float water, wander;
    uint64_t state;
};
const float kDry = 0.02f;
