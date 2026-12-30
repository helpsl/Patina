// The stroke that is this invocation's.
#define PARAMETERS BranchParameters
#include "common.glsl"
#include "expr.glsl"
#include "branch_kind.glsl"
REF(KindRef, BranchKind);
layout(local_size_x = 16) in;
float Density(uint idx) {
    Here(idx);
    cNeutral = push.by.neutral != 0;
    Noises();
    return expression_();
}
float Flaw(uint idx) { return push.by.flaws == 0UL ? 0 : F1(push.by.flaws).v[idx]; }
float Speed(uint idx) { return push.by.speeds == 0UL ? 1 : F1(push.by.speeds).v[idx]; }
#include "branch.glsl"
#include "branch_trace.glsl"
#include "branch_path.glsl"
#include "branch_tree.glsl"
uint Number() { return gl_GlobalInvocationID.x + push.firstGroup * 16; }   // of `count`
BranchKind Kind() { return KindRef(push.by.kind).v[0]; }
