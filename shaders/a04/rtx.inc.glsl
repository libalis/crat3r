#include "mat.inc.glsl"

struct RtxVertex {
  vec3 pos;
  vec2 uv;
  vec3 normal;
  vec3 tangent;
};

layout(buffer_reference, scalar, buffer_reference_align = 8) buffer readonly MaterialReference { Material m; };
layout(buffer_reference, scalar, buffer_reference_align = 8) buffer readonly VerticesReference { RtxVertex v[]; };
layout(buffer_reference, scalar, buffer_reference_align = 8) buffer readonly IndicesReference { uint i[]; };

struct RtxMesh {
  MaterialReference matRef;
  VerticesReference vtxRef;
  IndicesReference idxRef;
};
