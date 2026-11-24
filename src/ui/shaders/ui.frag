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

layout(push_constant) uniform PC {
	vec2 size;
	uint target_srgb;  // the attachment's view is _SRGB: write linear values
	uint image_srgb;   // the bound host image's view is _SRGB: samples are linear
} pc;

layout(location = 0) out vec4 o_color;

// Every colour in camui is sRGB-encoded (as the mock-ups' CSS values are).
vec3 srgb_to_linear(vec3 c)
{
	return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}
vec3 linear_to_srgb(vec3 c)
{
	return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c));
}

// Straight colour + coverage alpha in, premultiplied out, in the target's encoding.
vec4 finish(vec3 rgb, float a)
{
	if (pc.target_srgb != 0u) rgb = srgb_to_linear(rgb);
	return vec4(rgb * a, a);
}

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
		o_color = finish(v_fill.rgb, v_fill.a * cov);
		return;
	}
	float d = sd_rrect(v_px, v_shape, v_radii);
	float outer = clamp(0.5 - d, 0.0, 1.0);
	if (kind == 2) {
		vec4 c = texture(u_image, v_uv);
		if (pc.image_srgb != 0u) c.rgb = linear_to_srgb(c.rgb);
		o_color = finish(c.rgb, c.a * v_fill.a * outer);
		return;
	}
	float sw = v_params.x;
	float inner = sw > 0.0 ? clamp(0.5 - (d + sw), 0.0, 1.0) : outer;
	float ring = outer - inner;
	vec3 pm = v_stroke.rgb * v_stroke.a * ring + v_fill.rgb * v_fill.a * inner;
	float a = v_stroke.a * ring + v_fill.a * inner;
	o_color = finish(a > 0.0 ? pm / a : vec3(0.0), a);
}
