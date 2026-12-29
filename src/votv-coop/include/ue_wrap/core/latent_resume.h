#pragma once
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include <cstring>

namespace ue_wrap {
// Blueprint Delay encodes (duration, FLatentActionInfo{linkage, UUID, callback, self}).
// Require the entire identifying sequence and a unique, in-bounds resume target.
inline int32_t LatentResume(void* fn, float seconds, int32_t uuid) {
    if (!fn) return -1;
    const auto* base = static_cast<const uint8_t*>(fn);
    const auto* s = *reinterpret_cast<const uint8_t* const*>(base + profile::off::UStruct_Script);
    const int32_t n = *reinterpret_cast<const int32_t*>(base + profile::off::UStruct_ScriptNum);
    if (!s || n < 33) return -1;
    const auto name = reflection::NameOf(fn);
    int32_t result = -1;
    for (int32_t i = 0; i <= n - 33; ++i) {
        // FloatConst, StructConst (pointer + length), SkipOffsetConst, IntConst, NameConst.
        const auto* p = s + i;
        if (p[0] != 0x1e || p[5] != 0x2f || p[18] != 0x5b || p[23] != 0x1d || p[28] != 0x21 ||
            std::memcmp(p + 1, &seconds, 4) || std::memcmp(p + 24, &uuid, 4) ||
            std::memcmp(p + 29, &name.ComparisonIndex, 4)) continue;
        int32_t target;
        std::memcpy(&target, p + 19, sizeof(target));
        if (target < 0 || target >= n || result >= 0) return -1;
        result = target;
    }
    return result;
}
}
