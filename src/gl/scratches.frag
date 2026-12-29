flat in float vDepth;
layout(location = 0) out vec4 oMap;
void main() {
    gl_FragDepth = vDepth;
    oMap = vec4(vDepth, 0, 0, 0);
}
