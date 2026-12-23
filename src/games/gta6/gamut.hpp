#ifndef SRC_GAMES_GTA6_GAMUT_HPP_
#define SRC_GAMES_GTA6_GAMUT_HPP_

/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#include <dxgi1_6.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "./shared.h"

namespace gamut {

using Matrix = std::array<float, 9>;

// clang-format off
constexpr Matrix DISPLAYP3 = {
     0.4865709486f,  0.2656676932f,  0.1982172852f,
     0.2289745641f,  0.6917385218f,  0.0792869141f,
     0.0000000000f,  0.0451133819f,  1.0439443689f};

constexpr Matrix BT2020 = {
     0.6369580483f,  0.1446169036f,  0.1688809752f,
     0.2627002120f,  0.6779980715f,  0.0593017165f,
     0.0000000000f,  0.0280726930f,  1.0609850577f};
// clang-format on

struct DetectedEdid {
  Matrix gamut_to_xyz = BT2020;
  float red_xy[2] = {};
  float green_xy[2] = {};
  float blue_xy[2] = {};
  bool valid = false;
};

inline DetectedEdid DetectFromOutputDesc(const DXGI_OUTPUT_DESC1& desc) {
  const auto& r = desc.RedPrimary;
  const auto& g = desc.GreenPrimary;
  const auto& b = desc.BluePrimary;
  const auto is_valid_xy = [](const float (&xy)[2]) {
    return std::isfinite(xy[0]) && std::isfinite(xy[1])
           && xy[0] > 0.f && xy[0] < 1.f
           && xy[1] > 0.f && xy[1] < 1.f
           && (xy[0] + xy[1]) < 1.f;
  };
  if (!is_valid_xy(r) || !is_valid_xy(g) || !is_valid_xy(b)
      || r[0] <= 0.5f || r[1] <= 0.2f
      || g[1] <= 0.5f
      || b[0] >= 0.25f || b[1] <= 0.01f || b[1] >= 0.2f) {
    return {};
  }
  const float area = 0.5f * std::fabs((g[0] - r[0]) * (b[1] - r[1]) - (b[0] - r[0]) * (g[1] - r[1]));
  if (area <= 0.05f) {
    return {};
  }

  // Clamp to the BT.2020 triangle so Auto (EDID) never produces out-of-gamut output values.
  const auto clamp_xy_to_bt2020 = [](const float (&xy)[2], float* out_x, float* out_y) {
    const float x = xy[0] / xy[1];
    const float y = 1.f;
    const float z = (1.f - xy[0] - xy[1]) / xy[1];
    const float cr = std::max(1.7166511880f * x - 0.3556707838f * y - 0.2533662814f * z, 0.f);
    const float cg = std::max(-0.6666843518f * x + 1.6164812366f * y + 0.0157685458f * z, 0.f);
    const float cb = std::max(0.0176398574f * x - 0.0427706133f * y + 0.9421031212f * z, 0.f);
    const float cx = 0.6369580483f * cr + 0.1446169036f * cg + 0.1688809752f * cb;
    const float cy = 0.2627002120f * cr + 0.6779980715f * cg + 0.0593017165f * cb;
    const float cz = 0.0280726930f * cg + 1.0609850577f * cb;
    const float sum = cx + cy + cz;
    *out_x = cx / sum;
    *out_y = cy / sum;
  };

  DetectedEdid result = {.valid = true};
  clamp_xy_to_bt2020(r, &result.red_xy[0], &result.red_xy[1]);
  clamp_xy_to_bt2020(g, &result.green_xy[0], &result.green_xy[1]);
  clamp_xy_to_bt2020(b, &result.blue_xy[0], &result.blue_xy[1]);

  // Precompute D65-balanced target RGB -> XYZ once on CPU.
  const std::array<double, 9> primaries = {
      result.red_xy[0] / static_cast<double>(result.red_xy[1]),
      result.green_xy[0] / static_cast<double>(result.green_xy[1]),
      result.blue_xy[0] / static_cast<double>(result.blue_xy[1]),
      1.0,
      1.0,
      1.0,
      (1.0 - result.red_xy[0] - result.red_xy[1]) / result.red_xy[1],
      (1.0 - result.green_xy[0] - result.green_xy[1]) / result.green_xy[1],
      (1.0 - result.blue_xy[0] - result.blue_xy[1]) / result.blue_xy[1]};
  const double xr = primaries[0], xg = primaries[1], xb = primaries[2];
  const double zr = primaries[6], zg = primaries[7], zb = primaries[8];
  const double c00 = zb - zg;
  const double c01 = zr - zb;
  const double c02 = zg - zr;
  const double c10 = xb * zg - xg * zb;
  const double c11 = xr * zb - xb * zr;
  const double c12 = xg * zr - xr * zg;
  const double c20 = xg - xb;
  const double c21 = xb - xr;
  const double c22 = xr - xg;
  const double det = xr * c00 + xg * c01 + xb * c02;
  const double inv_det = (det != 0.0) ? (1.0 / det) : 0.0;
  constexpr std::array<double, 3> D65_XYZ = {0.9504559271, 1.0000000001, 1.0890577507};
  const std::array<double, 3> scale = {
      (c00 * D65_XYZ[0] + c10 * D65_XYZ[1] + c20 * D65_XYZ[2]) * inv_det,
      (c01 * D65_XYZ[0] + c11 * D65_XYZ[1] + c21 * D65_XYZ[2]) * inv_det,
      (c02 * D65_XYZ[0] + c12 * D65_XYZ[1] + c22 * D65_XYZ[2]) * inv_det};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const int idx = row * 3 + col;
      result.gamut_to_xyz[idx] = static_cast<float>(primaries[idx] * scale[col]);
    }
  }
  return result;
}

inline void WriteToShaderInjection(int gamut_target, const Matrix& edid_gamut_to_xyz, ShaderInjectData* data) {
  const Matrix* selected = &edid_gamut_to_xyz;
  switch (gamut_target) {
    case TONE_MAP_GAMUT_TARGET_DCI_P3: selected = &DISPLAYP3; break;
    case TONE_MAP_GAMUT_TARGET_BT2020: selected = &BT2020; break;
    default:                           break;
  }
  const auto& gamut_to_xyz = *selected;
  data->gamut_to_xyz_00 = gamut_to_xyz[0];
  data->gamut_to_xyz_01 = gamut_to_xyz[1];
  data->gamut_to_xyz_02 = gamut_to_xyz[2];
  data->gamut_to_xyz_10 = gamut_to_xyz[3];
  data->gamut_to_xyz_11 = gamut_to_xyz[4];
  data->gamut_to_xyz_12 = gamut_to_xyz[5];
  data->gamut_to_xyz_20 = gamut_to_xyz[6];
  data->gamut_to_xyz_21 = gamut_to_xyz[7];
  data->gamut_to_xyz_22 = gamut_to_xyz[8];
}

}  // namespace gamut

#endif  // SRC_GAMES_GTA6_GAMUT_HPP_
