#version 450
layout(push_constant) uniform PC {
    ivec2 cell_size;
    ivec2 size;
    uint water_rgb;
    int cols;
} pc;

layout(binding = 1) uniform sampler2D glyph_atlas;

layout(location = 0) flat in uint cell;
layout(location = 1) flat in ivec2 origin;
layout(location = 0) out vec4 out_color;

vec3 unpack_rgb(uint rgb) {
    return vec3(float((rgb >> 16u) & 255u), float((rgb >> 8u) & 255u), float(rgb & 255u)) * (1.0 / 255.0);
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) - origin;
    p.x += (int(cell >> 24u) - 33) * pc.cell_size.x;
    float a = texelFetch(glyph_atlas, p, 0).r;
    out_color = vec4(mix(unpack_rgb(pc.water_rgb), unpack_rgb(cell), a), 1.0);
}
