// coop/interactables/atv_part_intent.cpp -- see coop/interactables/atv_part_intent.h for the design.

#include "coop/interactables/atv_part_intent.h"

#include "coop/element/intent_authority.h"
#include "coop/interactables/atv_sync.h"
#include "coop/interactables/atv_sync_internal.h"  // the row's expressed baseline, reseeded after the host's change
#include "coop/net/intent_bucket.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hand_item.h"  // the sender's tool and part; this peer's own hand actor
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/roster_ledger.h"
#include "coop/requester_feedback/requester_feedback.h"
#include "coop/session/net_pump.h"  // IsInAnnouncedWorld: an ATV of a world still loading is not asked about
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/atv_condition.h"
#include "ue_wrap/devices/atv_parts.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_pawn.h"  // DestroyActor
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <string>

namespace coop::atv_part_intent {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace AC = ue_wrap::atv_condition;
namespace AP = ue_wrap::atv_parts;
namespace sg = ue_wrap::script_gate;
namespace op = coop::net::atv_part;

// The four bodies of ATV_C that change which parts it carries.
UE_FACT_FN(kRowUnscrewPanel, "atv_part_intent", L"ATV_C", L"unscrewPanel", Declared);
UE_FACT_FN(kRowPutTire, "atv_part_intent", L"ATV_C", L"putTire", Declared);
UE_FACT_FN(kRowPlayerUsedOn, "atv_part_intent", L"ATV_C", L"playerUsedOn", Declared);
UE_FACT_FN(kRowActionOptionIndex, "atv_part_intent", L"ATV_C", L"actionOptionIndex", Declared);
UE_FACT_FN(kRowReset, "atv_part_intent", L"ATV_C", L"resetUnscrew", Declared);
UE_FACT_FN(kRowFuel, "atv_part_intent", L"ATV_C", L"gascanFuel", Declared);
UE_FACT_FN(kRowRepair, "atv_part_intent", L"ATV_C", L"toolboxFix", Declared);
constexpr int kTagPart = 0x41545650;  // 'ATVP'

constexpr int      kWheels = 4;
constexpr uint8_t  kActionTakeSpare = 7;   // the radial option that hands out the spare
constexpr float    kReachUU = 400.0f;      // the seat's and a pry's reach; the authority adds the ATV's bounds
constexpr float    kBesideCm = 70.0f;      // a part given to a sender is born this far ahead of its puppet
constexpr float    kBesideUpCm = 20.0f;
constexpr uint64_t kRepeatMs = 700;        // a second ask of one unbolt or spare take inside this is not sent
constexpr coop::net::IntentBudget kBudget{6.0f, 2.0f};

constexpr const wchar_t* kWheelClass   = L"prop_atvWheel_C";
constexpr const wchar_t* kBatteryClass = L"prop_atvcarbattery_C";

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watchAsked = false;
Stats g_stats{};

// A hand clearing, an off-hand update or a new occupant must not grant a second spend.
coop::roster_ledger::PerSlotState<coop::net::IntentBucket> g_buckets;
coop::roster_ledger::PerSlotState<uint32_t> g_partTakenAt;

// CLIENT: the last unbolt or spare take asked, so a body the game re-runs every tick asks once.
struct LastAsk {
    std::wstring key;
    uint8_t  what = 0xFF;
    uint8_t  index = 0;
    uint64_t ms = 0;
};
LastAsk g_lastAsk;

const char* OpName(uint8_t o) {
    switch (o) {
    case op::kRemoveWheel:   return "unbolt a wheel";
    case op::kRemoveBattery: return "unbolt the battery";
    case op::kFitWheel:      return "fit a wheel";
    case op::kStowSpare:     return "stow the spare";
    case op::kInsertBattery: return "put a battery in";
    case op::kTakeSpare:     return "take the spare";
    case op::kRefuel:        return "refuel";
    case op::kRepair:        return "repair";
    default:                 return "?";
    }
}

bool TakesHeldPart(uint8_t o) { return o == op::kFitWheel || o == op::kStowSpare || o == op::kInsertBattery; }

float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- CLIENT: the bodies cancelled and asked of the host ----------------------------------------

coop::net::Session* ClientSession() {
    auto* s = g_session.load(std::memory_order_acquire);
    return (s && s->running() && s->connected() && s->role() == coop::net::Role::Client) ? s : nullptr;
}

// An ATV of this client's announced world whose key the wire can carry, with both layouts resolved.
bool Askable(const sg::Call& c, std::wstring& key) {
    if (!c.object || !ue_wrap::atv::IsAtv(c.object) || !AP::Resolve()) return false;
    if (!AC::Resolved() && !AC::Resolve()) return false;
    if (!coop::net_pump::IsInAnnouncedWorld(c.object)) return false;
    key = ue_wrap::atv::GetKeyString(c.object);
    return coop::atv_sync::AnnounceableAtvKey(key);
}

template <class T>
bool Param(const sg::Call& c, const wchar_t* name, T& out) {
    const int32_t off = c.locals ? R::FindParamOffset(c.function, name) : -1;
    if (off < 0) return false;
    out = *reinterpret_cast<const T*>(c.locals + off);
    return true;
}

// One intent to the host. False when the session refused the send, said.
bool Ask(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index, const AP::Wheel* wheel,
         float charge) {
    coop::net::AtvPartIntentPayload p{};
    coop::net::WireKeyFromString(key, p.key);
    p.op = what;
    p.index = index;
    if (wheel) {
        p.durability = wheel->durability;
        p.dirt = wheel->dirt;
        p.fixes = AC::BoundedFixes(wheel->fixes);
    } else {
        p.durability = charge;
    }
    if (!s.SendReliable(coop::net::ReliableKind::AtvPartIntent, &p, sizeof(p))) {
        UE_LOGW("atv_part: the ask to %s on '%ls' was not sent (the session refused it); the ATV stays as the "
                "host has it", OpName(what), key.c_str());
        return false;
    }
    ++g_stats.asked;
    UE_LOGI("atv_part: CLIENT asked the host to %s on '%ls' (index %u)", OpName(what), key.c_str(), index);
    return true;
}

// An unbolt or a spare take, asked once per kRepeatMs.
void AskOnce(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index) {
    const uint64_t now = coop::atv_sync::NowMs();
    if (g_lastAsk.what == what && g_lastAsk.index == index && g_lastAsk.key == key && now - g_lastAsk.ms < kRepeatMs)
        return;
    if (Ask(s, key, what, index, nullptr, 0.0f)) g_lastAsk = LastAsk{key, what, index, now};
}

// The wrench's last step. A looked-at wheel and, with neither a wheel nor a socket looked at, a fitted
// battery leave through the host; the body's own resetUnscrew, which a cancelled body does not reach,
// is run here so the progress bar and its timer end. A socket's fit goes on to putTire, watched below.
sg::Verdict OnUnscrewPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    AP::Look look{};
    if (!s || !Askable(c, key) || !AP::ReadLook(c.object, look)) return sg::Verdict::Run;
    uint8_t what = op::kRemoveWheel;
    if (look.tire < 0) {
        float battery = -1.0f;
        if (look.socket >= 0 || !AC::ReadBattery(c.object, battery) || battery < 0.0f) return sg::Verdict::Run;
        what = op::kRemoveBattery;
    } else if (look.tire >= kWheels) {
        return sg::Verdict::Run;
    }
    AskOnce(*s, key, what, what == op::kRemoveWheel ? static_cast<uint8_t>(look.tire) : uint8_t{0});
    AP::ResetUnscrew(c.object);
    return sg::Verdict::Cancel;
}

// The held part leaves this client's hand as the body would take it, once its ask is on the wire.
sg::Verdict GiveHeldPart(coop::net::Session& s, const std::wstring& key, uint8_t what, uint8_t index, void* held,
                         const AP::Wheel* wheel, float charge) {
    if (Ask(s, key, what, index, wheel, charge)) E::DestroyActor(held);
    return sg::Verdict::Cancel;
}

// putTire(index, wheelObject): the wheel in this client's hand into an empty socket. An occupied
// socket and a bad index run, for the body's own hint.
sg::Verdict OnPutTirePre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    int32_t index = -1;
    void* wheel = nullptr;
    AC::Snapshot snap;
    AP::Wheel w{};
    if (!s || !Askable(c, key) || !Param(c, L"index", index) || !Param(c, L"wheelObject", wheel))
        return sg::Verdict::Run;
    if (index < 0 || index >= kWheels || !wheel || !R::IsLive(wheel) || !AP::ReadWheel(wheel, w))
        return sg::Verdict::Run;
    if (!AC::Read(c.object, snap) || (snap.mask & (1u << index)) != 0) return sg::Verdict::Run;
    if (!coop::hand_item::IsLocalHandViewActor(wheel)) {
        UE_LOGW("atv_part: putTire on '%ls' with a wheel that is not this client's hand item -- the body runs here "
                "alone", key.c_str());
        return sg::Verdict::Run;
    }
    return GiveHeldPart(*s, key, op::kFitWheel, static_cast<uint8_t>(index), wheel, &w, 0.0f);
}

// playerUsedOn: of its branches, a held wheel on the spare box of an ATV with no spare, and a held
// battery on an ATV with none. The trunk, an upgrade, a wheel on a socket (putTire above), the tools
// (unscrewPanel above) and every hint run.
sg::Verdict OnPlayerUsedOnPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    AP::Look look{};
    void* player = nullptr;
    if (!s || !Askable(c, key) || !AP::ReadLook(c.object, look) || look.container) return sg::Verdict::Run;
    if (!Param(c, L"player", player) || player != coop::players::Registry::Get().Local()) return sg::Verdict::Run;
    void* held = coop::hand_item::LocalHandActor();
    if (!held || !R::IsLive(held)) return sg::Verdict::Run;
    AC::Snapshot snap;
    if (!AC::Read(c.object, snap)) return sg::Verdict::Run;
    AP::Wheel w{};
    if (AP::ReadWheel(held, w)) {
        if (!look.spareBox || snap.hasSpare) return sg::Verdict::Run;
        return GiveHeldPart(*s, key, op::kStowSpare, 0, held, &w, 0.0f);
    }
    float charge = 0.0f;
    if (AP::ReadBatteryCharge(held, charge)) {
        if (snap.battery >= 0.0f) return sg::Verdict::Run;
        return GiveHeldPart(*s, key, op::kInsertBattery, 0, held, nullptr, charge);
    }
    return sg::Verdict::Run;
}

// actionOptionIndex: the spare's take. An empty box runs, for the body's own hint.
sg::Verdict OnActionPre(const sg::Call& c) {
    auto* s = ClientSession();
    std::wstring key;
    uint8_t action = 0;
    AC::Snapshot snap;
    if (!s || !Askable(c, key) || !Param(c, L"action", action) || action != kActionTakeSpare)
        return sg::Verdict::Run;
    if (!AC::Read(c.object, snap) || !snap.hasSpare) return sg::Verdict::Run;
    AskOnce(*s, key, op::kTakeSpare, 0);
    return sg::Verdict::Cancel;
}

// Native fuel and repair calls consume the local tool. Forward only a positive
// observed change on an idle host-owned ATV. A denied native use has no effect.
struct Service {
    void* actor = nullptr;
    float before = 0.f;
};
template<uint8_t What> Service g_service;
template<uint8_t What> float Level(void* a) {
    return What == op::kRefuel ? ue_wrap::atv::GetFuel(a) : ue_wrap::atv::GetHealth(a);
}
template<uint8_t What> sg::Verdict BeginService(const sg::Call& c) {
    g_service<What> = {};
    auto* session = ClientSession();
    if (!session || !c.object || !coop::net_pump::IsInAnnouncedWorld(c.object)) return sg::Verdict::Run;
    coop::atv_sync::TableView v{};
    if (!coop::atv_sync::ReadTable(ue_wrap::atv::GetKeyString(c.object), v) || v.actor != c.object ||
        v.syncerSlot != 0) return sg::Verdict::Run;
    g_service<What> = {c.object, Level<What>(c.object)};
    return sg::Verdict::Run;
}
template<uint8_t What> void EndService(const sg::Call& c) {
    const Service pending = g_service<What>;
    g_service<What> = {};
    auto* session = ClientSession();
    if (!session || !pending.actor || pending.actor != c.object || !R::IsLive(c.object)) return;
    const float gain = Level<What>(c.object) - pending.before;
    if (std::isfinite(gain) && gain > 0.f)
        Ask(*session, ue_wrap::atv::GetKeyString(c.object), What, 0, nullptr, gain);
}

// The unbolt runs on the host. Only the requesting client's progress bar should reset.
void* g_remoteUnbolt = nullptr;
sg::Verdict OnResetPre(const sg::Call& c) {
    return c.object && c.object == g_remoteUnbolt ? sg::Verdict::Cancel : sg::Verdict::Run;
}
bool Unbolt(void* atv, int wheel, uint8_t slot) {
    coop::requester_feedback::Scope feedback(slot, 0);
    struct Guard {
        void* previous = g_remoteUnbolt;
        ~Guard() { g_remoteUnbolt = previous; }
    } guard;
    g_remoteUnbolt = atv;
    return AP::RunUnscrew(atv, wheel);
}

void WatchServices() {
    if (!sg::WatchName(kRowReset, kTagPart, &OnResetPre, nullptr))
        UE_LOGE("atv_part: failed to register ATV_C.resetUnscrew");
    if (!sg::WatchName(kRowFuel, kTagPart, &BeginService<op::kRefuel>, &EndService<op::kRefuel>))
        UE_LOGE("atv_part: failed to register ATV_C.gascanFuel");
    if (!sg::WatchName(kRowRepair, kTagPart, &BeginService<op::kRepair>, &EndService<op::kRepair>))
        UE_LOGE("atv_part: failed to register ATV_C.toolboxFix");
}

// ---- HOST: the judge and the change --------------------------------------------------------------

bool HoldsUnscrewTool(uint8_t slot) {
    // The tool stays in hand through the unbolt. An empty hand after putting it away is not a wrench.
    return coop::hand_item::HeldClassIs(slot, L"prop_wrenchtool_C") ||
           coop::hand_item::HeldClassIs(slot, L"prop_powertool_C");
}

bool SpotBesideSender(uint8_t slot, ue_wrap::FVector& out) {
    coop::RemotePlayer* puppet = coop::players::Registry::Get().Puppet(slot);
    void* body = puppet ? puppet->GetActor() : nullptr;
    ue_wrap::FVector at{};
    if (!body || !E::TryGetActorLocation(body, at)) return false;
    const ue_wrap::FVector fwd = E::GetActorForwardVector(body);
    out = ue_wrap::FVector{at.X + fwd.X * kBesideCm, at.Y + fwd.Y * kBesideCm, at.Z + kBesideUpCm};
    return true;
}

AP::Wheel WheelOf(const coop::net::AtvPartIntentPayload& p) {
    return AP::Wheel{Clamp(p.durability, 0.0f, 100.0f), Clamp(p.dirt, 0.0f, 1.0f), AC::BoundedFixes(p.fixes)};
}

// The part a refused fit, stow or insert took out of the sender's hand, born again beside the sender.
bool Refund(uint8_t slot, const coop::net::AtvPartIntentPayload& p) {
    ue_wrap::FVector at{};
    if (!AP::Resolve() || !SpotBesideSender(slot, at)) return false;
    void* part = p.op == op::kInsertBattery ? AP::SpawnBattery(at, Clamp(p.durability, 0.0f, 100.0f))
                                             : AP::SpawnWheel(at, WheelOf(p));
    if (part) ++g_stats.refunded;
    return part != nullptr;
}

// What the ATV's own state and the sender's hand say against the op; null when they allow it.
const char* Judge(const coop::net::AtvPartIntentPayload& p, const AC::Snapshot& snap, uint8_t slot) {
    const uint8_t bit = static_cast<uint8_t>(1u << p.index);
    switch (p.op) {
    case op::kRemoveWheel:
        if (!(snap.mask & bit)) return "that wheel is off already";
        return HoldsUnscrewTool(slot) ? nullptr : "the sender's hand holds no wrench or power tool";
    case op::kRemoveBattery:
        if (snap.battery < 0.0f) return "no battery is fitted";
        return HoldsUnscrewTool(slot) ? nullptr : "the sender's hand holds no wrench or power tool";
    case op::kFitWheel:
        if (snap.mask & bit) return "the socket is occupied";
        return p.durability > 0.0f ? nullptr : "the wheel is broken";
    case op::kStowSpare:
        return snap.hasSpare ? "the spare box is occupied" : nullptr;
    case op::kInsertBattery:
        return snap.battery >= 0.0f ? "a battery is fitted" : nullptr;
    case op::kRefuel:
    case op::kRepair: {
        if (!(p.durability > 0.f && p.durability <= 101.f)) return "invalid service gain";
        const wchar_t* cls = p.op == op::kRefuel ? L"prop_gascan_C" : L"prop_toolbox_C";
        return coop::hand_item::LastHeldClassIs(slot, cls) ? nullptr : "no matching service tool";
    }
    case op::kTakeSpare:
        return snap.hasSpare ? nullptr : "the spare box is empty";
    default:
        return "malformed";
    }
}

// The change on the host's copy: the game's own unscrew for a part that leaves, the fields the body
// writes and its reducer for one that arrives. False when it did not take.
bool Run(void* atv, const coop::net::AtvPartIntentPayload& p, AC::Snapshot snap, uint8_t slot) {
    const uint8_t bit = static_cast<uint8_t>(1u << p.index);
    AC::Snapshot after;
    switch (p.op) {
    case op::kRemoveWheel:
        return Unbolt(atv, p.index, slot) && AC::Read(atv, after) && !(after.mask & bit);
    case op::kRemoveBattery:
        return Unbolt(atv, -1, slot) && AC::Read(atv, after) && after.battery < 0.0f;
    case op::kRefuel:
    case op::kRepair: {
        float& level = p.op == op::kRefuel ? snap.fuel : snap.health;
        const bool wasOut = level <= 0.f;
        level = Clamp(level + p.durability, 0.f, 100.f);
        if (!AC::WriteAccumulators(atv, snap)) return false;
        if (p.op == op::kRepair) AC::CallVerb(atv, AC::Verb::UpdHealth);
        if (wasOut && level > 0.f) AC::CallVerb(atv, AC::Verb::CheckRunout);
        return true;
    }
    case op::kFitWheel:
    case op::kStowSpare: {
        const bool spare = p.op == op::kStowSpare;
        const AP::Wheel w = WheelOf(p);
        AC::Snapshot next = snap;
        if (spare) {
            next.hasSpare = true;
            next.spareDur = w.durability;
            next.spareDirt = w.dirt;
            next.spareFixes = AC::BoundedFixes(w.fixes);
        } else {
            next.mask |= bit;
            next.dur[p.index] = w.durability;
            next.dirt[p.index] = w.dirt;
            next.fixes[p.index] = AC::BoundedFixes(w.fixes);
        }
        if (!AC::WriteAccumulators(atv, next)) return false;
        if (!AC::WritePresence(atv, next.mask, next.hasSpare)) {
            AC::WriteAccumulators(atv, snap);
            return false;
        }
        break;
    }
    case op::kInsertBattery:
        if (!AC::WriteBattery(atv, Clamp(p.durability, 0.0f, 100.0f))) return false;
        break;
    case op::kTakeSpare: {
        ue_wrap::FVector at{};
        if (!SpotBesideSender(slot, at) || !AC::WritePresence(atv, snap.mask, false)) return false;
        if (!AP::SpawnWheel(at, AP::Wheel{snap.spareDur, snap.spareDirt, snap.spareFixes})) {
            if (!AC::WritePresence(atv, snap.mask, true)) UE_LOGE("atv_part: spare rollback failed");
            return false;
        }
        break;
    }
    default:
        return false;
    }
    // Ownership changed. A reducer failure cannot turn a committed fit into a refund.
    const auto verb = p.op == op::kFitWheel ? AC::Verb::UpdTires :
                      p.op == op::kInsertBattery ? AC::Verb::UpdBattery : AC::Verb::UpdSpareTire;
    if (!AC::CallVerb(atv, verb)) UE_LOGW("atv_part: committed %s but refresh failed", OpName(p.op));
    return true;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watchAsked) return;
    g_watchAsked = true;
    const auto watch = [](const auto& row, auto pre, const char* name) {
        if (!sg::WatchName(row, kTagPart, pre, nullptr))
            UE_LOGE("atv_part: failed to register ATV_C.%s", name);
    };
    watch(kRowUnscrewPanel, &OnUnscrewPre, "unscrewPanel");
    watch(kRowPutTire, &OnPutTirePre, "putTire");
    watch(kRowPlayerUsedOn, &OnPlayerUsedOnPre, "playerUsedOn");
    watch(kRowActionOptionIndex, &OnActionPre, "actionOptionIndex");
    WatchServices();
}

void OnIntent(coop::net::Session& session, const coop::net::AtvPartIntentPayload& payload, uint8_t senderSlot) {
    UE_ASSERT_GAME_THREAD("atv_part_intent::OnIntent");
    if (session.role() != coop::net::Role::Host || senderSlot < 1 || senderSlot >= coop::net::kMaxPeers) return;
    if (!session.IsSlotWorldReady(senderSlot)) return;  // a client asks nothing before its world; a forged send
    const std::wstring key = coop::net::StringFromWireKey(payload.key);
    const bool wheelOp = payload.op == op::kRemoveWheel || payload.op == op::kFitWheel;
    const char* why = nullptr;
    bool partOwed = false;  // a part left the sender's hand for this ask: a refusal gives it back
    coop::element::IntentSubject subject{};
    coop::atv_sync::TableView view{};
    AC::Snapshot snap;
    // A part-less op names no wheel, so its index is 0; Judge and Run shift by it.
    if (payload.op >= op::kOpCount || (wheelOp ? payload.index >= kWheels : payload.index != 0) ||
        !std::isfinite(payload.durability) || !std::isfinite(payload.dirt)) {
        why = "malformed";
    } else {
        // The hand is judged before the pace: the client destroyed its part when it asked, so a paced
        // ask that did carry a part owes it back. One part per hand state keeps a flood from minting more.
        if (TakesHeldPart(payload.op)) {
            const uint32_t handState = coop::hand_item::MainHoldSeq(senderSlot);
            if (!coop::hand_item::LastHeldClassIs(senderSlot,
                                                  payload.op == op::kInsertBattery ? kBatteryClass : kWheelClass))
                why = "the sender's hand did not hold that part last";
            else if (g_partTakenAt[senderSlot] == handState)
                why = "the part in the sender's hand was given already";
            else {
                g_partTakenAt[senderSlot] = handState;
                partOwed = true;
            }
        }
        if (!why && !g_buckets[senderSlot].Take(kBudget, coop::atv_sync::NowMs())) why = "paced";
    }
    if (!why) {
        if (!coop::atv_sync::ReadTable(key, view) || !view.actor) {
            why = "no live ATV by that key";
        } else if (!(subject = coop::element::IntentTarget::ForClientIntent(session, senderSlot, kReachUU)
                                   .Authorize(view.actor))) {
            why = coop::element::OutcomeName(subject.outcome);
        } else if (view.syncerSlot != 0) {
            // Presence reaches the clients from the host's own copy, which the stream carries only while
            // the host syncs the ATV.
            why = "a client syncs the ATV (it is driven or carried)";
        } else if (!AP::Resolve() || (!AC::Resolved() && !AC::Resolve()) || !AC::Read(view.actor, snap)) {
            why = "the ATV's condition does not read";
        } else {
            why = Judge(payload, snap, senderSlot);
        }
    }
    if (!why && !Run(view.actor, payload, snap, senderSlot)) why = "the change did not take on the host's copy";
    if (why) {
        ++g_stats.refused;
        const bool refunded = partOwed && Refund(senderSlot, payload);
        UE_LOGI("atv_part: DENY slot=%u %s on '%ls' index=%u -- %s (%.0f uu of %.0f)%s",
                static_cast<unsigned>(senderSlot), OpName(payload.op), key.c_str(), payload.index, why,
                subject.distUU, subject.reachUU,
                !partOwed ? "" : refunded ? "; the part is given back beside the sender"
                                          : "; the part could NOT be given back");
        return;
    }
    ++g_stats.ran;
    // The host's copy changed under the row's expressed baseline: the next block applied to it seeds
    // the baseline from the actor again.
    if (auto* e = coop::atv_sync::FindEntryMutable(key)) e->condExpressedSeeded = false;
    UE_LOGI("atv_part: host ran slot %u's ask to %s on '%ls' index=%u (was mask=%02X spare=%d battery=%.1f)",
            static_cast<unsigned>(senderSlot), OpName(payload.op), key.c_str(), payload.index, snap.mask,
            snap.hasSpare ? 1 : 0, snap.battery);
}

Stats GetStats() { return g_stats; }

void OnDisconnect() {
    if (g_stats.asked || g_stats.ran || g_stats.refused)
        UE_LOGI("atv_part: session end -- asked=%llu ran=%llu refused=%llu refunded=%llu",
                static_cast<unsigned long long>(g_stats.asked), static_cast<unsigned long long>(g_stats.ran),
                static_cast<unsigned long long>(g_stats.refused), static_cast<unsigned long long>(g_stats.refunded));
    g_stats = Stats{};
    g_lastAsk = LastAsk{};
}

}  // namespace coop::atv_part_intent
