// coop/interactables/discbox_sync.cpp -- see coop/interactables/discbox_sync.h (RAW-233).

#include "coop/interactables/discbox_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/element/registry.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hand_item.h"
#include "coop/player/players_registry.h"
#include "coop/props/prop_lifecycle.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop::discbox_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;
namespace sg = ue_wrap::script_gate;
using coop::net::DiscBoxStatePayload;
using coop::net::ReliableKind;
using coop::net::WireKeyFromString;
using coop::net::StringFromWireKey;
namespace op = coop::net::discbox_op;

UE_FACT_FN(kRowAction, "discbox_sync", L"prop_discBox_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowUsedOn, "discbox_sync", L"prop_discBox_C", L"playerUsedOn", Declared);
UE_FACT_FN(kRowGen,    "discbox_sync", L"prop_discBox_C", L"gen", Declared);

constexpr int kTagAction = 0x44425841;  // 'DBXA'
constexpr int kTagUsedOn = 0x44425855;  // 'DBXU'
constexpr float kReachUU = 350.0f;

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
int32_t g_offDiscs = -1;
int32_t g_offAction = -1;
bool g_offsetsTried = false;
std::unordered_map<std::wstring, std::vector<uint8_t>> g_lastSent;
std::chrono::steady_clock::time_point g_nextPoll{};

bool ResolveFields(void* cls) {
    if (g_offDiscs >= 0) return true;
    if (!cls) return false;
    g_offDiscs = R::FindPropertyOffset(cls, L"discs");
    void* fnAct = R::FindFunction(cls, L"actionOptionIndex");
    if (fnAct) g_offAction = R::FindParamOffset(fnAct, L"action");
    g_offsetsTried = true;
    return g_offDiscs >= 0;
}

bool IsDiscBox(void* obj) {
    if (!obj || !R::IsLive(obj)) return false;
    return R::ClassNameOf(obj) == L"prop_discBox_C";
}

bool ReadDiscs(void* box, std::vector<uint8_t>& out) {
    out.clear();
    if (!box || !ResolveFields(R::ClassOf(box))) return false;
    const auto vals = ue_wrap::field_io::ReadInt32ArrayField(box, g_offDiscs);
    if (vals.size() > coop::net::kDiscBoxMaxItems) return false;
    out.reserve(vals.size());
    for (int32_t v : vals)
        out.push_back(static_cast<uint8_t>(v == 1 ? 1 : 0));
    return true;
}

bool WriteDiscsAndGen(void* box, const uint8_t* discs, uint8_t count) {
    if (!box || !ResolveFields(R::ClassOf(box))) return false;
    if (count > coop::net::kDiscBoxMaxItems) return false;
    std::vector<int32_t> vals;
    vals.reserve(count);
    for (uint8_t i = 0; i < count; ++i) vals.push_back(static_cast<int32_t>(discs[i]));
    if (!ue_wrap::field_io::WriteInt32ArrayField(box, g_offDiscs, vals)) return false;
    if (const auto genFn = ue_wrap::facts::Resolve(kRowGen)) {
        ue_wrap::ParamFrame f(genFn.Fn());
        if (f.valid()) ue_wrap::Call(box, f);
    }
    return true;
}

void* FindByKey(const std::wstring& key) {
    if (key.empty()) return nullptr;
    std::vector<coop::element::Registry::ActorIdPair> pairs;
    coop::element::Registry::Get().SnapshotActorsByType(coop::element::ElementType::Prop, pairs);
    for (const auto& pr : pairs) {
        if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        if (!IsDiscBox(pr.actor)) continue;
        if (ue_wrap::prop::GetKeyString(pr.actor) == key) return pr.actor;
    }
    return nullptr;
}

void BroadcastCanonical(coop::net::Session* s, void* box, const std::wstring& key, int onlySlot = -1) {
    std::vector<uint8_t> discs;
    if (!ReadDiscs(box, discs)) return;
    DiscBoxStatePayload p{};
    WireKeyFromString(key, p.key);
    p.op = op::kCanonical;
    p.count = static_cast<uint8_t>(discs.size());
    for (size_t i = 0; i < discs.size(); ++i) p.discs[i] = discs[i];
    if (onlySlot >= 0)
        s->SendReliableToSlot(onlySlot, ReliableKind::DiscBoxState, &p, sizeof(p));
    else
        s->SendReliable(ReliableKind::DiscBoxState, &p, sizeof(p));
    g_lastSent[key] = std::move(discs);
}

sg::Verdict OnActionPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return sg::Verdict::Run;
    if (!IsDiscBox(c.object)) return sg::Verdict::Run;
    if (!ResolveFields(R::ClassOf(c.object)) || g_offAction < 0) return sg::Verdict::Run;
    const uint8_t action = c.locals[g_offAction];
    if (action != 7) return sg::Verdict::Run;  // action 7 = pop USB stick
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty()) return sg::Verdict::Run;
    DiscBoxStatePayload p{};
    WireKeyFromString(key, p.key);
    p.op = op::kPop;
    s->SendReliableToSlot(0, ReliableKind::DiscBoxState, &p, sizeof(p));
    UE_LOGI("discbox: CLIENT pop intent key='%ls'", key.c_str());
    return sg::Verdict::Cancel;
}

sg::Verdict OnUsedOnPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Client) return sg::Verdict::Run;
    if (!IsDiscBox(c.object)) return sg::Verdict::Run;
    const std::wstring key = ue_wrap::prop::GetKeyString(c.object);
    if (key.empty()) return sg::Verdict::Run;
    void* pawn = coop::players::Registry::Get().Local();
    ue_wrap::engine::MainPlayerGrabState gs{};
    if (!pawn || !ue_wrap::engine::ReadMainPlayerGrabState(pawn, gs) || !gs.mainHand)
        return sg::Verdict::Run;
    const std::wstring hcls = R::ClassNameOf(gs.mainHand);
    if (hcls != L"prop_usb_C" && hcls != L"prop_usb_super_C") return sg::Verdict::Run;
    coop::hand_item::FlushLocalHandNow(*s);
    DiscBoxStatePayload p{};
    WireKeyFromString(key, p.key);
    p.op = op::kPush;
    p.usbType = (hcls == L"prop_usb_super_C") ? 1 : 0;
    s->SendReliableToSlot(0, ReliableKind::DiscBoxState, &p, sizeof(p));
    UE_LOGI("discbox: CLIENT push intent key='%ls' type=%u", key.c_str(), static_cast<unsigned>(p.usbType));
    return sg::Verdict::Cancel;
}

void EnsureWatched() {
    if (g_watched) return;
    g_watched = true;
    const bool a = sg::WatchName(kRowAction, kTagAction, &OnActionPre, nullptr);
    const bool u = sg::WatchName(kRowUsedOn, kTagUsedOn, &OnUsedOnPre, nullptr);
    if (a && u) UE_LOGI("discbox: watches registered (RAW-233)");
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    EnsureWatched();
}

void Tick(coop::net::Session& session) {
    if (!GT::IsGameThread() || !session.connected() || session.role() != coop::net::Role::Host) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextPoll) return;
    g_nextPoll = now + std::chrono::seconds(1);

    std::vector<coop::element::Registry::ActorIdPair> pairs;
    coop::element::Registry::Get().SnapshotActorsByType(coop::element::ElementType::Prop, pairs);
    for (const auto& pr : pairs) {
        if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        if (!IsDiscBox(pr.actor)) continue;
        const std::wstring key = ue_wrap::prop::GetKeyString(pr.actor);
        if (key.empty()) continue;
        std::vector<uint8_t> cur;
        if (!ReadDiscs(pr.actor, cur)) continue;
        auto it = g_lastSent.find(key);
        if (it == g_lastSent.end() || it->second != cur) {
            BroadcastCanonical(&session, pr.actor, key);
        }
    }
}

void OnPacket(coop::net::Session& session, const DiscBoxStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread()) return;
    const std::wstring key = StringFromWireKey(p.key);
    if (key.empty()) return;
    void* box = FindByKey(key);
    if (!box) return;

    if (session.role() == coop::net::Role::Host) {
        if (senderSlot < 1 || senderSlot >= coop::net::kMaxPeers) return;
        const auto target = coop::element::IntentTarget::ForClientIntent(session, senderSlot, kReachUU);
        if (!target.Authorize(box)) {
            BroadcastCanonical(&session, box, key, senderSlot);
            return;
        }
        std::vector<uint8_t> discs;
        if (!ReadDiscs(box, discs)) return;
        if (p.op == op::kPush) {
            if (discs.size() >= coop::net::kDiscBoxMaxItems) {
                DiscBoxStatePayload ref = p;
                ref.op = op::kRefuse;
                session.SendReliableToSlot(senderSlot, ReliableKind::DiscBoxState, &ref, sizeof(ref));
                return;
            }
            const uint8_t t = (p.usbType == 1) ? 1 : 0;
            discs.push_back(t);
            WriteDiscsAndGen(box, discs.data(), static_cast<uint8_t>(discs.size()));
            BroadcastCanonical(&session, box, key);
            UE_LOGI("discbox: HOST accepted push from slot=%u key='%ls' count=%zu",
                    static_cast<unsigned>(senderSlot), key.c_str(), discs.size());
        } else if (p.op == op::kPop) {
            if (discs.empty()) {
                BroadcastCanonical(&session, box, key, senderSlot);
                return;
            }
            discs.pop_back();
            WriteDiscsAndGen(box, discs.data(), static_cast<uint8_t>(discs.size()));
            BroadcastCanonical(&session, box, key);
            UE_LOGI("discbox: HOST accepted pop from slot=%u key='%ls' count=%zu",
                    static_cast<unsigned>(senderSlot), key.c_str(), discs.size());
        }
        return;
    }

    if (senderSlot != 0) return;
    if (p.op == op::kCanonical && p.count <= coop::net::kDiscBoxMaxItems) {
        WriteDiscsAndGen(box, p.discs, p.count);
        UE_LOGI("discbox: CLIENT applied canonical key='%ls' count=%u",
                key.c_str(), static_cast<unsigned>(p.count));
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    std::vector<coop::element::Registry::ActorIdPair> pairs;
    coop::element::Registry::Get().SnapshotActorsByType(coop::element::ElementType::Prop, pairs);
    for (const auto& pr : pairs) {
        if (!pr.actor || !R::IsLiveByIndex(pr.actor, pr.internalIdx)) continue;
        if (!IsDiscBox(pr.actor)) continue;
        const std::wstring key = ue_wrap::prop::GetKeyString(pr.actor);
        if (!key.empty()) BroadcastCanonical(s, pr.actor, key, peerSlot);
    }
}

void OnWorldChange() {
    g_lastSent.clear();
}

void OnDisconnect() {
    g_lastSent.clear();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::discbox_sync
