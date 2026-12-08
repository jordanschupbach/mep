
layout(location=0) in vec3 aPos;
layout(location=1) in vec2 aTexCoord;
layout(location=2) in vec4 aVertColor;
layout(location=3) in vec3 aNormal;
layout(location=4) in vec3 aTangent;
uniform mat4 uMvp;
uniform mat4 uModel;
uniform mat3 uNormalMatrix;
uniform mat4 uLightSpaceMatrix;
out vec2 vTexCoord;
out vec4 vVertColor;
out vec3 vNormal;
out vec3 vTangent;
out vec3 vWorldPos;
out vec4 vLightSpacePos;
void main() {
    gl_Position = uMvp * vec4(aPos, 1.0);
    vTexCoord = aTexCoord;
    vVertColor = aVertColor;
    vNormal = normalize(uNormalMatrix * aNormal);
    vTangent = normalize(mat3(uModel) * aTangent);
    vWorldPos = vec3(uModel * vec4(aPos, 1.0));
    vLightSpacePos = uLightSpaceMatrix * vec4(vWorldPos, 1.0);
}
