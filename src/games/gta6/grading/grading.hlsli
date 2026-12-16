#ifndef SRC_GAMES_GTA6_GRADING_GRADING_HLSLI_
#define SRC_GAMES_GTA6_GRADING_GRADING_HLSLI_

#include "../quasilog.hlsli"

// Grading parameter buffer. Values per adjustment set or per look LUT are
// arrays of 16, one entry every 16 bytes.
static const uint GRADE_WEIGHTS = 0;                   // float: weight of each adjustment set or look LUT
static const uint GRADE_INPUT_WEIGHT = 256;            // float: weight of the ungraded input
static const uint GRADE_OFFSET = 272;                  // float3 per set
static const uint GRADE_CONTRAST = 528;                // float3 per set, around 0.5
static const uint GRADE_MIDTONE_TINT = 784;            // float4 per set: color, highlight range
static const uint GRADE_SHADOW_TINT = 1040;            // float4 per set: color, shadow range
static const uint GRADE_GAMMA = 1296;                  // float per set
static const uint GRADE_SATURATION = 1552;             // float per set
static const uint GRADE_FADE = 1808;                   // float4: color, amount
static const uint GRADE_LUT_SIZE = 1824;               // float 1 / (size - 1), uint size
static const uint GRADE_USE_LOG_CORRECTION = 1832;     // uint
static const uint GRADE_USE_LINEAR_CORRECTION = 1836;  // uint
static const uint GRADE_LINEAR_CORRECTION = 1840;      // shadow, midtone and highlight zones, then ranges
static const uint GRADE_LOG_CORRECTION = 2144;         // same layout, on log codes
static const uint GRADE_LUT_REMAP = 2448;              // float2 per look LUT: scale, bias

// Luma weights of the grading passes. Close to BT.709, but not the same.
static const float3 GRADE_LUMA_WEIGHTS = float3(0.2125f, 0.7154f, 0.0721f);

#endif  // SRC_GAMES_GTA6_GRADING_GRADING_HLSLI_
