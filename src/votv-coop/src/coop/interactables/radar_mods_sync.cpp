// coop/interactables/radar_mods_sync.cpp -- see coop/interactables/radar_mods_sync.h (RAW-183).

#include "coop/interactables/radar_mods_sync.h"

#include "coop/element/intent_authority.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/desk/radar_mods.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <chrono>
#include <cstring>

namespace coop::radar_mods_sync {
namespace {

namespace RM = ue_wrap::radar_mods;
namespace GT = ue_wrap::game_thread;
namespace sg = ue_wrap::script_gate;
using coop::net::RadarModsStatePayload;
using coop::net::ReliableKind;
namespace op = coop::net::radar_mods_op;

UE_FACT_FN(kRowSetUpgSlot, "radar_mods_sync", L"panel_radar_C", L"setUpgSlot", Declared);
UE_FACT_FN(kRowAction,     "radar_mods_sync", L"panel_radar_C", L"actionOptionIndex", Declared);

constexpr int kTagPlug   = 0x524D504C;  // 'RMPL'
constexpr int kTagAction = 0x524D4143;  // 'RMAC'
constexpr float kReachUU = 400.0f;

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
bool g_haveLast = false;
uint8_t g_last[RM::kSlots]{};
uint8_t g_before[RM::kSlots]{};
bool g_haveBefore = false;
std::chrono::steady_clock::time_point g_nextPoll{};

void BroadcastCanonical(coop::net::Session* s, int onlySlot = -1) {
    uint8_t cur[RM::kSlots]{};
    if (!RM::ReadArray(cur)) return;
    RadarModsStatePayload p{};
    p.op = op::kCanonical;
    p.count = RM::kSlots;
    std::memcpy(p.mods, cur, RM::kSlots);
    if (onlySlot >= 0)
        s->SendReliableToSlot(onlySlot, ReliableKind::RadarModsState, &p, sizeof(p));
    else
        s->SendReliable(ReliableKind::RadarModsState, &p, sizeof(p));
    std::memcpy(g_last, cur, RM::kSlots);
    g_haveLast = true;
}

sg::Verdict OnPre(const sg::Call& c) {
    if (!RM::EnsureResolved() || c.object != RM::Instance()) return sg::Verdict::Run;
    g_haveBefore = RM::ReadArray(g_before);
    return sg::Verdict::Run;
}

void OnPost(const sg::Call& c) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected() || !g_haveBefore) return;
    g_haveBefore = false;
    if (c.object != RM::Instance()) return;
    uint8_t after[RM::kSlots]{};
    if (!RM::ReadArray(after)) return;
    if (std::memcmp(g_before, after, RM::kSlots) == 0) return;

    if (s->role() == coop::net::Role::Host) {
        BroadcastCanonical(s);
        return;
    }
    for (int i = 0; i < RM::kSlots; ++i) {
        if (g_before[i] == after[i]) continue;
        RadarModsStatePayload p{};
        p.slot = static_cast<uint8_t>(i);
        p.op = after[i] != 0 ? op::kPlug : op::kUnplug;
        p.modByte = after[i] != 0 ? after[i] : g_before[i];
        s->SendReliableToSlot(0, ReliableKind::RadarModsState, &p, sizeof(p));
        UE_LOGI("radar_mods: CLIENT sent %s slot=%d mod=%u",
                p.op == op::kPlug ? "plug" : "unplug", i, static_cast<unsigned>(p.modByte));
    }
}

void EnsureWatched() {
    if (g_watched) return;
    g_watched = true;
    const bool a = sg::WatchName(kRowSetUpgSlot, kTagPlug, &OnPre, &OnPost);
    const bool b = sg::WatchName(kRowAction, kTagAction, &OnPre, &OnPost);
    if (a && b) UE_LOGI("radar_mods: watches registered (RAW-183)");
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
    if (!RM::EnsureResolved()) return;
    uint8_t cur[RM::kSlots]{};
    if (!RM::ReadArray(cur)) return;
    if (!g_haveLast || std::memcmp(g_last, cur, RM::kSlots) != 0) {
        BroadcastCanonical(&session);
    }
}

void OnPacket(coop::net::Session& session, const RadarModsStatePayload& p, uint8_t senderSlot) {
    if (!GT::IsGameThread() || !RM::EnsureResolved()) return;
    void* radar = RM::Instance();
    if (!radar) return;

    if (session.role() == coop::net::Role::Host) {
        if (senderSlot < 1 || senderSlot >= coop::net::kMaxPeers || p.slot >= RM::kSlots) return;
        const auto target = coop::element::IntentTarget::ForClientIntent(session, senderSlot, kReachUU);
        if (!target.Authorize(radar)) {
            BroadcastCanonical(&session, senderSlot);
            return;
        }
        uint8_t cur[RM::kSlots]{};
        if (!RM::ReadArray(cur)) return;
        if (p.op == op::kPlug && cur[p.slot] == 0 && p.modByte >= 22 && p.modByte <= 26) {
            cur[p.slot] = p.modByte;
            RM::WriteArray(cur);
            RM::CallUpdModules();
            BroadcastCanonical(&session);
        } else if (p.op == op::kUnplug && cur[p.slot] != 0) {
            cur[p.slot] = 0;
            RM::WriteArray(cur);
            RM::CallUpdModules();
            BroadcastCanonical(&session);
        } else {
            BroadcastCanonical(&session, senderSlot);
        }
        return;
    }

    if (senderSlot != 0) return;
    if (p.op == op::kCanonical && p.count == RM::kSlots) {
        RM::WriteArray(p.mods);
        RM::CallUpdModules();
        std::memcpy(g_last, p.mods, RM::kSlots);
        g_haveLast = true;
        UE_LOGI("radar_mods: CLIENT applied [%u,%u,%u,%u]",
                p.mods[0], p.mods[1], p.mods[2], p.mods[3]);
    }
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (RM::EnsureResolved()) BroadcastCanonical(s, peerSlot);
}

void OnWorldChange() {
    g_haveLast = false;
    g_haveBefore = false;
    RM::ResetCache();
}

void OnDisconnect() {
    g_haveLast = false;
    g_haveBefore = false;
    RM::ResetCache();
    g_session.store(nullptr, std::memory_order_release);
}

}  // namespace coop::radar_mods_sync
