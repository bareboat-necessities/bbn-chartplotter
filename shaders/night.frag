#version 450

layout(constant_id = 0) const bool srgbTarget = false;

layout(push_constant) uniform Night {
    vec2 center;
    vec2 right;
    vec2 down;
    float declination;
    float opacity;
} night;

layout(location = 0) in vec2 position;
layout(location = 0) out vec4 color;

vec3 toLinear(vec3 srgb) {
    return mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
               lessThanEqual(srgb, vec3(0.04045)));
}

void main() {
    // The projected world is a square. Nothing lies beyond its poles.
    if (abs(position.y) > radians(180.0)) discard;
    float sine = tanh(position.y);
    float cosine = 1.0 / cosh(position.y);
    float altitude = degrees(asin(clamp(sine * sin(night.declination) +
                                        cosine * cos(night.declination) * cos(position.x), -1.0, 1.0)));
    // Sunset shows as a clear edge. Twilight then deepens until the sun is
    // 18 degrees down. The first step allows for refraction and the solar disc.
    float dark = 0.55 * smoothstep(0.0, 1.5, -0.833 - altitude) + 0.45 * smoothstep(0.833, 18.0, -altitude);
    if (dark <= 0.0) discard;
    vec3 shade = vec3(0.01, 0.03, 0.10);
    color = vec4(srgbTarget ? toLinear(shade) : shade, night.opacity * dark);
}
