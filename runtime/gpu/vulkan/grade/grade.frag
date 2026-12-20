#version 450
// The colour grade (color_grade.h is the same arithmetic on the CPU,
// checked by tests/color_grade_test.cpp): unsharp, white balance,
// brightness, contrast, saturation, gamma, clamp. Every step is the
// identity at its neutral value, and the pass does not run at all
// for the neutral grade.
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(push_constant) uniform Constants
{
    float brightness;    // -0.5..0.5, neutral 0
    float contrast;      // ratio, neutral 1
    float saturation;    // ratio, neutral 1
    float temperature;   // -1..1, warm positive
    float tint;          // -1..1, magenta positive
    float gamma;         // ratio, neutral 1
    float sharpness;     // 0..1
    float pad;
    vec2 texel;          // one output pixel, in UV
} pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 colour;

void main()
{
    vec3 c = texture(picture, uv).rgb;
    if (pc.sharpness != 0.0)
    {
        const vec3 blur = 0.25 * (texture(picture, uv + vec2(pc.texel.x, 0.0)).rgb +
                                  texture(picture, uv - vec2(pc.texel.x, 0.0)).rgb +
                                  texture(picture, uv + vec2(0.0, pc.texel.y)).rgb +
                                  texture(picture, uv - vec2(0.0, pc.texel.y)).rgb);
        c += pc.sharpness * (c - blur);
    }
    c.r *= 1.0 + 0.25 * pc.temperature;
    c.b *= 1.0 - 0.25 * pc.temperature;
    c.g *= 1.0 - 0.15 * pc.tint;

    const float lift = pc.brightness * 0.5;
    c = (c + lift - 0.5) * pc.contrast + 0.5;

    if (pc.saturation != 1.0)
    {
        const float luma = dot(c, vec3(0.299, 0.587, 0.114));
        c = mix(vec3(luma), c, pc.saturation);
    }

    c = clamp(c, 0.0, 1.0);
    if (pc.gamma != 1.0)
        c = pow(c, vec3(1.0 / pc.gamma));
    colour = vec4(c, 1.0);
}
