#version 450
layout(location = 0) out vec4 out_color;

layout(push_constant) uniform PC {
    int cw;
    int ch;
    int cols;
    uint water_rgb;
} pc;

layout(std430, binding = 0) readonly buffer CellBuf {
    uint cell_grid[];
};

layout(binding = 1) uniform sampler2D glyph_atlas;

vec3 unpack_rgb(uint rgb) {
    return vec3(float((rgb >> 16u) & 255u), float((rgb >> 8u) & 255u), float(rgb & 255u)) * (1.0 / 255.0);
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int gx = p.x / pc.cw;
    int gy = p.y / pc.ch;
    uint cell = cell_grid[gy * pc.cols + gx];
    uint ch_code = cell >> 24u;
    vec3 water = unpack_rgb(pc.water_rgb);
    if (ch_code < 33u || ch_code >= 127u) {
        out_color = vec4(water, 1.0);
        return;
    }
    int lx = p.x - gx * pc.cw;
    int ly = p.y - gy * pc.ch;
    float a = texelFetch(glyph_atlas, ivec2(int(ch_code - 33u) * pc.cw + lx, ly), 0).r;
    vec3 fg = unpack_rgb(cell & 0xffffffu);
    out_color = vec4(mix(water, fg, a), 1.0);
}
