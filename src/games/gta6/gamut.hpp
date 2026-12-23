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

struct MatrixPair {
  std::array<float, 9> gamut_to_xyz;
  std::array<float, 9> m16_to_target;
};

// clang-format off
constexpr MatrixPair DISPLAYP3 = {
    .gamut_to_xyz = {
         0.4865709486f,  0.2656676932f,  0.1982172852f,
         0.2289745641f,  0.6917385218f,  0.0792869141f,
         0.0000000000f,  0.0451133819f,  1.0439443689f},
    .m16_to_target = {
         4.1835884542f, -3.1375010678f, -0.0460870202f,
        -0.8407750345f,  1.9652899148f, -0.1245149987f,
         0.0215301334f, -0.1181540487f,  1.0966239178f}};

constexpr MatrixPair BT2020 = {
    .gamut_to_xyz = {
         0.6369580483f,  0.1446169036f,  0.1688809752f,
         0.2627002120f,  0.6779980715f,  0.0593017165f,
         0.0000000000f,  0.0280726930f,  1.0609850577f},
    .m16_to_target = {
         2.9877756485f, -1.9804710838f, -0.0073043122f,
        -0.6001806626f,  1.7058694605f, -0.1056888925f,
         0.0013145744f, -0.0778274193f,  1.0765128450f}};
// clang-format on

struct DetectedEdid {
  MatrixPair matrices = BT2020;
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

  // Precompute D65-balanced target RGB -> XYZ and M16(D65) -> target RGB once on CPU.
  const auto invert_3x3 = [](const std::array<double, 9>& m) -> std::array<double, 9> {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[3], e = m[4], f = m[5];
    const double g = m[6], h = m[7], i = m[8];
    const double c00 = e * i - f * h;
    const double c01 = -(d * i - f * g);
    const double c02 = d * h - e * g;
    const double c10 = -(b * i - c * h);
    const double c11 = a * i - c * g;
    const double c12 = -(a * h - b * g);
    const double c20 = b * f - c * e;
    const double c21 = -(a * f - c * d);
    const double c22 = a * e - b * d;
    const double det = a * c00 + b * c01 + c * c02;
    const double inv_det = (det != 0.0) ? (1.0 / det) : 0.0;
    return {
        c00 * inv_det, c10 * inv_det, c20 * inv_det,
        c01 * inv_det, c11 * inv_det, c21 * inv_det,
        c02 * inv_det, c12 * inv_det, c22 * inv_det};
  };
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
  const std::array<double, 9> inv_primaries = invert_3x3(primaries);
  constexpr std::array<double, 3> D65_XYZ = {0.9504559271, 1.0000000001, 1.0890577507};
  const std::array<double, 3> scale = {
      inv_primaries[0] * D65_XYZ[0] + inv_primaries[1] * D65_XYZ[1] + inv_primaries[2] * D65_XYZ[2],
      inv_primaries[3] * D65_XYZ[0] + inv_primaries[4] * D65_XYZ[1] + inv_primaries[5] * D65_XYZ[2],
      inv_primaries[6] * D65_XYZ[0] + inv_primaries[7] * D65_XYZ[1] + inv_primaries[8] * D65_XYZ[2]};
  const std::array<double, 9> gamut_to_xyz = {
      primaries[0] * scale[0], primaries[1] * scale[1], primaries[2] * scale[2],
      primaries[3] * scale[0], primaries[4] * scale[1], primaries[5] * scale[2],
      primaries[6] * scale[0], primaries[7] * scale[1], primaries[8] * scale[2]};
  const std::array<double, 9> xyz_to_gamut = invert_3x3(gamut_to_xyz);
  constexpr std::array<double, 9> M16_D65_TO_XYZ_MAT = {
      1.8165134834, -1.0279230074, 0.1618655983,
      0.3780459210, 0.6316907313, -0.0097366501,
      -0.0154539437, -0.0346853793, 1.1391970711};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const int idx = row * 3 + col;
      result.matrices.gamut_to_xyz[idx] = static_cast<float>(gamut_to_xyz[idx]);
      result.matrices.m16_to_target[idx] = static_cast<float>(
          xyz_to_gamut[row * 3 + 0] * M16_D65_TO_XYZ_MAT[0 * 3 + col]
          + xyz_to_gamut[row * 3 + 1] * M16_D65_TO_XYZ_MAT[1 * 3 + col]
          + xyz_to_gamut[row * 3 + 2] * M16_D65_TO_XYZ_MAT[2 * 3 + col]);
    }
  }
  return result;
}

inline void WriteToShaderInjection(int gamut_target, const MatrixPair& edid_matrices, ShaderInjectData* data) {
  const MatrixPair* selected = &edid_matrices;
  switch (gamut_target) {
    case TONE_MAP_GAMUT_TARGET_DCI_P3: selected = &DISPLAYP3; break;
    case TONE_MAP_GAMUT_TARGET_BT2020: selected = &BT2020; break;
    default:                           break;
  }
  const auto& gamut_to_xyz = selected->gamut_to_xyz;
  const auto& m16_to_target = selected->m16_to_target;
  data->gamut_to_xyz_00 = gamut_to_xyz[0];
  data->gamut_to_xyz_01 = gamut_to_xyz[1];
  data->gamut_to_xyz_02 = gamut_to_xyz[2];
  data->gamut_to_xyz_10 = gamut_to_xyz[3];
  data->gamut_to_xyz_11 = gamut_to_xyz[4];
  data->gamut_to_xyz_12 = gamut_to_xyz[5];
  data->gamut_to_xyz_20 = gamut_to_xyz[6];
  data->gamut_to_xyz_21 = gamut_to_xyz[7];
  data->gamut_to_xyz_22 = gamut_to_xyz[8];
  data->m16_to_target_00 = m16_to_target[0];
  data->m16_to_target_01 = m16_to_target[1];
  data->m16_to_target_02 = m16_to_target[2];
  data->m16_to_target_10 = m16_to_target[3];
  data->m16_to_target_11 = m16_to_target[4];
  data->m16_to_target_12 = m16_to_target[5];
  data->m16_to_target_20 = m16_to_target[6];
  data->m16_to_target_21 = m16_to_target[7];
  data->m16_to_target_22 = m16_to_target[8];
}

}  // namespace gamut

#endif  // SRC_GAMES_GTA6_GAMUT_HPP_
