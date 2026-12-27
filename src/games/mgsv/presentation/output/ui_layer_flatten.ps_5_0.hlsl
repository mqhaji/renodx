// Blends a UI layer into its image (presentation/output/ui_layer.hpp) with
// dual-source blending: the layer's color is added, and the image is scaled by
// the layer's alpha, the share of the image left visible, times its tint.
Texture2D<float4> ui_layer : register(t0);
Texture2D<float4> ui_tint : register(t1);

void main(float4 position: SV_Position, out float4 color: SV_Target0, out float4 image_scale: SV_Target1) {
  const int3 pixel = int3(int2(position.xy), 0);
  color = ui_layer.Load(pixel);
  image_scale = color.a * ui_tint.Load(pixel);
}
