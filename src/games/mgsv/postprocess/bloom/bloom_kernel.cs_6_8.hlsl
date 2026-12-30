// SPDX-License-Identifier: MIT

#include "bloom_fft_common.hlsli"

// Two-stage GPU wave-optics PSF builder on the periodic 512x512 FFT grid
// (zero outside r >= 62 so circular wrap-around is zero with 64-texel mirror
// padding).
//   stage 0: circular or polygonal cinema iris aperture mask A(x, y).
//   stage 1: 15-wavelength spectral Fraunhofer diffraction (from fftshifted
//            |FFT2(A)|^2 in kernel_mono) plus a steep inverse-power halo,
//            tapered with a squared smoothstep so bright sources never show a
//            cutoff bubble.
// Normalization happens in frequency space by dividing by
// kernel_spectrum[0, 0].rgb (the exact discrete sum of each channel).

cbuffer BloomKernelConstants : register(b0) {
  float aspect_scale;
  uint stage;
  int iris_blades;
  float iris_radius;
  float iris_rotation_rad;
  float diffraction_mix;
  float halo_inner_radius;
  float halo_outer_radius;
  float halo_half_power;
  float halo_outer_share;
  float taper_start;
  float inv_veil_sum;
  float iris_apodization;
  float3 kernel_padding;
}

Texture2D<float4> kernel_mono : register(t0);
SamplerState linear_clamp : register(s1);
RWTexture2D<float4> kernel_spatial : register(u0);

static const float3 WAVELENGTH_RGB[15] = {
    float3(0.012989f, 0.000000f, 0.121077f),  // 420.00 nm
    float3(0.027825f, 0.000000f, 0.317203f),  // 438.57 nm
    float3(0.005236f, 0.000000f, 0.316350f),  // 457.14 nm
    float3(0.000000f, 0.020173f, 0.182102f),  // 475.71 nm
    float3(0.000000f, 0.077671f, 0.058564f),  // 494.29 nm
    float3(0.000000f, 0.165398f, 0.004703f),  // 512.86 nm
    float3(0.000000f, 0.240037f, 0.000000f),  // 531.43 nm
    float3(0.000000f, 0.232851f, 0.000000f),  // 550.00 nm
    float3(0.101147f, 0.172507f, 0.000000f),  // 568.57 nm
    float3(0.212973f, 0.084787f, 0.000000f),  // 587.14 nm
    float3(0.265096f, 0.006577f, 0.000000f),  // 605.71 nm
    float3(0.212319f, 0.000000f, 0.000000f),  // 624.29 nm
    float3(0.112631f, 0.000000f, 0.000000f),  // 642.86 nm
    float3(0.040212f, 0.000000f, 0.000000f),  // 661.43 nm
    float3(0.009573f, 0.000000f, 0.000000f),  // 680.00 nm
};

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= BLOOM_FFT_SIZE || id.y >= BLOOM_FFT_SIZE) return;

  if (stage == 0u) {
    const float2 p = float2(id.xy) - 256.0f;
    float sdf;
    if (iris_blades >= 3) {
      const float sides = float(iris_blades);
      const float apothem = iris_radius * cos(BLOOM_PI / sides);
      sdf = -1.0e9f;
      [loop] for (int k = 0; k < iris_blades; ++k) {
        const float angle = iris_rotation_rad + float(k) * (2.0f * BLOOM_PI / sides);
        float s;
        float c;
        sincos(angle, s, c);
        sdf = max(sdf, dot(p, float2(c, s)) - apothem);
      }
      sdf = max(sdf, length(p) - iris_radius * 1.02f);
    } else {
      sdf = length(p) - iris_radius;
    }
    const float transmission = 1.0f - smoothstep(-0.5f, 0.5f, sdf);
    const float r_norm_sq = dot(p, p) / max(iris_radius * iris_radius, 1.0f);
    const float apod = exp(-max(iris_apodization, 0.0f) * r_norm_sq);
    kernel_spatial[id.xy] = float4(transmission * apod, 0.0f, 0.0f, 0.0f);
    return;
  }

  const float dx = (id.x <= 256u) ? float(id.x) : float(int(id.x) - int(BLOOM_FFT_SIZE));
  const float dy = (id.y <= 256u) ? float(id.y) : float(int(id.y) - int(BLOOM_FFT_SIZE));
  const float2 p = float2(dx * aspect_scale, dy);
  const float r = length(p);
  if (r >= 62.0f) {
    kernel_spatial[id.xy] = 0.0f;
    return;
  }

  // Parseval normalization from the DC peak of |FFT2(A)|^2 at (256, 256).
  const float peak_mono = max(kernel_mono.Load(int3(256, 256, 0)).r, 1.0e-8f);
  const float inv_mono_sum = rcp(float(BLOOM_FFT_SIZE * BLOOM_FFT_SIZE) * sqrt(peak_mono));

  float3 psf_diff = 0.0f;
  [unroll] for (uint k = 0u; k < 15u; ++k) {
    const float wl = 420.0f + float(k) * (260.0f / 14.0f);
    const float scale = 550.0f / wl;
    const float2 uv = (float2(256.5f, 256.5f) + p * scale) * (1.0f / float(BLOOM_FFT_SIZE));
    const float mono = kernel_mono.SampleLevel(linear_clamp, uv, 0.0f).r;
    psf_diff += mono * (scale * scale * inv_mono_sum) * WAVELENGTH_RGB[k];
  }

  const float r_m1 = r / max(halo_inner_radius, 0.1f);
  const float r_m2 = r / max(halo_outer_radius, 0.1f);
  const float veil = (1.0f - halo_outer_share) * pow(1.0f + r_m1 * r_m1, -halo_half_power)
                     + halo_outer_share * pow(1.0f + r_m2 * r_m2, -halo_half_power);

  const float w_lin = 1.0f - smoothstep(min(taper_start, 61.0f), 62.0f, r);
  const float window = w_lin * w_lin;

  const float3 combined = (diffraction_mix * psf_diff + (1.0f - diffraction_mix) * veil * inv_veil_sum) * window;
  kernel_spatial[id.xy] = float4(all(isfinite(combined)) ? max(0.0f, combined) : 0.0f, 0.0f);
}
