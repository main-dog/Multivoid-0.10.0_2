// coop/props/snapshot_census.cpp -- see header.

#include "coop/props/snapshot_census.h"
#include "coop/props/snapshot_census_wire.h"

#include "ue_wrap/actors/prop.h"         // IsChipPile
#include "ue_wrap/core/object_index.h"   // InstancesWhere (RAW-074)
#include "ue_wrap/core/reflection.h"   // NumObjects / ObjectAt / IsLive / ClassNameOf
#include "ue_wrap/core/log.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace coop::snapshot_census {

namespace R = ue_wrap::reflection;

namespace {

// CLIENT-side: host live count per chipPile class, for the bracket in progress.
std::unordered_map<std::wstring, uint32_t> g_hostCensus;
bool g_have = false;

}  // namespace

int BuildHostTail(std::vector<uint8_t>& outTail, int budgetBytes) {
    // INDEPENDENT of the expression path: a raw GUObjectArray walk sees every live actor whether or
    // not it is in the Prop Element registry. The 11:16 root was untracked piles MISSING from the
    // registry -> never expressed; they are still counted here. IsTrashActor is a cheap class-hierarchy
    // test (no per-object string alloc); ClassNameOf runs only for the actual piles and clumps.
    std::unordered_map<std::wstring, uint32_t> byClass;
    if (ue_wrap::object_index::IsSeeded()) {
        std::vector<void*> trashObjs;
        auto isTrashCls = [](void* cls, void*) -> bool {
            return ue_wrap::prop::IsTrashClassName(R::ToString(R::NameOf(cls)),
                                                   &ue_wrap::object_index::ClassByName);
        };
        ue_wrap::object_index::InstancesWhere(isTrashCls, nullptr, trashObjs);
        for (void* o : trashObjs) {
            if (!o || !R::IsLive(o)) continue;
            if (!ue_wrap::prop::IsTrashActor(o)) continue;
            ++byClass[R::ClassNameOf(o)];
        }
    } else {
        const int32_t n = R::NumObjects();
        for (int32_t i = 0; i < n; ++i) {
            void* o = R::ObjectAt(i);
            if (!o || !R::IsLive(o)) continue;
            if (!ue_wrap::prop::IsTrashActor(o)) continue;   // both resting forms are in the sweep's universe
            ++byClass[R::ClassNameOf(o)];
        }
    }

    // Order by count DESC so the MASS classes (the only ones a wipe is catastrophic for) always
    // make the byte budget; only tiny classes can be omitted (and the >50% valve still covers them).
    std::vector<std::pair<std::wstring, uint32_t>> ranked(byClass.begin(), byClass.end());
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& l, const auto& r) { return l.second > r.second; });

    int emitted = 0, omitted = 0;
    uint32_t omittedTopCount = 0;
    std::wstring omittedTopCls;
    EncodeCompactTail(ranked, budgetBytes, outTail, emitted, omitted, omittedTopCount, omittedTopCls);

    if (omitted > 0) {
        UE_LOGW("snapshot_census: emitted %d class(es), OMITTED %d small class(es) over the %d-byte "
                "budget (top omitted: %u x '%ls') -- the >50%% valve still backstops the omitted tail",
                emitted, omitted, budgetBytes, omittedTopCount, omittedTopCls.c_str());
    }
    UE_LOGI("snapshot_census: host completeness census built -- %d chipPile class(es) total, %d emitted "
            "on the wire (%zu/%d bytes, compact; top: %u x '%ls')",
            static_cast<int>(ranked.size()), emitted, outTail.size(), budgetBytes,
            ranked.empty() ? 0u : ranked.front().second,
            ranked.empty() ? L"(none)" : ranked.front().first.c_str());
    return emitted;
}

void SetFromWire(const uint8_t* tail, size_t len) {
    g_hostCensus.clear();
    g_have = false;
    const char* truncReason = nullptr;
    if (!DecodeTail(tail, len, g_hostCensus, &truncReason) && truncReason) {
        UE_LOGW("snapshot_census: truncated tail (%s) -- ignoring rest", truncReason);
    }
    g_have = !g_hostCensus.empty();
    if (g_have) {
        uint32_t top = 0;
        std::wstring topCls;
        for (const auto& [c, v] : g_hostCensus) if (v > top) { top = v; topCls = c; }
        UE_LOGI("snapshot_census: client received host completeness census -- %zu class(es) (top: %u x '%ls')",
                g_hostCensus.size(), top, topCls.c_str());
    }
}

void Reset() {
    g_hostCensus.clear();
    g_have = false;
}

int HostCountForClass(const std::wstring& cls) {
    auto it = g_hostCensus.find(cls);
    return (it == g_hostCensus.end()) ? -1 : static_cast<int>(it->second);
}

bool HasCensus() { return g_have; }

}  // namespace coop::snapshot_census
