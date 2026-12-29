// ue_wrap/world/active_events.cpp -- see ue_wrap/world/active_events.h.

#include "ue_wrap/world/active_events.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/world/world_singleton.h"

namespace ue_wrap::active_events {
namespace {

namespace R = ue_wrap::reflection;

int32_t g_offActiveEvents = -1;  // mainGamemode_C::activeEvents (int refcount)
int32_t g_offSenders = -1;       // mainGamemode_C::activeEvents_senders (TArray<UObject*>)
bool g_resolveFailed = false;

// UE4 TArray<UObject*> header.
struct RawPtrArray {
    void**  Data;
    int32_t Num;
    int32_t Max;
};

bool Valid(const RawPtrArray& arr) {
    return arr.Num >= 0 && arr.Num <= arr.Max && arr.Num <= 4096 && (arr.Num == 0 || arr.Data);
}

bool Resolved() { return g_offActiveEvents >= 0 && g_offSenders >= 0; }

}  // namespace

bool EnsureResolved() {
    if (Resolved()) return true;
    if (g_resolveFailed) return false;
    void* cls = object_index::ClassByName(L"mainGamemode_C");
    if (!cls) return false;  // the world has not loaded it yet
    g_offActiveEvents = R::FindPropertyOffset(cls, L"activeEvents");
    g_offSenders = R::FindPropertyOffset(cls, L"activeEvents_senders");
    if (Resolved()) {
        UE_LOGI("event_active: resolved (activeEvents=0x%X activeEvents_senders=0x%X)", g_offActiveEvents,
                g_offSenders);
        return true;
    }
    g_resolveFailed = true;  // a member missing from a loaded class does not appear later
    UE_LOGW("event_active: resolution INCOMPLETE on a loaded mainGamemode_C (activeEvents=0x%X "
            "activeEvents_senders=0x%X) -- latched OFF; game version mismatch?", g_offActiveEvents, g_offSenders);
    return false;
}

bool ReadCount(int32_t& out) {
    if (!Resolved()) return false;
    void* gm = world_singleton::Gamemode();
    if (!gm) return false;
    out = *reinterpret_cast<const int32_t*>(reinterpret_cast<const uint8_t*>(gm) + g_offActiveEvents);
    return true;
}

bool ReadSenders(Senders& out) {
    if (!Resolved()) return false;
    void* gm = world_singleton::Gamemode();
    if (!gm) return false;
    const auto* arr = reinterpret_cast<const RawPtrArray*>(reinterpret_cast<const uint8_t*>(gm) + g_offSenders);
    if (!Valid(*arr)) return false;
    out.data = arr->Data;
    out.num = arr->Num;
    return true;
}

bool PruneDeadSenders(int32_t& outPruned, int32_t& outClampedDelta) {
    outPruned = 0;
    outClampedDelta = 0;
    if (!Resolved()) return false;
    void* gm = world_singleton::Gamemode();
    if (!gm) return false;
    auto* arr = reinterpret_cast<RawPtrArray*>(reinterpret_cast<uint8_t*>(gm) + g_offSenders);
    auto* cnt = reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(gm) + g_offActiveEvents);
    if (!Valid(*arr)) return false;
    int32_t write = 0;
    for (int32_t i = 0; i < arr->Num; ++i) {
        void* obj = arr->Data[i];
        bool keep = obj && R::IsLive(obj);
        if (keep) {
            for (int32_t j = 0; j < write; ++j) {
                if (arr->Data[j] == obj) { keep = false; break; }
            }
        }
        if (keep) {
            arr->Data[write++] = obj;
        } else {
            ++outPruned;
        }
    }
    if (write < arr->Num) {
        arr->Num = write;
    }
    if (*cnt > write || *cnt < 0) {
        outClampedDelta = *cnt < 0 ? *cnt : *cnt - write;
        *cnt = write;
    }
    return true;
}

}  // namespace ue_wrap::active_events
