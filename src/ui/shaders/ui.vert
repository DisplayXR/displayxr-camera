#version 450
// camui: one instanced quad per Prim (see camui.h). Pixel space in, NDC out.
layout(location = 0) in vec4 i_quad;
layout(location = 1) in vec4 i_shape;
layout(location = 2) in vec4 i_radii;
layout(location = 3) in vec4 i_fill;
layout(location = 4) in vec4 i_stroke;
layout(location = 5) in vec4 i_params;
layout(location = 6) in vec4 i_uv;

layout(push_constant) uniform PC {
	vec2 size;          // UI surface size in pixels (DrawList width, height)
	uint target_srgb;   // (used by the fragment stage)
	uint image_srgb;
} pc;

layout(location = 0) out vec2 v_px;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out vec4 v_shape;
layout(location = 3) flat out vec4 v_radii;
layout(location = 4) flat out vec4 v_fill;
layout(location = 5) flat out vec4 v_stroke;
layout(location = 6) flat out vec4 v_params;

void main()
{
	// two triangles per instance (a list, not a strip: no primitive restart
	// state, which Metal cannot disable)
	const int idx[6] = int[6](0, 1, 2, 2, 1, 3);
	int v = idx[gl_VertexIndex % 6];
	vec2 corner = vec2(float(v & 1), float((v >> 1) & 1));
	vec2 px = mix(i_quad.xy, i_quad.zw, corner);
	v_px = px;
	v_uv = mix(i_uv.xy, i_uv.zw, corner);
	v_shape = i_shape;
	v_radii = i_radii;
	v_fill = i_fill;
	v_stroke = i_stroke;
	v_params = i_params;
	gl_Position = vec4(px / pc.size * 2.0 - 1.0, 0.0, 1.0);
}
