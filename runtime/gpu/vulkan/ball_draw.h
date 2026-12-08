#pragma once
// Which draw is the match ball, for the ball-size cheat and frame
// generation's ball placement. The vertex shaders are the ones PES 2017
// used -- both are in this title's shader seed and pipeline log -- but
// the mesh is not: PES 2017's ball was 4020 indices, and no draw in a
// PES 2018 match matches that count (frame generation reported the
// ball seen in 0 of 600 frames through whole matches, and the cheat
// changed nothing on device). The counts below are the index counts of
// the ball models on this title's disc (common/render/model/ball/*/ball.model
// in dt15: the index run of each model, read out of the files), so any
// ball the player picks is recognised, in the colour pass and in the
// depth/shadow pass alike. A draw with one of these shaders at another
// count is another mesh and is left alone.
#include <array>
#include <cstdint>

namespace vk::balldraw
{
    inline constexpr uint64_t kColourVertexShader = 0x5867DE0B52B6EFCEull;
    inline constexpr uint64_t kDepthVertexShader = 0xEA544757ADDA275Aull;

    // Index counts of the disc's ball models (ball000 3618, ball004 2322,
    // ball005 2736, ball009/012 2178, ball011/062 2970, ball013 4771,
    // ball014 3450, ball015 3666, ball016 3834, ball017/019/201/950-952
    // 2898, ball018 4038, ball060 2580, ball061/063 2682, ball064 2466,
    // ball103/104 3678, ball107-109 3762, ball202/207 2899, ball204-206
    // 3246, ball301 3882, ball401 3582, ball901-905 3334).
    inline constexpr std::array<uint32_t, 21> kIndexCounts{
        2178, 2322, 2466, 2580, 2682, 2736, 2898, 2899, 2970, 3246, 3334,
        3450, 3582, 3618, 3666, 3678, 3762, 3834, 3882, 4038, 4771,
    };

    inline bool IsBallVertexShader(uint64_t vertexShader)
    {
        return vertexShader == kColourVertexShader ||
               vertexShader == kDepthVertexShader;
    }

    inline bool IsBallDraw(uint64_t vertexShader, uint32_t indexCount)
    {
        if (!IsBallVertexShader(vertexShader)) return false;
        for (const uint32_t count : kIndexCounts)
            if (count == indexCount) return true;
        return false;
    }
}
