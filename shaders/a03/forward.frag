#version 450
#extension GL_EXT_scalar_block_layout : require

#define MAX_LIGHTS 8
#define NUM_TILES_X 256
#define NUM_TILES_Y 256

// TODO: Assignment 3.1
// Add inputs for the fragment normal and position.
// You can write these to the output color for debugging.
// Remember to normalize the normals!

// TODO: Assignment 3.2
// First, add the frame uniform buffer at binding 1 of set 1. Then, perform simple Blinn-Phong lighting using
// the new parameters. Calculate the ambient, diffuse, and specular terms and apply them to the output color.
// As we are not performing physically accurate shading yet, you may ignore the sun's intensity for now.
// Use some large value (e.g. 100) for the specular exponent.

// TODO: Assignment 3.3
// Add the metallic and roughness material parameters and implement the Cook-Torrance BRDF. Remember that we
// only have a single infinetely far away directional light source with a constant intensity and color for now.

// TODO: Assignment 3.4
// First, add the shadow sampler. You can display the contents of the shadow map with this very dirty trick:
// outColor = vec4(vec3(texture(shadowSampler, gl_FragCoord.xy / vec2(1920, 1080)).r), 1.0);
//
// Next, add an input for the light-space fragment position. Then, to determine whether the fragment is in shadow,
// first, perform the perspective divide on the light-space fragment position. The resulting xy-position is the
// shadow map coordinate in the range [-1,1]. The z-coordinate is the distance from the fragment to the light.
// Look up the depth in the shadow map and compare the depth values to determine if the fragment is in shadow.
// If so, set the diffuse and specular terms to zero. You may now notice severe shadow acne. Add a small depth
// bias to counteract this phenomenon.

// TODO: Assignment 3.5
// Now, implement percentage-closer filtering for the shadow evaluation. Instead of sampling the shadow map at
// a single location, which creates hard shadows, sample it at multiple locations. Iterate through a small
// kernel (e.g. 3x3) and apply a small offset before sampling the shadow map. Hint: you may use 'textureSize'
// to obtain the size of a texture.

// TODO: Assignment 3.6
// For point lights, first declare a light struct and add the array of point lights to the uniform buffer.

layout(location = 0) in vec2 fragUv;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 worldPosition;
layout(location = 3) in vec4 lightSpacePos;

layout(location = 0) out vec4 outColor;

layout(binding = 0) uniform sampler2D texSampler;
layout(binding = 2, set = 1) uniform sampler2D shadowSampler;

layout(binding = 1, set = 0) uniform MaterialUniformBuffer {
  vec4 baseColor;
  uint hasTexture;
  float metallic;
  float roughness;
} ubo;

struct PointLight {
    vec3 pos;
    float radius;
    vec3 col;
    float intensity;
};

layout(scalar, binding = 1, set = 1) uniform FrameUniformBuffer {
  vec3 cameraPosition;
  vec3 sunDirection;
  vec3 sunColor;
  float sunIntensity;
  float ambientLightIntensity;
  uint numLights;
  PointLight pointLights[MAX_LIGHTS];
  vec2 extent;
} shading;

layout(scalar, binding = 4, set = 1) readonly buffer StorageBuffer {
  uint lightIndices[NUM_TILES_X][NUM_TILES_Y][MAX_LIGHTS];
};

const float PI = 3.14159265358979323846264338327950288;
const float INV_PI = 0.31831015504887652430775499030746;

float G_schlick(float cos_omega, float k) {
  return cos_omega / (cos_omega * (1.f - k) + k);
}

vec3 brdf(vec4 color, vec3 lightDirection, vec3 col, float intensity, bool shadow) {
    vec3 n = normalize(inNormal);
    vec3 v = normalize(shading.cameraPosition - worldPosition);
    vec3 l = normalize(lightDirection);
    vec3 h = normalize(l + v);

    float NdotV = max(dot(n, v), 0.f);
    float NdotL = max(dot(n, l), 0.f);
    float NdotH = max(dot(n, h), 0.f);

    float roughness = max(ubo.roughness, 0.05);
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.f) + 1.f;
    float D = a2 * INV_PI / (d * d);

    float cos_theta = max(dot(v, h), 0.);
    vec3 F0 = mix(vec3(0.04f), color.rgb, ubo.metallic);
    vec3 F = F0 + (1.f - F0) * pow(1.f - cos_theta, 5.f);

    float k = (ubo.roughness + 1.f) * (ubo.roughness + 1.f) / 8.f;
    float G = G_schlick(NdotV, k) * G_schlick(NdotL, k);

    vec3 kd = (1.f - F) * (1.f - ubo.metallic);
    vec3 lDiffuse = col * intensity * NdotL * kd * color.rgb * INV_PI;
    vec3 lSpec = col * intensity * NdotL * D * F * G / max(4.f * NdotV * NdotL, 0.001f);

    if(shadow) {
        vec3 dehomLightSpacePos = lightSpacePos.xyz / lightSpacePos.w;
        vec2 shadowUv = dehomLightSpacePos.xy * 0.5 + 0.5;
        float depth = dehomLightSpacePos.z;

        ivec2 tSize = textureSize(shadowSampler, 0);
        vec2 texelSize = 1.0 / vec2(tSize);

        float startX = max(shadowUv.x - texelSize.x, 0.f);
        float endX = min(shadowUv.x + texelSize.x, 1.f);

        float startY = max(shadowUv.y - texelSize.y, 0.f);
        float endY = min(shadowUv.y + texelSize.y, 1.f);

        float visibility = 0.f;
        int count = 0;
        for(float i = startX; i <= endX; i += texelSize.x) {
            for(float j = startY; j <= endY; j += texelSize.y) {
                float shadowMapValue = texture(shadowSampler, vec2(i, j)).r;
                if(shadowMapValue > depth - 0.005) {
                    visibility += 1.f;
                }
                count++;
            }
        }
        visibility /= count;

        lDiffuse *= visibility;
        lSpec *= visibility;
    }

    return lDiffuse + lSpec;
}

void main() {
  vec4 color = (ubo.hasTexture != 0) ? texture(texSampler, fragUv) : ubo.baseColor;

  // ambient light
  vec3 sum_brdf = color.rgb * shading.ambientLightIntensity;

  // add sun brdf
  sum_brdf += brdf(color, -shading.sunDirection, shading.sunColor, shading.sunIntensity, true);

  uint tileX = (uint(gl_FragCoord.x) * NUM_TILES_X) / uint(shading.extent.x);
  uint tileY = (uint(gl_FragCoord.y) * NUM_TILES_Y) / uint(shading.extent.y);

  for(uint i = 0; i < shading.numLights; i++) {
      uint lightIdx = lightIndices[tileX][tileY][i];
      if(lightIdx == shading.numLights) break;
      PointLight pointLight = shading.pointLights[lightIdx];
      vec3 direction =  pointLight.pos - worldPosition;

      // point light
      vec4 debugColor = vec4(float(tileX) / float(NUM_TILES_X), 0.f, float(tileY) / float(NUM_TILES_Y), 1.f);
      vec3 pointBrdf = brdf(color, direction, pointLight.col, pointLight.intensity, false);

      float dist = sqrt(dot(direction, direction));
      float dDivR = dist / pointLight.radius;
      float maxValue = max(1 - dDivR * dDivR * dDivR * dDivR, 0.f);
      float falloff = 1.f / (dist * dist + 1.f) * maxValue * maxValue;

      sum_brdf += falloff * pointBrdf;
  }

  outColor = vec4(sum_brdf, color.a);
}
