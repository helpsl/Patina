// How drops run (flow.glsl), for C++ and Vulkan.
struct FlowKind {
    vec3 up;               // against gravity
    float seeds, len;      // drops a square centimetre where the source is 1; metres one runs
    float trail, pool;     // metres its trail and its last pool reach
    float meander;
};
