#version 450

layout(constant_id = 0) const bool srgbTarget = false;

layout(push_constant) uniform Chain {
    vec4 ends;
    vec2 depths;
    vec2 viewport;
    vec4 color;
    float width;
    float pitch;
    float stroke;
} chain;

layout(location = 0) in vec2 local;
layout(location = 0) out vec4 color;

vec3 toLinear(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}

// Approximate signed distance, in pixels, to the wire of one link. Links
// alternate between an oval seen face on and a bar seen edge on, and each
// reaches into its neighbours as in a real chain.
float linkDistance(float index, vec2 p) {
    vec2 q = vec2(p.x, p.y - (index + 0.5) * chain.pitch);
    float reach = 0.65 * chain.pitch;
    if (mod(index, 2.0) < 1.0) {
        vec2 radii = vec2(0.5 * (chain.width - chain.stroke), reach);
        return abs(length(q / radii) - 1.0) * min(radii.x, radii.y) - 0.5 * chain.stroke;
    }
    vec2 d = abs(q) - vec2(0.5 * chain.stroke, reach + 0.5 * chain.stroke);
    return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0);
}

void main() {
    float index = floor(local.y / chain.pitch);
    float wire = min(linkDistance(index, local),
                     min(linkDistance(index - 1.0, local), linkDistance(index + 1.0, local)));
    float coverage = clamp(0.5 - wire, 0.0, 1.0);
    if (coverage <= 0.0) discard;
    color = vec4(srgbTarget ? toLinear(chain.color.rgb) : chain.color.rgb, chain.color.a * coverage);
}
