// ------------------------------------------------------------------
// backdrop camera mapping
// ------------------------------------------------------------------

// Keep the authored unlit mapping for views that cannot reach the rear plane.
float2 backgroundWorldAt(float2 uv, float4x4 inverseViewProjection) {
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 a = mul(float4(ndc, 0.0, 1.0), inverseViewProjection);
    float4 b = mul(float4(ndc, 1.0, 1.0), inverseViewProjection);
    float3 nearPoint = a.xyz / a.w;
    float3 farPoint = b.xyz / b.w;
    float3 direction = farPoint - nearPoint;
    float t = abs(direction.z) > 1.0e-8 ? -nearPoint.z / direction.z : 0.0;
    return (nearPoint + direction * t).xy;
}

// Both artwork planes use the same actual jittered raster ray.
bool backgroundRasterRay(float2 uv, float4x4 inverseViewProjection, out float3 nearPoint, out float3 direction) {
    nearPoint = 0.0;
    direction = 0.0;
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 a = mul(float4(ndc, 0.0, 1.0), inverseViewProjection);
    float4 b = mul(float4(ndc, 1.0, 1.0), inverseViewProjection);
    if (!all(isfinite(a)) || !all(isfinite(b)) || a.w <= 0.0 || b.w <= 0.0) return false;

    nearPoint = a.xyz / a.w;
    float3 farPoint = b.xyz / b.w;
    direction = farPoint - nearPoint;
    return all(isfinite(nearPoint)) && all(isfinite(farPoint)) && all(isfinite(direction)) && direction.z > 0.0;
}

bool backgroundReceivingPointAt(float3 nearPoint, float3 direction, float rearZ, out float2 world) {
    world = 0.0;
    float t = (rearZ - nearPoint.z) / direction.z;
    if (!isfinite(t) || t < 0.0 || t > 1.0) return false;

    world = (nearPoint + direction * t).xy;
    return all(isfinite(world));
}
