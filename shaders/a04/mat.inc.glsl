struct Material {
    vec4 baseColor;
    float metallic;
    float roughness;

    int textureAlbedo;
    int textureMetalRough;
    int textureNormal;
    bool hasBakedAo;

    uint alphaMode;
    float alphaCutoff;
};

const uint ALPHA_MODE_OPAQUE = 0;
const uint ALPHA_MODE_MASK   = 1;
const uint ALPHA_MODE_BLEND  = 2;
