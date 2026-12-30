// What the surface is like where branches grow (branch_trace.glsl).
uniform highp sampler2D tFlaws, tSpeeds;
uniform bool uFlaws, uSpeeds;   // (none: sound; as fast everywhere)
float Flaw(uint i) { return uFlaws ? texelFetch(tFlaws, PlaceOf(i), 0).x : 0.0; }
float Speed(uint i) { return uSpeeds ? texelFetch(tSpeeds, PlaceOf(i), 0).x : 1.0; }
