float3 SanitizeHdr(float3 c) {
    return any(isnan(c)) || any(isinf(c)) ? float3(0.0) : clamp(c, 0.0, 65000.0);
}
