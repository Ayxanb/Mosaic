struct VertexIn {
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    // Part of the engine's mesh layout, not used here.
    float2 uv      : TEXCOORD0;
    float4 tangent : TANGENT;
};

struct VertexOut {
    float4 clip_pos : SV_Position;
    float3 normal   : NORMAL;
};

struct PushData {
    float4x4 mvp;
    float4   light_dir_local;
    float4   base_color;
    float4   view_dir_local;
};

[[vk::push_constant]]
ConstantBuffer<PushData> pc;

[shader("vertex")]
VertexOut vertexMain(VertexIn input) {
    VertexOut o;
    o.clip_pos = mul(pc.mvp, float4(input.pos, 1.0));
    o.normal   = input.normal;
    return o;
}

float3 AcesToneMap(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

[shader("fragment")]
float4 fragmentMain(VertexOut input) : SV_Target0 {
    float3 n = normalize(input.normal);
    float3 l = normalize(pc.light_dir_local.xyz);
    float3 v = normalize(pc.view_dir_local.xyz);
    float3 h = normalize(l + v);

    float ndotl = max(dot(n, l), 0.0);
    float spec  = pow(max(dot(n, h), 0.0), 48.0) * pc.base_color.a;
    float3 hemi = lerp(float3(0.10, 0.12, 0.18), float3(0.32, 0.42, 0.58), n.y * 0.5 + 0.5);

    float3 color = pc.base_color.rgb * (hemi + float3(1.15, 1.08, 0.98) * ndotl)
                 + float3(1.0, 0.96, 0.90) * spec;
    color = pow(AcesToneMap(color), 1.0 / 2.2);
    return float4(color, 1.0);
}