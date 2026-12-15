#version 460

#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 inUv;

layout(location = 0) out vec4 outColor;

layout(binding = 0) uniform sampler2D textureColor;
layout(binding = 1) uniform sampler2D textureReflection;
layout(binding = 2) uniform sampler2D textureDepth;
layout(binding = 3) uniform sampler2D textureEnvironment;

layout(push_constant) uniform PushConstants {
  mat4 viewProjInv;
} pc;

#include "math.inc.glsl"

// from https://github.com/godotengine/godot/blob/master/servers/rendering/renderer_rd/shaders/effects/tonemap.glsl
vec3 tonemap_filmic(vec3 color) {
	// These constants must match the those in the C++ code that calculates the parameters.
	// exposure_bias: Input scale (color *= bias, env->white *= bias) to make the brightness consistent with other tonemappers.
	// Also useful to scale the input to the range that the tonemapper is designed for (some require very high input values).
	// Has no effect on the curve's general shape or visual properties.
	const float exposure_bias = 2.0f;
	const float A = 0.22f * exposure_bias * exposure_bias; // bias baked into constants for performance
	const float B = 0.30f * exposure_bias;
	const float C = 0.10f;
	const float D = 0.20f;
	const float E = 0.01f;
	const float F = 0.30f;

	vec3 color_tonemapped = ((color * (A * color + C * B) + D * E) / (color * (A * color + B) + D * F)) - E / F;

	return color_tonemapped / 0.97;
}

vec3 colorBackground() {
  const vec2 ndc = inUv * 2.0 - 1.0;
  const vec4 nearWorldProj = pc.viewProjInv * vec4(ndc, 0.0, 1.0);
  const vec4 farWorldProj = pc.viewProjInv * vec4(ndc, 1.0, 1.0);
  const vec3 nearWorld = nearWorldProj.xyz / nearWorldProj.w;
  const vec3 farWorld = farWorldProj.xyz / farWorldProj.w;
  const vec3 V = normalize(farWorld - nearWorld);

  const float u = atan(V.z, V.x) / (2.0 * PI) + 0.1;
  const float v = asin(clamp(-V.y, -1.0, 1.0)) * INV_PI + 0.5;
  return texture(textureEnvironment, vec2(u, v)).rgb;
}

void main() {
    const float depth = texture(textureDepth, inUv).r;
    if (depth == 0.0) {
        outColor = vec4(colorBackground(), 1.0);
        return;
    }

    const vec3 color = texture(textureColor, inUv).rgb;

    vec4 reflection = texture(textureReflection, inUv).rgba;
    reflection.a *= 0.5;

    const vec3 mixed = color * (1.0 - reflection.a) + reflection.rgb * reflection.a;
    outColor = vec4(tonemap_filmic(mixed), 1.0);
}
