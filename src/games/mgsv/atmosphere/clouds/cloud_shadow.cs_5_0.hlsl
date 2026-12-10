// SPDX-License-Identifier: MIT

// Fills the cloud shadow map (cloud_shadow.hlsli) with the game's cloud
// march (cloud_march.hlsli) along the light that shades the ground, which is
// the sun draw's direction. The game holds that direction above the horizon
// when the sun or moon is low.
//
// The game's clouds have no place in the world: they are marched from a dome
// around the camera. A texel's light is taken through the clouds the camera
// would see toward the light if it stood at the texel's place, so the shadow
// around the camera is that of the clouds seen in front of the sun.

#include "./cloud_march.hlsli"
#include "./cloud_shadow.hlsli"

// From the cloud draw. The start of cPSScene, down to the eye position.
cbuffer CloudDrawScene : register(b0) {
  float4x4 scene_matrices[5];
  float4 m_eyepos;
}

// cPSMaterial.
cbuffer CloudDrawMaterial : register(b1) {
  float4 cloud_materials[8];
}

// The start of cPSObject by rows. [4] to [6]: the dome's size on each axis
// (x, y, z of the three rows in turn).
cbuffer CloudDrawObject : register(b2) {
  float4 object_rows[7];
}

// From the sun draw: the start of cPSScene, whose m_view takes view space to
// the world, and the direction toward the light in view space.
cbuffer SunDrawScene : register(b3) {
  float4x4 sun_projection_view;
  float4x4 sun_projection;
  float4x4 sun_view;
}

cbuffer SunDrawLight : register(b4) {
  float4 sun_toward_light;
}

// The cloud draw's inLowEnergyTexture and inPotentialTexture.
Texture2D<float4> low_energy_noise : register(t0);
Texture2D<float4> potential_noise : register(t1);
SamplerState linear_wrap : register(s0);
RWTexture2D<float> cloud_shadow : register(u0);

// The share of the light a cloud takes from the beam that still reaches the
// ground, scattered: what a thick cloud passes of the light on it.
static const float SCATTERED_SHARE = 0.35;

[numthreads(8, 8, 1)]
void main(uint3 id: SV_DispatchThreadID) {
  float3 toward_light = mul(float4(sun_toward_light.xyz, 0.0), sun_view).xyz;
  // No light from above, no cloud, another repeat than the map's, or copies
  // no draw has filled yet (zeros).
  if (toward_light.y <= 0.0 || cloud_materials[1].w <= 0.0 || abs(cloud_materials[3].w - CLOUD_SHADOW_NOISE_SCALE) > 0.001) {
    cloud_shadow[id.xy] = 1.0;
    return;
  }
  toward_light = normalize(toward_light);
  // From the dome's center to its surface along the light.
  const float3 dome = float3(object_rows[4].x, object_rows[5].y, object_rows[6].z);
  const float3 to_dome = toward_light / length(toward_light / dome);
  const float2 passed = (float2(id.xy) + 0.5) / CLOUD_SHADOW_TEXELS * CLOUD_SHADOW_REPEAT;
  const float3 place = float3(passed.x, m_eyepos.y, passed.y) + to_dome;
  // The dome's vertex alpha is 1 above 20.5 degrees, and the light that
  // shades the ground is held at 26 degrees or more.
  cloud_shadow[id.xy] = lerp(SCATTERED_SHARE, 1.0, CloudMarch(low_energy_noise, potential_noise, linear_wrap, cloud_materials, place, toward_light, 1.0).y);
}
