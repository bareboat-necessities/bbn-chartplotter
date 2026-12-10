#version 450

layout(location = 0) out vec2 texturePosition;

layout(push_constant) uniform Transform {
    vec2 corners[4];
    vec2 textureStart;
    vec2 textureEnd;
} transform;

void main() {
    vec2 corner = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1));
    texturePosition = mix(transform.textureStart, transform.textureEnd, corner);
    gl_Position = vec4(transform.corners[gl_VertexIndex], 0.0, 1.0);
}
