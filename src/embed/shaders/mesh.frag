
#define MEP_MAX_LIGHTS 8
in vec2 vTexCoord;
in vec4 vVertColor;
in vec3 vNormal;
in vec3 vTangent;
in vec3 vWorldPos;
in vec4 vLightSpacePos;
uniform sampler2D uTex;
uniform sampler2D uNormalMap;
uniform sampler2D uRoughnessMap;
uniform sampler2D uMetallicMap;
uniform bool uHasNormalMap;
uniform bool uHasRoughnessMap;
uniform bool uHasMetallicMap;
uniform vec4 uColor;
uniform float uRoughness;
uniform float uMetallic;
uniform int uLightCount;
uniform int uLightType[MEP_MAX_LIGHTS];          // 0 = Directional, 1 = Point
uniform vec3 uLightPosOrDir[MEP_MAX_LIGHTS];     // world-space direction (Directional) or position (Point)
uniform vec3 uLightColor[MEP_MAX_LIGHTS];
uniform float uLightIntensity[MEP_MAX_LIGHTS];
uniform float uLightRange[MEP_MAX_LIGHTS];       // Point lights only
uniform vec3 uViewPos;     // world-space camera position, for the specular half-vector
uniform bool uUnlit;       // "Toggle Lighting": skip all lighting math, output raw base color
// Single shadow-casting light (CHESS_REALISM_PLAN.md Phase 3 -- light
// index 0 only, never every light; see this shader's own Non-goals in
// the C++ comment above kMeshFragmentSrc). Deliberately cheap: a plain
// sampler2D depth texture with a manual comparison (no hardware
// sampler2DShadow/GL_TEXTURE_COMPARE_MODE), 3x3 texel-offset softening,
// and a dim (not pure black) floor so a fully shadowed surface still
// reads by its ambient term -- matching this renderer's non-physically-
// based lighting throughout rather than a "correct" shadow.
uniform sampler2D uShadowMap;
uniform bool uHasShadowMap;
out vec4 FragColor;
float ShadowFactor() {
    vec3 proj = vLightSpacePos.xyz / vLightSpacePos.w;
    proj = proj * 0.5 + 0.5;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 || proj.z > 1.0) return 1.0;
    float bias = 0.0025;
    float shadow = 0.0;
    vec2 texel = 1.0 / vec2(textureSize(uShadowMap, 0));
    for (int x = -1; x <= 1; x++) {
        for (int y = -1; y <= 1; y++) {
            float pcfDepth = texture(uShadowMap, proj.xy + vec2(x, y) * texel).r;
            shadow += (proj.z - bias > pcfDepth) ? 1.0 : 0.0;
        }
    }
    shadow /= 9.0;
    return mix(1.0, 0.35, shadow);
}
void main() {
    vec4 base0 = texture(uTex, vTexCoord) * uColor * vVertColor;
    if (uUnlit) {
        FragColor = base0;
        return;
    }
    vec3 n = normalize(vNormal);
    if (uHasNormalMap) {
        vec3 t = normalize(vTangent - n * dot(vTangent, n));  // Gram-Schmidt re-orthogonalize
        vec3 b = cross(n, t);
        vec3 sampled = texture(uNormalMap, vTexCoord).rgb * 2.0 - 1.0;
        n = normalize(mat3(t, b, n) * sampled);
    }
    float roughness = uHasRoughnessMap ? texture(uRoughnessMap, vTexCoord).r : uRoughness;
    float metallic = uHasMetallicMap ? texture(uMetallicMap, vTexCoord).r : uMetallic;
    roughness = clamp(roughness, 0.04, 1.0);
    float shininess = mix(128.0, 4.0, roughness);
    vec3 v = normalize(uViewPos - vWorldPos);
    vec3 specColor = mix(vec3(0.04), base0.rgb, metallic);

    float shadow = uHasShadowMap ? ShadowFactor() : 1.0;
    vec3 litColor = base0.rgb * (1.0 - metallic) * 0.35;  // ambient floor, unlit by any light
    for (int i = 0; i < uLightCount; i++) {
        vec3 l;
        float atten = 1.0;
        if (uLightType[i] == 1) {
            vec3 toLight = uLightPosOrDir[i] - vWorldPos;
            float dist = length(toLight);
            l = dist > 0.0001 ? toLight / dist : vec3(0.0, 1.0, 0.0);
            atten = clamp(1.0 - dist / max(uLightRange[i], 0.0001), 0.0, 1.0);
        } else {
            l = normalize(uLightPosOrDir[i]);
        }
        vec3 h = normalize(l + v);
        float ndotl = max(dot(n, l), 0.0);
        float ndoth = max(dot(n, h), 0.0);
        float spec = pow(ndoth, shininess) * ndotl;
        vec3 lightContrib = uLightColor[i] * uLightIntensity[i] * atten;
        if (i == 0) lightContrib *= shadow;
        vec3 diffuse = base0.rgb * (1.0 - metallic) * 0.65 * ndotl;
        litColor += (diffuse + specColor * spec) * lightContrib;
    }
    FragColor = vec4(litColor, base0.a);
}
