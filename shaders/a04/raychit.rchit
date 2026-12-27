#version 460

#extension GL_EXT_ray_tracing : enable
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

#include "rtx.inc.glsl"
#include "pbr.inc.glsl"

layout(binding = 0) uniform accelerationStructureEXT topLevelAS;

// TODO: Assignment 4.5
// Uncomment these bindings:

layout(binding = 5, std430) readonly buffer Meshes {
  RtxMesh meshes[];
};

layout(binding = 6) uniform sampler2D textures[];

layout(binding = 0, set = 1) uniform UniformBufferFrame {
  vec4 camPos;
  vec4 sunDir;
  vec3 sunCol;
  float sunIntensity;
  vec3 ambientColor;
  float ambientIntensity;
} uboFrame;

layout(location = 0) rayPayloadInEXT vec3 hitValue;
layout(location = 1) rayPayloadEXT bool inShadow;

hitAttributeEXT vec2 attribs;

void main() {
  // TODO: Assignment 4.5
  // First, load the vertex data for the hit triangle. You can index the mesh array with  'gl_InstanceCustomIndexEXT'
  // to retrieve the per-mesh pointers to the material, vertex, and index data. Next, use 'gl_PrimitiveID' to read
  // the indices and then the vertex data for the triangle. Then, interpolate the UVs, positions, normals, and
  // tangents using the barycentric coordinates. These are in object space, so transform them to world space.
  // For debugging, output the resulting vectors as the hit value to check if everything is set up correctly.
  //
  // Next up, load the material data and read the relevant textures. First, read the material struct from the
  // material reference. Then, load the material parameters and read from the materials textures. For inspiration,
  // see 'forward.frag'. Then, calculate the lighting using the parameters. Calculate direct and ambient light,
  // but ignore shadows for now.

  const vec3 bary = vec3(1.f - attribs.x - attribs.y, attribs.x, attribs.y);

  RtxMesh obj = meshes[gl_InstanceCustomIndexEXT];

  uint i0 = obj.idxRef.i[gl_PrimitiveID * 3 + 0];
  uint i1 = obj.idxRef.i[gl_PrimitiveID * 3 + 1];
  uint i2 = obj.idxRef.i[gl_PrimitiveID * 3 + 2];

  RtxVertex v0 = obj.vtxRef.v[i0];
  RtxVertex v1 = obj.vtxRef.v[i1];
  RtxVertex v2 = obj.vtxRef.v[i2];

  vec2 uv = bary.x * v0.uv + bary.y * v1.uv + bary.z * v2.uv;
  vec3 pos = bary.x * v0.pos + bary.y * v1.pos + bary.z * v2.pos;
  vec3 normal = bary.x * v0.normal + bary.y * v1.normal + bary.z * v2.normal;
  vec3 tangent = bary.x * v0.tangent + bary.y * v1.tangent + bary.z * v2.tangent;

  pos = (gl_ObjectToWorldEXT * vec4(pos, 1.f)).xyz;
  normal = normalize(normal * mat3(gl_WorldToObjectEXT));
  tangent = normalize((gl_ObjectToWorldEXT * vec4(tangent, 0.f)).xyz);

  Material material = obj.matRef.m;

  vec4 albedo;
  float ambient;
  float roughness;
  float metallic;
  bool blend;
  if (material.textureAlbedo >= 0) {
    albedo = texture(textures[nonuniformEXT(material.textureAlbedo)], uv);
  } else {
    albedo = material.baseColor;
  }

  if (material.textureMetalRough >= 0) {
    const vec3 metalRough = texture(textures[nonuniformEXT(material.textureMetalRough)], uv).rgb;
    ambient = material.hasBakedAo ? metalRough.r : uboFrame.ambientIntensity;
    roughness = max(metalRough.g, 0.01);
    metallic = metalRough.b;
  } else {
    ambient = uboFrame.ambientIntensity;
    roughness = material.roughness;
    metallic = material.metallic;
  }

  vec3 N = normalize(normal);
  vec3 T = normalize(tangent);
  vec3 B = cross(N, T);

  if (material.textureNormal >= 0) {
    N = mat3(T, B, N) * normalize(texture(textures[nonuniformEXT(material.textureNormal)], uv).xyz * 2.0 - 1.0);
  }

  blend = (material.alphaMode == ALPHA_MODE_BLEND);

  const vec3 V = normalize(uboFrame.camPos.xyz - pos);

  vec3 light = vec3(0.0);

  // TODO: Assignment 4.6
  // Similarly to how it is implemented using ray queries in the rasterizer, shoot a shadow ray and diminish
  // the direct light to zero if the fragment is occluded. Then, apply the ambient light. For the shadow ray,
  // call 'traceRayEXT' again in this shader. Be careful: if you set the ray flags incorrectly, you will end
  // up with infinite recursion! Also make sure that the shadow ray invokes the correct miss shader and have
  // it use the correct payload location. See 'rayshadow.miss' for what the payload does.

  const vec3 L = normalize(-uboFrame.sunDir.xyz);
  inShadow = true;

  traceRayEXT(
    topLevelAS,
    gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT | gl_RayFlagsSkipClosestHitShaderEXT,
    0xff,
    0,
    1, 1, // use miss shader 1 (rayshadow.rmiss)
    pos + N * 0.001f, 0.f, L, 1e24f,
    1 // use payload 1 (inShadow)
  );

  if(!inShadow) {
    // sun
    const vec3 radiance = uboFrame.sunCol * uboFrame.sunIntensity;
    light += cookTorrance(albedo.rgb, metallic, roughness, radiance, N, V, L);
  }

  // ambient
  light += ambient * albedo.rgb * uboFrame.ambientColor;

  hitValue = light;
}
