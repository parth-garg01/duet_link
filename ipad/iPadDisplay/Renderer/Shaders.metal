// Metal shaders for presenting decoded video.
//
// The decoder produces NV12: a full resolution luma plane and a half resolution
// interleaved chroma plane. Converting to RGB in the fragment shader means the
// two planes are sampled straight from the IOSurface VideoToolbox produced, with
// no intermediate copy and no CPU involvement.

#include <metal_stdlib>
using namespace metal;

struct VertexOut {
    float4 position [[position]];
    float2 textureCoordinate;
};

// A full screen triangle rather than a quad. Two triangles share an edge, and
// the fragments along that edge get shaded twice; one oversized triangle
// avoids that and needs no vertex buffer at all.
vertex VertexOut fullscreen_vertex(uint vertexID [[vertex_id]]) {
    const float2 positions[3] = {
        float2(-1.0, -3.0),
        float2(-1.0,  1.0),
        float2( 3.0,  1.0)
    };
    const float2 coordinates[3] = {
        float2(0.0, 2.0),
        float2(0.0, 0.0),
        float2(2.0, 0.0)
    };

    VertexOut out;
    out.position = float4(positions[vertexID], 0.0, 1.0);
    out.textureCoordinate = coordinates[vertexID];
    return out;
}

// BT.709 limited range, which is what the Windows encoder produces for desktop
// content. Using the full range matrix here would crush blacks and clip whites,
// which shows up as a washed out picture rather than an obvious error.
constant float3x3 kBt709LimitedToRgb = float3x3(
    float3(1.164383,  1.164383, 1.164383),
    float3(0.000000, -0.213249, 2.112402),
    float3(1.792741, -0.532909, 0.000000)
);

fragment float4 nv12_to_rgb_fragment(VertexOut in [[stage_in]],
                                     texture2d<float, access::sample> lumaTexture [[texture(0)]],
                                     texture2d<float, access::sample> chromaTexture [[texture(1)]]) {
    constexpr sampler textureSampler(mag_filter::linear,
                                     min_filter::linear,
                                     address::clamp_to_edge);

    const float luma = lumaTexture.sample(textureSampler, in.textureCoordinate).r;
    const float2 chroma = chromaTexture.sample(textureSampler, in.textureCoordinate).rg;

    // Limited range: luma sits in 16 to 235, chroma in 16 to 240 centred on 128.
    const float3 yuv = float3(luma - 0.0625, chroma.x - 0.5, chroma.y - 0.5);
    const float3 rgb = kBt709LimitedToRgb * yuv;

    return float4(saturate(rgb), 1.0);
}

// Used when the source is already RGB, which happens only with the diagnostics
// test pattern rather than in a normal session.
fragment float4 passthrough_fragment(VertexOut in [[stage_in]],
                                     texture2d<float, access::sample> colorTexture [[texture(0)]]) {
    constexpr sampler textureSampler(mag_filter::linear,
                                     min_filter::linear,
                                     address::clamp_to_edge);
    return colorTexture.sample(textureSampler, in.textureCoordinate);
}
