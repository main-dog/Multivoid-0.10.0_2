// A one-use world prop must run on the host. Its destruction and product
// then follow the ordinary prop, explosion and world-actor paths.
#include "coop/world/event_prop.h"
#include "coop/element/intent_authority.h"
#include "coop/net/intent_bucket.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/players_registry.h"
#include "coop/player/hand_item.h"
#include "coop/world/event_world_sync.h"
#include "ue_wrap/engine/engine.h"
#include "coop/player/remote_player.h"
#include "coop/player/roster_ledger.h"
#include "coop/props/prop_key_index.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/call.h"
#include <cstring>
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/appliance.h"
#include "ue_wrap/facts/function_row.h"
#include <atomic>
#include <cwchar>
#include <vector>

namespace coop::event_prop {
namespace {
namespace SG = ue_wrap::script_gate;
namespace R = ue_wrap::reflection;
UE_FACT_FN(kSnow, "event_prop", L"prop_snowballRoll_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kBox, "event_prop", L"prop_bombbox_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kPipeRepair, "event_prop", L"burstWaterPipe_C", L"toolboxFix", Declared);
constexpr int kTag = 0x45565030;
constexpr const wchar_t* kClasses[] = {L"prop_snowballRoll_C", L"prop_bombbox_C"};
std::atomic<net::Session*> g_session{nullptr};
roster_ledger::PerSlotState<net::IntentBucket> g_budget;
std::vector<ue_wrap::CachedObjRef> g_used;

// A pipe belongs to the map. Its index has meaning only within this exact layout.
std::wstring PipeKey(unsigned layout, unsigned i) {
    return std::to_wstring(layout) + L"/" + std::to_wstring(i);
}

// The player's own toolbox runs once, including any cost. Forward only an actual repair.
ue_wrap::CachedObjRef g_repairing;
SG::Verdict BeginRepair(const SG::Call& call) {
    g_repairing.Reset();
    auto* s = g_session.load();
    if (!s || s->role() != net::Role::Client || !s->connected()) return SG::Verdict::Run;
    event_world_sync::Basement b{};
    if (event_world_sync::ReadBasement(b))
        for (unsigned i = 0; i < 9; ++i)
            if (call.object == b.pipes[i] && (b.mask & (1u << i))) g_repairing.Set(call.object);
    return SG::Verdict::Run;
}

void EndRepair(const SG::Call& call) {
    if (!g_repairing.Is(call.object)) return;
    g_repairing.Reset();
    auto* s = g_session.load();
    event_world_sync::Basement b{};
    if (!s || s->role() != net::Role::Client || !s->connected() || !event_world_sync::ReadBasement(b)) return;
    for (unsigned i = 0; i < 9; ++i) {
        if (b.pipes[i] != call.object || (b.mask & (1u << i))) continue;
        net::EventPropIntentPayload p{};
        p.kind = 3;
        net::WireKeyFromString(PipeKey(b.layout, i), p.key);
        const bool sent = s->SendReliable(net::ReliableKind::EventPropIntent, &p, sizeof(p));
        UE_LOGI("event_prop: pipe repair index=%u sent=%d", i, sent);
        return;
    }
}

void RepairPipe(uint8_t slot, const std::wstring& key) {
    auto* puppet = players::Registry::Get().Puppet(slot);
    // Duct tape inherits the toolbox repair verb. Resolve the announced class
    // on the host and require the same base as the pipe's toolboxFix argument.
    if (!puppet || !puppet->valid() || !hand_item::HeldClassIsOrDescendant(slot, L"prop_toolbox_C")) return;
    event_world_sync::Basement b{};
    ue_wrap::FVector player{}, at{};
    if (!ue_wrap::engine::TryGetActorLocation(puppet->GetActor(), player) || !event_world_sync::ReadBasement(b)) return;
    for (unsigned i = 0; i < 9; ++i) {
        if (key != PipeKey(b.layout, i) || !(b.mask & (1u << i))) continue;
        void* pipe = b.pipes[i];
        if (!ue_wrap::engine::TryGetActorLocation(pipe, at)) return;
        const float dx = player.X - at.X, dy = player.Y - at.Y, dz = player.Z - at.Z;
        if (!(dx*dx + dy*dy + dz*dz <= 400.f * 400.f)) return;
        void* fn = R::FindDispatchFunctionCached(R::ClassOf(pipe), L"State");
        ue_wrap::ParamFrame f(fn);
        const bool ran = fn && f.valid() && f.Set<bool>(L"damaged", false) && ue_wrap::Call(pipe, f);
        UE_LOGI("event_prop: host pipe repair index=%u slot=%u ran=%d", i, slot, ran);
        return;
    }
}

SG::Verdict Before(const SG::Call& call) {
    auto* s = g_session.load();
    if (!s || !s->running() || s->role() != net::Role::Client || !call.object || !call.locals)
        return SG::Verdict::Run;
    const int off = R::FindParamOffset(call.function, L"action");
    if (off < 0 || call.locals[off] != 4) return SG::Verdict::Run;
    net::EventPropIntentPayload p{};
    p.kind = static_cast<uint8_t>(call.tag - kTag);
    const auto key = ue_wrap::prop::GetKeyString(call.object);
    if (!key.empty() && key != L"None" && key.size() <= sizeof(p.key.data)) {
        net::WireKeyFromString(key, p.key);
        const bool sent = s->SendReliable(net::ReliableKind::EventPropIntent, &p, sizeof(p));
        UE_LOGI("event_prop: request kind=%u key=%ls sent=%d", p.kind, key.c_str(), sent);
    } else {
        UE_LOGW("event_prop: unkeyed use withheld kind=%u", p.kind);
    }
    return SG::Verdict::Cancel;
}
} // namespace

void Install(net::Session& session) {
    g_session.store(&session);
    static const bool snow = SG::WatchName(kSnow, kTag + 1, Before, nullptr);
    static const bool box = SG::WatchName(kBox, kTag + 2, Before, nullptr);
    static const bool pipe = SG::WatchName(kPipeRepair, kTag + 3, BeginRepair, EndRepair);
    static bool warned = false;
    if ((!snow || !box || !pipe) && !warned) {
        warned = true;
        UE_LOGW("event_prop: incomplete watches snow=%d box=%d pipe=%d", snow, box, pipe);
    }
}

void OnIntent(net::Session& s, const net::EventPropIntentPayload& p, uint8_t slot) {
    if (s.role() != net::Role::Host || !slot || slot >= net::kMaxPeers || !s.IsSlotWorldReady(slot) ||
        !p.key.len || p.key.len > sizeof(p.key.data) || p.kind < 1 || p.kind > 3 ||
        !g_budget[slot].Take({4.f, 2.f}, net::NowMs())) return;
    auto& playersReg = players::Registry::Get();
    if (playersReg.LifeOf(slot) != players::PuppetLife::Alive) return;
    const auto key = net::StringFromWireKey(p.key);
    if (p.kind == 3) return RepairPipe(slot, key);
    void* obj = prop_key_index::Find(key);
    if (!obj || !R::IsLive(obj) || _wcsicmp(R::ClassNameOf(obj).c_str(), kClasses[p.kind - 1]) ||
        !element::IntentTarget::ForClientIntent(s, slot, 400.f).Authorize(obj)) return;
    auto* puppet = playersReg.Puppet(slot);
    if (!puppet || !puppet->valid() || !puppet->GetActor()) return;
    // Two players can press in the same frame, before destruction clears the key index.
    for (auto it = g_used.begin(); it != g_used.end();) {
        if (it->Is(obj)) return;
        if (!it->Alive()) it = g_used.erase(it);
        else ++it;
    }
    if (g_used.size() >= 128) return;
    g_used.emplace_back().Set(obj);
    const bool ran = ue_wrap::appliance::CallAction(obj, puppet->GetActor(), 4);
    if (!ran) g_used.pop_back();
    UE_LOGI("event_prop: host kind=%u key=%ls slot=%u ran=%d", p.kind, key.c_str(), slot, ran);
}

void OnDisconnect() {
    g_repairing.Reset();
    g_session.store(nullptr);
    g_used.clear();
}

// Snowmen use the class-specific pose word. A valid marker bit distinguishes
// an unadorned first stage from a sample whose fields could not be read.
namespace {
struct SnowLayout {
    ue_wrap::CachedObjRef type;
    int stage = -1, width = 0;
    int32_t offsets[6]{};
    uint8_t masks[6]{};
    bool Resolve(void* obj) {
        if (!obj || !R::IsLive(obj)) return false;
        void* cls = R::ClassOf(obj);
        if (type.Is(cls)) return true;
        if (!cls || _wcsicmp(R::ClassNameOf(obj).c_str(), L"snowman_C")) return false;
        type.Reset();
        stage = -1;
        for (const auto& field : R::EnumerateStructFields(cls))
            if (!_wcsicmp(field.name.c_str(), L"stage")) { stage = field.offset; width = field.size; }
        if (stage < 0 || (width != 1 && width != 4)) return false;
        constexpr const wchar_t* names[] = {L"has_buttons", L"has_face", L"has_hat", L"has_nose", L"has_stickL", L"has_stickR"};
        for (int i = 0; i < 6; ++i)
            if (!R::FindBoolProperty(cls, names[i], offsets[i], masks[i]) || offsets[i] < 0 || !masks[i]) return false;
        type.Set(cls);
        UE_LOGI("event_prop: snowman stage width=%d", width);
        return true;
    }
} g_layout;
}

uint32_t ReadSnow(void* actor) {
    if (!g_layout.Resolve(actor)) return 0;
    auto* bytes = static_cast<uint8_t*>(actor);
    uint32_t v = 0;
    std::memcpy(&v, bytes + g_layout.stage, g_layout.width);
    if (v > 2) return 0;
    for (int i = 0; i < 6; ++i)
        if (bytes[g_layout.offsets[i]] & g_layout.masks[i]) v |= 4u << i;
    return v | 256u;
}

bool ApplySnow(void* actor, uint32_t v) {
    if (v < 256 || v > 511 || (v & 3u) == 3) return false;
    const auto before = ReadSnow(actor);
    if (!before || before == v) return before == v;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(actor), L"upd");
    ue_wrap::ParamFrame frame(fn);
    if (!fn || !frame.valid()) return false;
    auto* bytes = static_cast<uint8_t*>(actor);
    uint32_t stage = v & 3u;
    std::memcpy(bytes + g_layout.stage, &stage, g_layout.width);
    for (int i = 0; i < 6; ++i) {
        auto& b = bytes[g_layout.offsets[i]];
        const auto mask = g_layout.masks[i];
        b = static_cast<uint8_t>((v & (4u << i)) ? b | mask : b & ~mask);
    }
    const bool ran = ue_wrap::Call(actor, frame);
    UE_LOGI("event_prop: snowman %u -> %u upd=%d", before, v, ran);
    return ran;
}
} // namespace coop::event_prop
