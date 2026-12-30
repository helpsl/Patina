flat in float vDepth;
layout(location = 0) out float oMap;
void main() {
    gl_FragDepth = vDepth;
    oMap = vDepth;
}
