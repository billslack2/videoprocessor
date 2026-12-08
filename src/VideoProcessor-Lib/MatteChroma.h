#pragma once

// Native samplers normalize Cb/Cr to ten-bit codes centered on 512.
// Three eight-bit code steps accommodate small offsets around neutral.
// Count signed components separately so alternating chroma noise alone
// cannot turn a neutral matte into a field of picture color.
struct MatteChromaVotes
{
    int bluePositive = 0, blueNegative = 0;
    int redPositive = 0, redNegative = 0;

    void Add(int u, int v)
    {
        bluePositive += u > 524;
        blueNegative += u < 500;
        redPositive += v > 524;
        redNegative += v < 500;
    }

    void AddSupport(const MatteChromaVotes& votes, int minimum)
    {
        bluePositive += votes.bluePositive >= minimum;
        blueNegative += votes.blueNegative >= minimum;
        redPositive += votes.redPositive >= minimum;
        redNegative += votes.redNegative >= minimum;
    }

    bool Supported(int minimum) const
    {
        return bluePositive >= minimum || blueNegative >= minimum ||
            redPositive >= minimum || redNegative >= minimum;
    }
};
