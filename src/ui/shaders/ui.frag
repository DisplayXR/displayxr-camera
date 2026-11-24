#version 450
// camui: analytic anti-aliased rounded rects (fill + inside stroke, per-corner
// radii), atlas coverage masks (text, icons, shadows) and host images clipped
// to a rounded rect. Output is premultiplied; blend ONE, ONE_MINUS_SRC_ALPHA.
layout(location = 0) in vec2 v_px;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in vec4 v_shape;
layout(location = 3) flat in vec4 v_radii;
layout(location = 4) flat in vec4 v_fill;
layout(location = 5) flat in vec4 v_stroke;
layout(location = 6) flat in vec4 v_params;

layout(set = 0, binding = 0) uniform sampler2D u_atlas;
layout(set = 0, binding = 1) uniform sampler2D u_image;

layout(location = 0) out vec4 o_color;

// Signed distance (pixels) to a rounded rect with radii tl, tr, br, bl.
float sd_rrect(vec2 p, vec4 shape, vec4 radii)
{
	vec2 c = (shape.xy + shape.zw) * 0.5;
	vec2 hs = (shape.zw - shape.xy) * 0.5;
	vec2 q = p - c;
	float r = q.x < 0.0 ? (q.y < 0.0 ? radii.x : radii.w) : (q.y < 0.0 ? radii.y : radii.z);
	vec2 d = abs(q) - hs + r;
	return min(max(d.x, d.y), 0.0) + length(max(d, 0.0)) - r;
}

void main()
{
	int kind = int(v_params.y + 0.5);
	if (kind == 1) {
		float cov = texture(u_atlas, v_uv).r;
		// Text contrast: coverage ^ gamma, gamma < 1 for light text (thickens
		// the anti-aliased stems the way the browser's text pipeline does).
		if (v_params.w > 0.0) cov = pow(cov, v_params.w);
		float a = v_fill.a * cov;
		o_color = vec4(v_fill.rgb * a, a);
		return;
	}
	float d = sd_rrect(v_px, v_shape, v_radii);
	float outer = clamp(0.5 - d, 0.0, 1.0);
	if (kind == 2) {
		vec4 c = texture(u_image, v_uv);
		float a = c.a * v_fill.a * outer;
		o_color = vec4(c.rgb * a, a);
		return;
	}
	float sw = v_params.x;
	float inner = sw > 0.0 ? clamp(0.5 - (d + sw), 0.0, 1.0) : outer;
	float ring = outer - inner;
	vec3 rgb = v_stroke.rgb * v_stroke.a * ring + v_fill.rgb * v_fill.a * inner;
	float a = v_stroke.a * ring + v_fill.a * inner;
	o_color = vec4(rgb, a);
}
