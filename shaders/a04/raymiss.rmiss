#version 460

#extension GL_EXT_ray_tracing : enable
#extension GL_GOOGLE_include_directive : require

layout(location = 0) rayPayloadInEXT vec4 hitValue;

layout(binding = 4) uniform sampler2D textureEnvironment;

#include "math.inc.glsl"

void main() {
  const vec3 V = gl_WorldRayDirectionEXT;
  const float u = atan(V.z, V.x) / (2.0 * PI) + 0.1;
  const float v = asin(clamp(-V.y, -1.0, 1.0)) * INV_PI + 0.5;
  hitValue = vec4(texture(textureEnvironment, vec2(u, v)).rgb, 1.0);
}
