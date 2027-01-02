/*
 * Copyright (C) 2026 Musa Haji
 * SPDX-License-Identifier: MIT
 */

#ifndef RENODX_GAMES_MGSV_RECONSTRUCTION_DXBC_HPP_
#define RENODX_GAMES_MGSV_RECONSTRUCTION_DXBC_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "../../../../external/reshade/deps/d3d12/include/directx/D3D12TokenizedProgramFormat.hpp"

namespace mgsv::reconstruction::dxbc {

inline constexpr uint32_t DXBC_FOURCC = 0x43425844u;
inline constexpr uint32_t SHDR_FOURCC = 0x52444853u;
inline constexpr uint32_t SHEX_FOURCC = 0x58454853u;

struct Operand {
  uint32_t token = 0u;
  D3D10_SB_OPERAND_TYPE type = D3D10_SB_OPERAND_TYPE_TEMP;
  uint32_t index = 0u;
  bool direct = false;
};

inline uint32_t ReadWord(const void* code, size_t index) {
  uint32_t word = 0u;
  std::memcpy(&word, static_cast<const uint8_t*>(code) + (index * sizeof(word)), sizeof(word));
  return word;
}

inline std::optional<Operand> ReadOperand(const void* code, size_t* cursor, size_t end) {
  if (*cursor >= end) return std::nullopt;
  const auto operand_token = ReadWord(code, (*cursor)++);
  Operand result = {
      .token = operand_token,
      .type = DECODE_D3D10_SB_OPERAND_TYPE(operand_token),
  };
  for (auto extension = operand_token; DECODE_IS_D3D10_SB_OPERAND_EXTENDED(extension) != 0u;) {
    if (*cursor >= end) return std::nullopt;
    extension = ReadWord(code, (*cursor)++);
  }
  const auto dimensions = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(operand_token);
  for (uint32_t dim = 0u; dim < dimensions; ++dim) {
    // Each index has three representation bits, starting at bit 22. Reject
    // relative or non-32-bit forms so nested operands are never misread.
    const auto representation = (operand_token >> (22u + (3u * dim))) & 7u;
    if (representation != D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || *cursor >= end) return std::nullopt;
    const auto value = ReadWord(code, (*cursor)++);
    if (dimensions == D3D10_SB_OPERAND_INDEX_1D) {
      result.index = value;
      result.direct = true;
    }
  }
  if (result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64) {
    const auto components = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(operand_token);
    if (components != D3D10_SB_OPERAND_1_COMPONENT && components != D3D10_SB_OPERAND_4_COMPONENT) return std::nullopt;
    const size_t literals = (components == D3D10_SB_OPERAND_1_COMPONENT ? 1u : 4u)
                            * (result.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE64 ? 2u : 1u);
    if (literals > end - *cursor) return std::nullopt;
    *cursor += literals;
  }
  return result;
}

template <typename Visitor>
inline bool ForEachInstruction(const void* code, size_t code_size, Visitor&& visitor) {
  // Old DXBC debug chunks can end mid-word, so only the instruction chunk must
  // be word-aligned. Requiring that of the whole blob rejects game shaders.
  if (code == nullptr || code_size < 32u) return false;
  const size_t words = code_size / sizeof(uint32_t);
  const auto chunk_count = ReadWord(code, 7u);
  if (ReadWord(code, 0u) != DXBC_FOURCC || ReadWord(code, 6u) != code_size || chunk_count > words - 8u) return false;

  for (size_t chunk = 0u; chunk < chunk_count; ++chunk) {
    const auto byte_offset = ReadWord(code, 8u + chunk);
    if ((byte_offset % sizeof(uint32_t)) != 0u || byte_offset / sizeof(uint32_t) > words - 2u) return false;
    const size_t start = byte_offset / sizeof(uint32_t);
    const auto fourcc = ReadWord(code, start);
    if (fourcc != SHDR_FOURCC && fourcc != SHEX_FOURCC) continue;
    const auto byte_size = ReadWord(code, start + 1u);
    if ((byte_size % sizeof(uint32_t)) != 0u || byte_size < 8u || byte_size / sizeof(uint32_t) > words - start - 2u) return false;
    const auto program_words = ReadWord(code, start + 3u);
    if (program_words < 2u || program_words > byte_size / sizeof(uint32_t)) return false;
    const size_t program_end = start + 2u + program_words;
    for (size_t instruction = start + 4u; instruction < program_end;) {
      const auto token = ReadWord(code, instruction);
      const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
      size_t length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
      if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) {
        if (instruction + 1u >= program_end) return false;
        length = ReadWord(code, instruction + 1u);
        if (length < 2u) return false;
      }
      if (length == 0u || length > program_end - instruction) return false;
      const size_t end = instruction + length;
      if (!visitor(opcode, token, instruction, end)) return false;
      instruction = end;
    }
    return true;
  }
  return false;
}

}  // namespace mgsv::reconstruction::dxbc

#endif  // RENODX_GAMES_MGSV_RECONSTRUCTION_DXBC_HPP_
