// coop/interactables/cover_sync.cpp -- host-authoritative desk back panels & generator doors (RAW-041/345/433).
#include "coop/interactables/cover_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/desk/console_desk.h"
#include "ue_wrap/desk/desk_panels.h"
#include "ue_wrap/devices/generator.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <chrono>
#include <vector>

namespace coop::cover_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace DP = ue_wrap::desk_panels;
namespace CD = ue_wrap::console_desk;
namespace GT = ue_wrap::game_thread;
namespace R  = ue_wrap::reflection;
using coop::net::CoverIntentPayload;
using coop::net::CoverStatePayload;
using coop::net::ReliableKind;

UE_FACT_FN(kRowUnscrewPanel, "cover_sync", L"analogDScreenTest_C", L"unscrewPanel", Declared);
UE_FACT_FN(kRowUpdPanels,    "cover_sync", L"analogDScreenTest_C", L"updPanels",    Declared);
UE_FACT_FN(kRowGenOpenDoor,  "cover_sync", L"generator_C",         L"openDoor",     Declared);

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
uint8_t g_lastDeskMask = 0xFF;
std::chrono::steady_clock::time_point g_nextPoll{};

void OnUnscrewPost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || !c.object) return;
    if (s->role() == coop::net::Role::Host) {
        // RAW-041: clear panelTakeOff so subsequent host put-backs never stick locked.
        DP::WriteTakeOff(false);
        g_nextPoll = {};
    }
}

void OnUpdPanelsPost(const sg::Call&) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || s->role() != coop::net::Role::Host) return;
    g_nextPoll = {};
}

bool CallGenOpenDoor(uint8_t index, bool open) {
    std::vector<void*> gens;
    ue_wrap::generator::ReadGenerators(gens);
    if (index >= gens.size() || !gens[index] || !R::IsLive(gens[index])) return false;
    void* gen = gens[index];
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(gen), L"openDoor");
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<bool>(L"open", open);
    return ue_wrap::Call(gen, f);
}

sg::Verdict OnGenOpenDoorPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || c.fromOurCode || !c.object) return sg::Verdict::Run;
    const int32_t idx = ue_wrap::generator::IndexOf(c.object);
    if (idx < 0) return sg::Verdict::Run;
    static R::ParamOffset sOpen{L"open"};
    const int32_t off = c.function ? sOpen.Of(c.function) : -1;
    const bool open = (off >= 0 && c.locals) ? (*(c.locals + off) != 0) : true;
    if (s->role() == coop::net::Role::Client) {
        CoverIntentPayload p{};
        p.kind = coop::net::cover_kind::kGenDoor;
        p.op = open ? 1u : 0u;
        p.index = static_cast<uint8_t>(idx);
        s->SendReliableToSlot(0, ReliableKind::CoverIntent, &p, sizeof(p));
        return sg::Verdict::Cancel;
    }
    CoverStatePayload st{};
    st.kind = coop::net::cover_kind::kGenDoor;
    st.index = static_cast<uint8_t>(idx);
    st.mask = open ? 1u : 0u;
    s->SendReliable(ReliableKind::CoverState, &st, sizeof(st));
    return sg::Verdict::Run;
}

void BroadcastDeskMask(coop::net::Session& s, int onlySlot) {
    if (!DP::EnsureResolved()) return;
    DP::Masks st{};
    if (!DP::Read(st)) return;
    CoverStatePayload p{};
    p.kind = coop::net::cover_kind::kDeskPanel;
    p.mask = st.on;
    if (onlySlot >= 0) s.SendReliableToSlot(onlySlot, ReliableKind::CoverState, &p, sizeof(p));
    else               s.SendReliable(ReliableKind::CoverState, &p, sizeof(p));
    g_lastDeskMask = st.on;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowUnscrewPanel, 0x43565550, nullptr, &OnUnscrewPost);
        sg::WatchName(kRowUpdPanels,    0x43565554, nullptr, &OnUpdPanelsPost);
        sg::WatchName(kRowGenOpenDoor,  0x43564744, &OnGenOpenDoorPre, nullptr);
        UE_LOGI("cover_sync: B09.7 desk panels & generator doors watches registered");
    }
}

void Tick(coop::net::Session& session) {
    if (!GT::IsGameThread() || !session.connected() || session.role() != coop::net::Role::Host) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextPoll) return;
    g_nextPoll = now + std::chrono::seconds(1);
    if (!DP::EnsureResolved()) return;
    DP::Masks st{};
    if (!DP::Read(st)) return;
    if (st.on != g_lastDeskMask) {
        BroadcastDeskMask(session, -1);
    }
}

void OnIntent(coop::net::Session& session, const CoverIntentPayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || session.role() != coop::net::Role::Host || senderSlot < 1) return;
    if (p.kind == coop::net::cover_kind::kDeskPanel) {
        DP::WriteTakeOff(false);
        BroadcastDeskMask(session, -1);
    } else if (p.kind == coop::net::cover_kind::kGenDoor) {
        const bool open = p.op != 0;
        CallGenOpenDoor(p.index, open);
        CoverStatePayload st{};
        st.kind = coop::net::cover_kind::kGenDoor;
        st.index = p.index;
        st.mask = open ? 1u : 0u;
        session.SendReliable(ReliableKind::CoverState, &st, sizeof(st));
    }
}

void OnState(const CoverStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || senderSlot != 0) return;
    if (p.kind == coop::net::cover_kind::kDeskPanel) {
        if (!DP::EnsureResolved()) return;
        DP::Masks cur{};
        if (DP::Read(cur) && cur.on != p.mask) {
            DP::Masks next = cur;
            next.on = p.mask;
            DP::Write(next);
            DP::WriteTakeOff(false);
            DP::CallUpdPanels();
            g_lastDeskMask = p.mask;
        }
    } else if (p.kind == coop::net::cover_kind::kGenDoor) {
        CallGenOpenDoor(p.index, p.mask != 0);
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    BroadcastDeskMask(*s, peerSlot);
}

void OnDisconnect() {
    g_lastDeskMask = 0xFF;
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::cover_sync
