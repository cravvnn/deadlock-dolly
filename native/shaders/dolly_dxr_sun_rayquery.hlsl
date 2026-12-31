// C8-3 DXR 1.1 Inline Raytracing (SM 6.5 RayQuery) Sun Visibility & Contact AO.
// Compiled offline via dxc.exe -T cs_6_5 -E Main -O3 into dolly_dxr_sun_dxil_generated.hpp.

Texture2D<float> gDepth : register(t0);
RaytracingAccelerationStructure gScene : register(t1);
RWTexture2D<float2> gVisOut : register(u0);

cbuffer SunRayCB : register(b0) {
    row_major float4x4 inv_view_proj;
    float4 sun_dir_dist;        // xyz = normalized sun dir, w = ray_distance
    float4 sun_tangent_sin;     // xyz = sun basis tangent, w = sin(half_angle)
    float4 sun_bitangent_bias;  // xyz = sun basis bitangent, w = bias
    uint4 dims_samples_frame;   // x = width, y = height, z = sample_count (1..4), w = frame_index
    float4 contact_params;      // x = contact_thickness, y = reverse_z (1/0), z = soft_penumbra (1/0), w = 0
};

float3 WorldFromDepth(uint2 px, float d, float2 invDims) {
    float2 uv = (float2(px) + 0.5) * invDims;
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
    float4 wp = mul(inv_view_proj, ndc);
    return wp.xyz / max(abs(wp.w), 1e-6);
}

float IGN(float2 px, uint frameIdx) {
    float2 p = px + float2(float(frameIdx & 63u) * 5.588238, float(frameIdx & 63u) * 5.588238);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float2 VogelDisk(uint idx, uint count, float phiOffset) {
    float r = sqrt((float(idx) + 0.5) / float(max(count, 1u)));
    float theta = float(idx) * 2.39996323 + phiOffset * 6.2831853;
    return float2(cos(theta), sin(theta)) * r;
}

float3 ReconstructNormal(uint2 px, float dC, float3 pC, uint2 dims, float2 invDims, float reverseZ) {
    uint2 pL = uint2(px.x > 0u ? px.x - 1u : 0u, px.y);
    uint2 pR = uint2(px.x + 1u < dims.x ? px.x + 1u : dims.x - 1u, px.y);
    uint2 pU = uint2(px.x, px.y > 0u ? px.y - 1u : 0u);
    uint2 pD = uint2(px.x, px.y + 1u < dims.y ? px.y + 1u : dims.y - 1u);

    float dL = gDepth.Load(int3(pL, 0));
    float dR = gDepth.Load(int3(pR, 0));
    float dU = gDepth.Load(int3(pU, 0));
    float dD = gDepth.Load(int3(pD, 0));

    float nearZ = (reverseZ > 0.5) ? 0.98 : 0.02;
    float3 pNear = WorldFromDepth(px, nearZ, invDims);
    float3 viewVec = pNear - pC;
    float vLen2 = dot(viewVec, viewVec);
    float3 viewDir = (vLen2 > 1e-6) ? viewVec * rsqrt(vLen2) : float3(0.0, 0.0, 1.0);

    bool useR = (px.x + 1u < dims.x) && (px.x == 0u || abs(dR - dC) < abs(dL - dC));
    bool useD = (px.y + 1u < dims.y) && (px.y == 0u || abs(dD - dC) < abs(dU - dC));

    float3 dpdx = useR ? (WorldFromDepth(pR, dR, invDims) - pC) : (pC - WorldFromDepth(pL, dL, invDims));
    float3 dpdy = useD ? (WorldFromDepth(pD, dD, invDims) - pC) : (pC - WorldFromDepth(pU, dU, invDims));
    float3 n = cross(dpdy, dpdx);
    float len2 = dot(n, n);
    if (len2 < 1e-10 || any(isnan(n)) || any(isinf(n)))
        return viewDir;
    n *= rsqrt(len2);
    if (dot(n, viewDir) < 0.0)
        n = -n;
    return n;
}

[numthreads(8, 8, 1)]
void Main(uint3 dtid : SV_DispatchThreadID) {
    uint width = dims_samples_frame.x;
    uint height = dims_samples_frame.y;
    if (dtid.x >= width || dtid.y >= height)
        return;

    float dC = gDepth.Load(int3(dtid.xy, 0));
    float reverseZ = contact_params.y;
    bool isSky = (reverseZ > 0.5) ? (dC <= 1e-6) : (dC >= 0.99999);
    if (isSky || isnan(dC) || isinf(dC)) {
        gVisOut[dtid.xy] = float2(1.0, 1.0);
        return;
    }

    float2 invDims = float2(1.0 / float(width), 1.0 / float(height));
    float3 worldPos = WorldFromDepth(dtid.xy, dC, invDims);
    float3 N = ReconstructNormal(dtid.xy, dC, worldPos, uint2(width, height), invDims, reverseZ);

    float3 sunDir = normalize(sun_dir_dist.xyz);
    float rayDist = max(sun_dir_dist.w, 16.0);
    float3 sunT = sun_tangent_sin.xyz;
    float sinHalf = (contact_params.z > 0.5) ? sun_tangent_sin.w : 0.0;
    float3 sunB = sun_bitangent_bias.xyz;
    float bias = max(sun_bitangent_bias.w, 0.25);

    float3 origin = worldPos + N * bias + sunDir * (bias * 0.25);
    uint sampleCount = clamp(dims_samples_frame.z, 1u, 4u);
    uint frameIdx = dims_samples_frame.w;
    float phi = IGN(float2(dtid.xy), frameIdx);

    // Sun visibility cone rays (1..4 IGN-jittered Vogel disk samples).
    float visSum = 0.0;
    float ndotl = dot(N, sunDir);
    if (ndotl > -0.02) {
        [loop] for (uint s = 0u; s < sampleCount; ++s) {
            float2 disk = (sampleCount > 1u && sinHalf > 1e-5)
                              ? VogelDisk(s, sampleCount, phi) * sinHalf
                              : float2(0.0, 0.0);
            float3 rayDir = normalize(sunDir + sunT * disk.x + sunB * disk.y);

            RayDesc ray;
            ray.Origin = origin;
            ray.Direction = rayDir;
            ray.TMin = 0.05;
            ray.TMax = rayDist;

            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
                     RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
            q.TraceRayInline(gScene, RAY_FLAG_NONE, 0xFFu, ray);
            q.Proceed();
            if (q.CommittedStatus() == COMMITTED_NOTHING) {
                visSum += 1.0;
            }
        }
    }
    float visSun = visSum / float(sampleCount);

    // Short contact AO ray tilted in the hemisphere around surface normal N.
    float ao = 1.0;
    float aoDist = max(contact_params.x, 6.0);
    float3 upRef = (abs(N.z) < 0.95) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 nT = normalize(cross(upRef, N));
    float3 nB = cross(N, nT);
    float aoAngle = phi * 6.2831853;
    float3 aoDir = normalize(N * 0.72 + (nT * cos(aoAngle) + nB * sin(aoAngle)) * 0.69);

    RayDesc aoRay;
    aoRay.Origin = worldPos + N * (bias * 0.65);
    aoRay.Direction = aoDir;
    aoRay.TMin = 0.05;
    aoRay.TMax = aoDist;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> qAo;
    qAo.TraceRayInline(gScene, RAY_FLAG_NONE, 0xFFu, aoRay);
    qAo.Proceed();
    if (qAo.CommittedStatus() != COMMITTED_NOTHING) {
        float hitRatio = saturate(qAo.CommittedRayT() / aoDist);
        ao = lerp(0.32, 1.0, hitRatio * hitRatio);
    }

    gVisOut[dtid.xy] = float2(visSun, ao);
}
