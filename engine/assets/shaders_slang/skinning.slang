#include "common.slang"

/* Interleaved mesh vertex matching mosaic::assets::MeshVertex (48 bytes). */
struct SkinnedVertex
{
    float3 position;
    float3 normal;
    float2 uv;
    float4 tangent;
};

/* Per-vertex 4-bone skinning influences with 4 x u8 weights packed LSB-first. */
struct SkinWeights
{
    uint4 joints;
    uint packedWeights;
};

/* Push constants with bindless StorageBuffer descriptor slots. */
struct SkinningPush
{
    uint vertexCount;
    uint boneOffset;
    uint srcVerticesSlot;
    uint skinWeightsSlot;
    uint boneMatricesSlot;
    uint dstVerticesSlot;
};

MOSAIC_PUSH_CONSTANT ConstantBuffer<SkinningPush, ScalarDataLayout> push MOSAIC_PUSH_CONSTANT_REGISTER;

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<SkinnedVertex, ScalarDataLayout> g_skin_src[] MOSAIC_DXIL_REGISTER(t0, 10);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<SkinWeights, ScalarDataLayout> g_skin_weights[] MOSAIC_DXIL_REGISTER(t0, 11);

MOSAIC_VK_BINDING(2, 0)
StructuredBuffer<float4x4, ScalarDataLayout> g_skin_bones[] MOSAIC_DXIL_REGISTER(t0, 12);

MOSAIC_VK_BINDING(2, 0)
RWStructuredBuffer<SkinnedVertex, ScalarDataLayout> g_skin_dst[] MOSAIC_DXIL_REGISTER(u0, 13);

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.vertexCount || push.srcVerticesSlot == 0u || push.skinWeightsSlot == 0u ||
        push.boneMatricesSlot == 0u || push.dstVerticesSlot == 0u)
        return;

    SkinnedVertex src = g_skin_src[push.srcVerticesSlot][tid.x];
    SkinWeights sw = g_skin_weights[push.skinWeightsSlot][tid.x];

    float4 weights = float4(
        float((sw.packedWeights >> 0u) & 0xFFu),
        float((sw.packedWeights >> 8u) & 0xFFu),
        float((sw.packedWeights >> 16u) & 0xFFu),
        float((sw.packedWeights >> 24u) & 0xFFu)
    ) * (1.0 / 255.0);

    float weightSum = weights.x + weights.y + weights.z + weights.w;
    float4x4 skinMat = float4x4(
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    );

    if (weightSum > 1e-5)
    {
        weights *= (1.0 / weightSum);
        skinMat =
            g_skin_bones[push.boneMatricesSlot][push.boneOffset + sw.joints.x] * weights.x +
            g_skin_bones[push.boneMatricesSlot][push.boneOffset + sw.joints.y] * weights.y +
            g_skin_bones[push.boneMatricesSlot][push.boneOffset + sw.joints.z] * weights.z +
            g_skin_bones[push.boneMatricesSlot][push.boneOffset + sw.joints.w] * weights.w;
    }

    float3x3 skinRot = float3x3(skinMat);
    /* Cofactor of the upper-left 3x3 handles non-uniform bone scale accurately
       without a full matrix inverse. */
    float3x3 normalMat = float3x3(
        cross(skinRot[1], skinRot[2]),
        cross(skinRot[2], skinRot[0]),
        cross(skinRot[0], skinRot[1])
    );

    float detSign = determinant(skinRot) < 0.0 ? -1.0 : 1.0;

    SkinnedVertex dst;
    dst.position = mul(skinMat, float4(src.position, 1.0)).xyz;

    float3 n = mul(normalMat, src.normal) * detSign;
    float nLenSq = dot(n, n);
    dst.normal = nLenSq > 1e-10 ? n * rsqrt(nLenSq) : src.normal;

    dst.uv = src.uv;

    float3 t = mul(skinRot, src.tangent.xyz);
    t -= dst.normal * dot(dst.normal, t);
    float tLenSq = dot(t, t);
    dst.tangent = float4(tLenSq > 1e-10 ? t * rsqrt(tLenSq) : src.tangent.xyz, src.tangent.w * detSign);

    g_skin_dst[push.dstVerticesSlot][tid.x] = dst;
}
