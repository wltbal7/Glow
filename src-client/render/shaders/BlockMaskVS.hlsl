cbuffer BlockTransform : register(b0) {
    column_major float4x4 ViewProj;
};

float4 main(float3 position : POSITION) : SV_Position {
    return mul(ViewProj, float4(position, 1.0));
}
