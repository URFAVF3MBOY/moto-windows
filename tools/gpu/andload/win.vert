#version 450
layout(push_constant) uniform P { float angle; float instances; } pc;
layout(location = 0) out vec3 col;
void main()
{
    const vec2 p[3] = vec2[3](vec2(0.0, -0.8), vec2(0.7, 0.4), vec2(-0.7, 0.4));
    const vec3 c[3] = vec3[3](vec3(1.0, 0.3, 0.2), vec3(0.2, 1.0, 0.3), vec3(0.2, 0.4, 1.0));
    float s = 1.0 - float(gl_InstanceIndex) / max(pc.instances, 1.0) * 0.5;
    float a = pc.angle + float(gl_InstanceIndex) * 0.002;
    vec2 v = p[gl_VertexIndex] * s;
    gl_Position = vec4(v.x * cos(a) - v.y * sin(a), v.x * sin(a) + v.y * cos(a), 0.0, 1.0);
    col = c[gl_VertexIndex];
}
