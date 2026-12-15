#version 460

#extension GL_EXT_ray_tracing : enable
#extension GL_GOOGLE_include_directive : require

layout(location = 1) rayPayloadInEXT bool inShadow;

void main() {
  inShadow = false;
}
