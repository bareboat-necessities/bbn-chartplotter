#version 450
layout(constant_id=0) const bool srgbTarget = false;
layout(set=0,binding=0,std430) readonly buffer Radar { uint words[]; };
layout(location=0) in float bin;
layout(location=1) flat in uint dataOffset;
layout(location=0) out vec4 color;
void main() {
    uint index = uint(max(0.0,round(bin)));
    uint packed = words[dataOffset + index/4u];
    color = unpackUnorm4x8(words[(packed >> (8u*(index%4u))) & 255u]);
    if (srgbTarget)
        color.rgb = mix(pow((color.rgb + 0.055)/1.055,vec3(2.4)),color.rgb/12.92,
                        lessThanEqual(color.rgb,vec3(0.04045)));
}
