#version 460

#extension GL_EXT_ray_query : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

// ============================================================

#include "pbr.inc.glsl"
#include "mat.inc.glsl"

// ============================================================

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec3 inPos;
layout(location = 2) in mat3 inTBN;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outRtxNormal;

// ============================================================

layout(set = 0, binding = 1) uniform UniformBufferFrame {
  vec4 camPos;
  vec4 sunDir;
  vec3 sunCol;
  float sunIntensity;
  vec3 ambientColor;
  float ambientIntensity;
} uboFrame;

// TODO: Assignment 4.2
// Add a uniform of type 'accelerationStructureEXT' for the top-level acceleration structure
// on binding 2 of set 0 (the per-frame descriptor set).

layout(set = 0, binding = 2) uniform accelerationStructureEXT tlas;

layout(set = 1, binding = 0, std430) readonly buffer Materials {
  Material materials[];
};

layout(set = 1, binding = 1) uniform sampler2D textures[];

layout(push_constant, scalar) uniform PushConstants {
  mat4 modelMatrix;
  mat3 normalMatrix;
  uint materialIdx;
} pc;

// ============================================================

float shadowRayQuery(vec3 P, vec3 N, vec3 L) {
  // TODO: Assignment 4.2
  // Now, use a ray query to check whether the current fragment is occluded in the direction of the light. First,
  // initialize the ray query. We are only intereseted whether or not the ray hits anything, not the distance to
  // the hit point. Additionally, only opaque geometry should cast shadows here. Set the cull mask to a valid
  // value, tMin to zero and set tMax to a large value. Offset the starting position by a small amount in normal
  // direction to prevent self-shadowing. Then proceed with the ray query. Query if the ray hit any triangles
  // ('gl_RayQueryCommittedIntersectionTriangleEXT'), and return zero from this function if so to indicate that
  // the fragment is in shadow.
  //
  // [ New functions: rayQueryInitializeEXT, rayQueryProceedEXT, rayQueryGetIntersectionTypeEXT ]

  rayQueryEXT rq;

  rayQueryInitializeEXT(rq, tlas, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsCullNoOpaqueEXT, 0xFF,
                        P + .05f * N, 0.f, L, 1e24f);

  rayQueryProceedEXT(rq);

  if(rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionTriangleEXT) {
      return 0.f;
  }

  return 1.f;
}

// ============================================================

void main() {
  vec4 albedo;
  float ambient;
  float roughness;
  float metallic;
  vec3 normal;
  bool blend;

  {
    const Material material = materials[pc.materialIdx];

    if (material.textureAlbedo > 0) {
      albedo = texture(textures[material.textureAlbedo], inUv);
    } else {
      albedo = material.baseColor;
    }

    if (material.textureMetalRough > 0) {
      const vec3 metalRough = texture(textures[material.textureMetalRough], inUv).rgb;
      ambient = material.hasBakedAo ? metalRough.r : uboFrame.ambientIntensity;
      roughness = max(metalRough.g, 0.01);
      metallic = metalRough.b;
    } else {
      ambient = uboFrame.ambientIntensity;
      roughness = material.roughness;
      metallic = material.metallic;
    }

    if (material.textureNormal > 0) {
      normal = inTBN * normalize(texture(textures[material.textureNormal], inUv).xyz * 2.0 - 1.0);
    } else {
      normal = inTBN[2];
    }

    blend = (material.alphaMode == ALPHA_MODE_BLEND);
  }

  const vec3 N = normalize(normal);
  const vec3 V = normalize(uboFrame.camPos.xyz - inPos);

  vec3 light = vec3(0.0);

  // sun
  const vec3 L = normalize(-uboFrame.sunDir.xyz);
  const vec3 radiance = uboFrame.sunCol * uboFrame.sunIntensity;
  light += cookTorrance(albedo.rgb, metallic, roughness, radiance, N, V, L);
  light *= shadowRayQuery(inPos, N, L);

  // ambient
  light += ambient * albedo.rgb * uboFrame.ambientColor;

  outColor = vec4(light, albedo.a);

  // specular reflection direction
  outRtxNormal = (roughness < 0.2 && !blend) ? vec4(N, 1.0) : vec4(0.0);
}
