#version 460

#extension GL_EXT_scalar_block_layout : require

// ============================================================

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec3 inTangent;

layout(location = 0) out vec2 fragUv;
layout(location = 1) out vec3 fragPos;
layout(location = 2) out mat3 fragTBN;

// ============================================================

layout(set = 0, binding = 0) uniform UniformBufferFrame {
  mat4 viewProj;
} uboFrame;

layout(push_constant, scalar) uniform PushConstants {
  mat4 modelMatrix;
  mat3 normalMatrix;
  uint materialIdx;
} pc;

// ============================================================

void main() {
  const vec4 posWorld = pc.modelMatrix * vec4(inPos, 1.);
  gl_Position = uboFrame.viewProj * posWorld;

  fragUv = inUv;
  fragPos = posWorld.xyz;

  const vec3 N = normalize(pc.normalMatrix * inNormal);
  const vec3 T = normalize(pc.normalMatrix * inTangent);
  const vec3 B = cross(N, T);
  fragTBN = mat3(T, B, N);
}
