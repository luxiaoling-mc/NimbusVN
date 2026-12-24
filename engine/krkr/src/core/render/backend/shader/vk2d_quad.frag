#version 450
layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 0) uniform sampler2D texture1;
layout(set = 1, binding = 0) uniform sampler2D maskTexture;
layout(push_constant) uniform PushConstants {
    vec4 viewportRect; // 0: 蒙版 UV 用的目标视口（像素 x,y,w,h）
    float enableMask;  // 16
    float enableColor; // 20
    float opa;         // 24
    float pad;         // 28
    vec4 uniformColor; // 32
    vec4 colorModulation; // 48
} pc;
void main()
{
    vec4 maskColor = vec4(1.0);
    if (pc.enableMask > 0.5) {
        vec2 normalizedCoord =
            (gl_FragCoord.xy - pc.viewportRect.xy) / pc.viewportRect.zw;
        maskColor = texture(maskTexture, normalizedCoord);
    }
    vec4 color = texture(texture1, texCoord);
    if (pc.enableMask > 0.5 && maskColor.a < 0.5) {
        discard;
    } else {
        if (pc.enableColor > 0.5) {
            color = vec4(pc.uniformColor.xyz, pc.uniformColor.a * color.a);
        }
        color *= pc.colorModulation;
        color.a = color.a * pc.opa;
        FragColor = color;
    }
}
