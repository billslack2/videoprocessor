#pragma once
#include "AnalysisLumaSource.h"

// Internal contract shared by the scalar and separately compiled AVX2 readers.
namespace AnalysisRow
{
struct RgbCoefficients
{
    int32_t yR, yG, yB;
    int32_t cbR, cbG, cbB;
    int32_t crR, crG, crB;
};

constexpr RgbCoefficients BT709_R10 = {222927, 749942, 75707,   -122880, -413378,
                                       536258, 536258, -487086, -49172};
constexpr RgbCoefficients BT709_R210 = {217951, 733202, 74017,   -120138, -404150,
                                        524288, 524288, -476214, -48074};
constexpr RgbCoefficients BT2020_R10 = {275461, 710935, 62181,   -149755, -386503,
                                        536258, 536258, -493128, -43130};
constexpr RgbCoefficients BT2020_R210 = {269312, 695065, 60793,   -146413, -377875,
                                         524288, 524288, -482120, -42168};

// Full-range RGB uses Q16. The limited-range tables above use Q20.
constexpr RgbCoefficients BT709_FULL = {13933, 46871, 4732, -7508, -25259, 32768, 32768, -29763, -3005};
constexpr RgbCoefficients BT2020_FULL = {17218, 44444, 3886, -9147, -23621, 32768, 32768, -30134, -2634};

// Requires a validated step-two row and CpuFeatures::SupportsAvx2Kernels().
// Returns the completed prefix. The caller handles tails and unsupported layouts.
int SamplePairsAvx2(const AnalysisLumaSource &source, int y, int x, AnalysisLumaSample *samples, int count);
} // namespace AnalysisRow
