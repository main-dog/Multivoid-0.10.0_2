// coop/interactables/desk_short_sync.cpp -- analogDScreenTest_C::shortCircuit sync (RAW-519).
#include "coop/interactables/desk_short_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/desk/console_desk.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>

namespace coop::desk_short_sync {
namespace {

namespace sg = ue_wrap::script_gate;
namespace CD = ue_wrap::console_desk;
namespace GT = ue_wrap::game_thread;

UE_FACT_FN(kRowShortCircuit, "desk_short_sync", L"analogDScreenTest_C", L"shortCircuit", Declared);
constexpr int kTagShort = 0x44534854;  // 'DSHT'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_replaying = false;

sg::Verdict OnShortPre(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || g_replaying || c.fromOurCode) return sg::Verdict::Run;
    if (s->role() == coop::net::Role::Host) {
        coop::net::DeskShortStatePayload p{2};
        s->SendReliable(coop::net::ReliableKind::DeskShortState, &p, sizeof(p));
        UE_LOGI("desk_short: HOST broadcasting shortCircuit");
        return sg::Verdict::Run;
    }
    coop::net::DeskShortStatePayload p{1};
    s->SendReliableToSlot(0, coop::net::ReliableKind::DeskShortState, &p, sizeof(p));
    UE_LOGI("desk_short: CLIENT forwarding shortCircuit intent to host");
    return sg::Verdict::Cancel;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched) {
        g_watched = true;
        sg::WatchName(kRowShortCircuit, kTagShort, &OnShortPre, nullptr);
    }
}

void OnPacket(coop::net::Session& session, const coop::net::DeskShortStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || !CD::EnsureResolved()) return;
    void* desk = CD::Instance();
    if (!desk) return;
    const auto fn = ue_wrap::facts::Resolve(kRowShortCircuit);
    if (!fn) return;
    if (session.role() == coop::net::Role::Host) {
        if (senderSlot < 1 || p.op != 1) return;
        const auto auth = coop::element::IntentTarget::ForClientIntent(session, senderSlot, 500.0f).Authorize(desk);
        if (!auth) return;
        coop::net::DeskShortStatePayload bc{2};
        session.SendReliable(coop::net::ReliableKind::DeskShortState, &bc, sizeof(bc));
        g_replaying = true;
        ue_wrap::ParamFrame f(fn.Fn());
        if (f.valid()) ue_wrap::Call(desk, f);
        g_replaying = false;
        UE_LOGI("desk_short: HOST executed slot=%u shortCircuit", static_cast<unsigned>(senderSlot));
        return;
    }
    if (senderSlot != 0 || p.op != 2) return;
    g_replaying = true;
    ue_wrap::ParamFrame f(fn.Fn());
    if (f.valid()) ue_wrap::Call(desk, f);
    g_replaying = false;
    UE_LOGI("desk_short: CLIENT replayed host shortCircuit");
}

void OnDisconnect() {
    g_replaying = false;
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::desk_short_sync
