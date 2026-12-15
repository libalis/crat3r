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
//
// layout(binding = 5, std430) readonly buffer Meshes {
//   RtxMesh meshes[];
// };
//
// layout(binding = 6) uniform sampler2D textures[];
//
// layout(binding = 0, set = 1) uniform UniformBufferFrame {
  // vec4 camPos;
  // vec4 sunDir;
  // vec3 sunCol;
  // float sunIntensity;
  // vec3 ambientColor;
  // float ambientIntensity;
// } uboFrame;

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

  // TODO: Assignment 4.6
  // Similarly to how it is implemented using ray queries in the rasterizer, shoot a shadow ray and diminish 
  // the direct light to zero if the fragment is occluded. Then, apply the ambient light. For the shadow ray,
  // call 'traceRayEXT' again in this shader. Be careful: if you set the ray flags incorrectly, you will end
  // up with infinite recursion! Also make sure that the shadow ray invokes the correct miss shader and have
  // it use the correct payload location. See 'rayshadow.miss' for what the payload does.

  const vec3 lambda = vec3(1.0f - attribs.x - attribs.y, attribs.x, attribs.y);
  hitValue = lambda;
}
