#version 450
// Each instance is one georeferenced sector. The CPU stores points in
// projected metres relative to a nearby anchor, independent of camera motion.
layout(set=0,binding=0,std430) readonly buffer Radar { uint words[]; };
layout(push_constant) uniform View {
    vec2 origin;
    vec2 right;
    vec2 down;
    uint stride;
    uint segments;
} view;
layout(location=0) out float bin;
layout(location=1) flat out uint dataOffset;
void main() {
    uint base = 256u + uint(gl_InstanceIndex) * view.stride;
    uint count = words[base];
    if (count == 0u) {
        gl_Position = vec4(2,2,0,1);
        return;
    }
    const int corners[6] = int[](0,1,2,2,1,3);
    int corner = corners[gl_VertexIndex % 6];
    uint node = uint(gl_VertexIndex / 6 + corner / 2);
    uint first = base + 3u;
    uint p = first + node * 2u;
    vec2 xy = vec2(uintBitsToFloat(words[p]),uintBitsToFloat(words[p+1]));
    vec2 start = vec2(uintBitsToFloat(words[first]),uintBitsToFloat(words[first+1]));
    vec2 radius = xy - start;
    xy += vec2(radius.y,-radius.x) * uintBitsToFloat(words[base+1u+uint(corner%2)]);
    vec2 relative = xy + view.origin;
    gl_Position = vec4(dot(relative,view.right),dot(relative,view.down),0,1);
    bin = float(node) * float(count-1u) / float(view.segments);
    dataOffset = first + 2u * (view.segments + 1u);
}
