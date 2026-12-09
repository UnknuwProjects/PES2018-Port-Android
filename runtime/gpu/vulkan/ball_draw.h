#pragma once
// Which draw is the match ball, for the ball-size cheat and frame
// generation's ball placement. Still unproven in this title: the vertex
// shaders are PES 2017's, and on device (beta-6d352fd, three match
// processes) no draw ever matched the tuple below -- the colour shader
// never appeared at all, and the depth shader's only draw in range was
// 2880 indices, once a process as the match got going. 2880 is not a
// ball model: every ball on the disc (common/render/model/ball/*/ball.model
// in dt15, all 48 read out) is a single mesh at one of the counts below,
// with no LOD or shadow twin in the file, and no model in dt12/dt15/
// dt33/dt35 has a 2880 index run. Scaling that draw would grow a
// depth-only mesh of unknown identity while the colour ball stayed
// put, so it is left alone. Until a run names the real tuple, the
// renderer logs candidate draws (either shader at any count, or any
// shader at a ball count) once each; the cheat and frame generation's
// ball placement stay inert rather than guess.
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

    inline bool IsBallIndexCount(uint32_t indexCount)
    {
        for (const uint32_t count : kIndexCounts)
            if (count == indexCount) return true;
        return false;
    }

    inline bool IsBallDraw(uint64_t vertexShader, uint32_t indexCount)
    {
        return IsBallVertexShader(vertexShader) && IsBallIndexCount(indexCount);
    }
}
