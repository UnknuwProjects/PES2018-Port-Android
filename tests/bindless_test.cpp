// The bindless descriptor table's entry lifetime (bindless_table.h), the
// pooled sets' write plan (descriptor_reuse.h), and what the translator
// emits for each form: a fabricated pixel program fetching a 2D texture at
// slot 5 and a cube at slot 7, checked word by word in the SPIR-V. The
// table form must declare runtime arrays at the bindings of their kinds,
// index them by the pushed per-slot index, and say SPIR-V 1.3 with
// SPV_EXT_descriptor_indexing; the pooled form must stay exactly as it was.
#include "../runtime/gpu/vulkan/bindless_table.h"
#include "../runtime/gpu/vulkan/descriptor_reuse.h"
#include "../runtime/gpu/vulkan/shader_translator.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                     \
    do                                                                  \
    {                                                                   \
        if (!(cond))                                                    \
        {                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        }                                                               \
    } while (0)

static void Table()
{
    using vk::descriptors::BindlessTable;
    BindlessTable table;
    table.Reset(4);   // the fallback at zero and three entries
    CHECK(table.Allocate(0, 120) == 1);
    CHECK(table.Allocate(0, 120) == 2);
    CHECK(table.Allocate(0, 120) == 3);
    CHECK(table.Allocate(0, 120) == 0);        // full: the fallback, not a rewrite
    CHECK(table.Refused() == 1);
    table.Retire(0, 10);                       // the fallback is never retired
    CHECK(table.Retired() == 0);
    table.Retire(2, 10);
    CHECK(table.Allocate(50, 120) == 0);       // still in its grace
    CHECK(table.Allocate(129, 120) == 0);
    CHECK(table.Allocate(130, 120) == 2);      // past it: reused
    CHECK(table.Reused() == 1);
    table.Retire(1, 200);
    table.Retire(3, 210);
    CHECK(table.Allocate(320, 120) == 1);      // oldest first
    CHECK(table.Allocate(320, 120) == 0);      // 3 is younger than its grace
    CHECK(table.Allocate(330, 120) == 3);
    table.Reset(2);
    CHECK(table.Allocate(0, 120) == 1);
    CHECK(table.Allocate(0, 120) == 0);
}

static void WritePlan()
{
    using vk::descriptors::NextStale;
    using vk::descriptors::PlanWrites;
    // Partially bound: only the declared slots are written, whatever is stale.
    auto plan = PlanWrites(0x5, 0xF, 0x2, true);
    CHECK(plan.write == 0x5);
    CHECK(NextStale(0x2, plan, 0x5, 0x1) == 0x3);
    // Not partially bound and never filled: every slot once.
    plan = PlanWrites(0x5, 0, 0, false);
    CHECK(plan.write == ~0u && plan.written == ~0u);
    // Filled before: declared and stale.
    plan = PlanWrites(0x5, ~0u, 0x2, false);
    CHECK(plan.write == 0x7);
}

struct Module
{
    uint32_t version = 0;
    std::set<uint32_t> capabilities;
    std::set<uint32_t> bindings;        // Binding decorations
    std::set<uint32_t> descriptorSets;  // DescriptorSet decorations
    std::set<uint32_t> memberOffsets;   // MemberDecorate Offset operands
    std::string extensions;
    uint32_t runtimeArrays = 0;
    uint32_t nonUniform = 0;
};

static Module Parse(const std::vector<uint32_t>& spirv)
{
    Module out;
    CHECK(spirv.size() > 5 && spirv[0] == 0x07230203u);
    if (spirv.size() <= 5) return out;
    out.version = spirv[1];
    for (size_t i = 5; i < spirv.size();)
    {
        const uint32_t op = spirv[i] & 0xFFFF, length = spirv[i] >> 16;
        CHECK(length && i + length <= spirv.size());
        if (!length || i + length > spirv.size()) break;
        const uint32_t* w = &spirv[i];
        switch (op)
        {
        case 10:   // OpExtension
            out.extensions.append(reinterpret_cast<const char*>(w + 1),
                                  (length - 1) * 4);
            break;
        case 17:   // OpCapability
            out.capabilities.insert(w[1]);
            break;
        case 29:   // OpTypeRuntimeArray
            out.runtimeArrays++;
            break;
        case 71:   // OpDecorate
            if (w[2] == 33) out.bindings.insert(w[3]);
            if (w[2] == 34) out.descriptorSets.insert(w[3]);
            if (w[2] == 5300) out.nonUniform++;
            break;
        case 72:   // OpMemberDecorate
            if (w[3] == 35) out.memberOffsets.insert(w[4]);
            break;
        default:
            break;
        }
        i += length;
    }
    return out;
}

static void Translator()
{
    // ExecEnd at instruction 1, two fetches: slot 5 as 2D, slot 7 as cube.
    std::vector<uint32_t> program = {
        1u | (2u << 12) | (5u << 16), 2u << 12, 0,              // control flow
        1u | (1u << 12) | (5u << 20), 0x688u | (1u << 28), 1u << 14,
        1u | (2u << 12) | (7u << 20), 0x688u | (1u << 28), 3u << 14,
    };

    const auto pooled = shader::Translate(shader::Type::Pixel, program.data(),
                                          program.size(), 1, false);
    CHECK(pooled.ok);
    CHECK(!pooled.bindless);
    CHECK(pooled.textureMask == ((1u << 5) | (1u << 7)));
    CHECK(pooled.textureKinds[5] == 0 && pooled.textureKinds[7] == 1);
    const Module plain = Parse(pooled.spirv);
    CHECK(plain.version == 0x00010000u);
    CHECK(plain.runtimeArrays == 0);
    CHECK(plain.nonUniform == 0);
    CHECK(plain.bindings.count(5) && plain.bindings.count(7));
    CHECK(plain.memberOffsets.count(40));        // the scaled factors end it
    CHECK(!plain.memberOffsets.count(44));

    const auto table = shader::Translate(shader::Type::Pixel, program.data(),
                                         program.size(), 1, true);
    CHECK(table.ok);
    CHECK(table.bindless);
    CHECK(table.textureMask == pooled.textureMask);
    const Module bindless = Parse(table.spirv);
    CHECK(bindless.version == 0x00010300u);
    CHECK(bindless.extensions.find("SPV_EXT_descriptor_indexing") != std::string::npos);
    CHECK(bindless.capabilities.count(5301));    // ShaderNonUniform
    CHECK(bindless.capabilities.count(5302));    // RuntimeDescriptorArray
    CHECK(bindless.capabilities.count(5307));    // SampledImageArrayNonUniformIndexing
    CHECK(bindless.runtimeArrays == 2);          // one array per kind sampled
    CHECK(bindless.bindings.count(0) && bindless.bindings.count(1));
    CHECK(!bindless.bindings.count(5) && !bindless.bindings.count(7));
    CHECK(bindless.descriptorSets.count(1));
    CHECK(bindless.nonUniform >= 4);             // chain and load, per fetch
    CHECK(bindless.memberOffsets.count(44 + 4 * 5));
    CHECK(bindless.memberOffsets.count(44 + 4 * 7));
    CHECK(bindless.memberOffsets.count(44 + 4 * 31));
}

int main()
{
    Table();
    WritePlan();
    Translator();
    if (failures) std::printf("%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
