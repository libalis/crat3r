#version 460

#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

// ============================================================

#include "mat.inc.glsl"

// ============================================================

layout(location = 0) in vec2 inUv;

// ============================================================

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

void main() {
  const Material material = materials[pc.materialIdx];

  if (material.alphaMode == ALPHA_MODE_MASK && material.textureAlbedo >= 0
      && texture(textures[material.textureAlbedo], inUv).a < material.alphaCutoff) {
    discard;
  }
}
