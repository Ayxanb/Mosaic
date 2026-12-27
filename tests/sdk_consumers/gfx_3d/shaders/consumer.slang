/* Smallest vertex and fragment pair, with no resource bindings. */

struct Varyings {
  float4 position : SV_Position;
};

[shader("vertex")]
Varyings vertexMain(uint vertex : SV_VertexID) {
  Varyings output;
  output.position = float4(float(vertex & 1u), float(vertex >> 1u), 0.0, 1.0);
  return output;
}

[shader("fragment")]
float4 fragmentMain(Varyings input) : SV_Target0 {
  return float4(1.0, 1.0, 1.0, 1.0);
}
