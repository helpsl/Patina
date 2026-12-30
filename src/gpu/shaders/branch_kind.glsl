// How branches grow (branch_tree.glsl says of what): the parameters of all their operations, for C++, Vulkan and WebGL2.
// One is walked in legs, about 4 texels each, and of no more than this.
const int kMostLegs = 128;
struct BranchKind {
    vec3 way;              // the way they set out, over the surface; none: away from where the source is
    float least, most;     // a stem's length, metres
    float turn;            // between a branch and what it leaves, radians
    float width;           // metres, at the start
    float wander, spread;  // how they bend, and how unlike each other branches are; how unevenly they set out (1: any way)
    float side;            // how long a branch is, of what is left of what it leaves
    float jagged;          // how far they stray from their line, at every scale
    float follow;          // how much imperfections rule where they fork and which way they go: 0 not at all
    int splits, twigs;     // branches of a stem; twigs of a branch
};
