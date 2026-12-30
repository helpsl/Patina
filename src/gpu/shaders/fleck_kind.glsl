// How flecks are (flecks.glsl), for C++ and Vulkan.
struct FleckKind {
    float amount, sizeMin, sizeMax;   // a square centimetre; metres across
    float smear;                      // drawn out so many times, along
    vec3 way;                         // (scene space)
};
