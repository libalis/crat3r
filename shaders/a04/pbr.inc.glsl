#include "math.inc.glsl"

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
  return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float distributionGGX(vec3 N, vec3 H, float roughness) {
  const float a = roughness * roughness;
  const float a2 = a * a;
  const float NdotH = max(dot(N, H), 0.0);
  const float NdotH2 = NdotH * NdotH;

  const float num = a2;
  const float denom = (NdotH2 * (a2 - 1.0) + 1.0);

  return num / (PI * denom * denom);
}

float geometrySchlickGGX(float NdotV, float roughness) {
  const float r = (roughness + 1.0);
  const float k = (r * r) / 8.0;

  const float num = NdotV;
  const float denom = NdotV * (1.0 - k) + k;

  return num / denom;
}

float geometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
  const float NdotV = max(dot(N, V), 0.0);
  const float NdotL = max(dot(N, L), 0.0);

  const float ggx2 = geometrySchlickGGX(NdotV, roughness);
  const float ggx1 = geometrySchlickGGX(NdotL, roughness);

  return ggx1 * ggx2;
}

vec3 cookTorrance(vec3 albedo, float metallic, float roughness, vec3 radiance, vec3 N, vec3 V, vec3 L) {
  const vec3 H = normalize(L + V);

  const vec3 F0 = mix(vec3(0.04), albedo, metallic);
  const vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);

  const float D = distributionGGX(N, H, roughness);
  const float G = geometrySmith(N, V, L, roughness);

  const vec3 num = D * G * F;
  const float denom = 4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
  const vec3 specular = num / denom;

  const vec3 kS = F;
  const vec3 kD = (vec3(1.0) - kS) * (1.0 - metallic);
  const vec3 diffuse = kD * albedo / PI;

  const float NdotL = max(dot(N, L), 0.0);
  return (diffuse + specular) * radiance * NdotL;
}
