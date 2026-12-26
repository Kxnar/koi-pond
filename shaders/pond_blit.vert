#version 450
layout(push_constant) uniform PC {
    ivec2 cell_size;
    ivec2 size;
    uint water_rgb;
    int cols;
} pc;

layout(std430, binding = 0) readonly buffer CellBuf {
    uint cells[];
};

layout(location = 0) flat out uint cell;
layout(location = 1) flat out ivec2 origin;

void main() {
    cell = cells[gl_InstanceIndex];
    uint ch = cell >> 24u;
    if (ch < 33u || ch >= 127u) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    ivec2 xy = ivec2(gl_InstanceIndex % pc.cols, gl_InstanceIndex / pc.cols);
    origin = xy * pc.cell_size;
    ivec2 corner = ivec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    vec2 pixel = vec2(origin + corner * pc.cell_size);
    gl_Position = vec4(pixel * (2.0 / vec2(pc.size)) - 1.0, 0.0, 1.0);
}
