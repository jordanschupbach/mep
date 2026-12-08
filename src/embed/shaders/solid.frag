
in vec2 vUV;
in vec4 vColor;
uniform sampler2D uTex;
out vec4 FragColor;
void main() {
    // A solid fill's sentinel UV (-2, -2): no texture, just its colour.
    FragColor = vUV.x < -1.0 ? vColor : texture(uTex, vUV) * vColor;
}
