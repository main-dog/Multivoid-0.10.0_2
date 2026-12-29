// coop/interactables/server_upgrade_sync.cpp -- see coop/interactables/server_upgrade_sync.h.

#include "coop/interactables/server_upgrade_sync.h"

#include "coop/element/element.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_element_tracker.h"
#include "coop/props/prop_lifecycle.h"  // DestroyLocalProp (echo-suppressed)

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/serverbox.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <chrono>
#include <vector>

namespace coop::server_upgrade_sync {
namespace {

namespace SB = ue_wrap::serverbox;
namespace R  = ue_wrap::reflection;
namespace sg = ue_wrap::script_gate;
using Clock = std::chrono::steady_clock;
using coop::net::ServerUpgradeStatePayload;

constexpr uint8_t kOpInstall   = 0;
constexpr uint8_t kOpTakeOut   = 1;
constexpr uint8_t kOpCanonical = 2;
constexpr uint8_t kOpDeny      = 3;

UE_FACT_FN(kRowPlayerUsedOn, "server_upgrade_sync", L"serverBox_C", L"playerUsedOn", Declared);
UE_FACT_FN(kRowActionOptionIndex, "server_upgrade_sync", L"serverBox_C", L"actionOptionIndex", Declared);
constexpr int kTagInstall = 0x53555049;  // 'SUPI'
constexpr int kTagTakeOut = 0x5355504F;  // 'SUPO'

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;

// A canonical that arrived before the servers resolved (a joiner's world-ready racing its load) waits here.
ServerUpgradeStatePayload g_parked{};
bool g_haveParked = false;
constexpr auto kParkedRetry = std::chrono::milliseconds(1000);
Clock::time_point g_nextParkedTry{};

// HOST: take-outs it refused, by sender, read by the client birth author to reap the prop the take-out
// handed over before its refusal landed. Bounded; the oldest record gives way.
struct DenyRec { uint8_t sender = 0xFF; Clock::time_point until{}; };
constexpr int kDenyRecs = 8;
constexpr auto kDenyTtl = std::chrono::seconds(10);
DenyRec g_denies[kDenyRecs];

uint64_t g_adopted = 0;  // canonicals written into this peer's boxes
HostCounts g_hostCounts{};  // [dev] client ops this host applied and refused
bool g_debugRefuse = false;  // [dev] the host refuses every client op
bool g_saidCap = false;      // a server list past the wire's cap, said once

// CLIENT: the upgrade this peer's last take-out handed over, and the box it came from, so a refusal of that
// take-out removes exactly it.
ue_wrap::CachedObjRef g_handed;
uint64_t g_handedKeyHash = 0;

// The actor in the local player's hand, or null.
void* HeldActor() {
    void* pawn = coop::players::Registry::Get().Local();
    ue_wrap::engine::MainPlayerGrabState gs{};
    return (pawn && ue_wrap::engine::ReadMainPlayerGrabState(pawn, gs)) ? gs.mainHand : nullptr;
}

// Every box's level as DeviceKeyHash entries (RAW-314).
struct UpgradeEntry { uint64_t keyHash; uint8_t level; };
bool ReadLevels(std::vector<UpgradeEntry>& out) {
    out.clear();
    std::vector<void*> servers;
    if (SB::ReadServers(servers) == 0) return false;
    const size_t n = servers.size() < 256 ? servers.size() : 256;
    if (n < servers.size() && !g_saidCap) {
        g_saidCap = true;
        UE_LOGW("server_upgrade: %zu servers, past cap 256 -- excess ignored", servers.size());
    }
    for (size_t i = 0; i < n; ++i) {
        if (!servers[i] || !R::IsLive(servers[i])) continue;
        const uint64_t kh = SB::DeviceKeyHash(servers[i]);
        int32_t lvl = 0;
        if (kh == 0 || !SB::ReadUpgrades(servers[i], lvl)) continue;
        out.push_back({kh, static_cast<uint8_t>(lvl < 0 ? 0 : (lvl > SB::kMaxUpgrades ? SB::kMaxUpgrades : lvl))});
    }
    return !out.empty();
}

void HostBroadcastCanonical(coop::net::Session* s, int onlySlot = -1) {
    std::vector<UpgradeEntry> entries;
    if (!ReadLevels(entries)) return;
    const size_t cap = static_cast<size_t>(coop::net::kServerUpgradePageCap);
    const uint8_t pageCount = static_cast<uint8_t>(entries.empty() ? 1 : (entries.size() + cap - 1) / cap);
    for (uint8_t pg = 0; pg < pageCount; ++pg) {
        ServerUpgradeStatePayload p{};
        p.op = kOpCanonical;
        p.page = pg;
        p.pageCount = pageCount;
        const size_t start = static_cast<size_t>(pg) * cap;
        const size_t n = start < entries.size() ? (entries.size() - start < cap ? entries.size() - start : cap) : 0;
        p.count = static_cast<uint8_t>(n);
        for (size_t i = 0; i < n; ++i) {
            p.entries[i].keyHash = entries[start + i].keyHash;
            p.entries[i].level = entries[start + i].level;
        }
        if (onlySlot >= 0)
            s->SendReliableToSlot(onlySlot, coop::net::ReliableKind::ServerUpgradeState, &p, sizeof(p));
        else
            s->SendReliable(coop::net::ReliableKind::ServerUpgradeState, &p, sizeof(p));
    }
}

void SendDeny(coop::net::Session* s, uint8_t author, uint8_t refused, uint64_t keyHash) {
    if (author == 0 || author >= coop::net::kMaxPeers) return;
    ServerUpgradeStatePayload d{};
    d.op = kOpDeny;
    d.refused = refused;
    d.targetKeyHash = keyHash;
    s->SendReliableToSlot(author, coop::net::ReliableKind::ServerUpgradeState, &d, sizeof(d));
    HostBroadcastCanonical(s, author);
}

bool AdoptCanonical(const ServerUpgradeStatePayload& p) {
    std::vector<void*> servers;
    if (SB::ReadServers(servers) == 0) return false;
    const uint8_t n = p.count <= coop::net::kServerUpgradePageCap ? p.count : coop::net::kServerUpgradePageCap;
    int changed = 0;
    for (uint8_t i = 0; i < n; ++i) {
        void* sb = SB::FindByDeviceKeyHash(p.entries[i].keyHash);
        if (!sb) continue;
        int32_t cur = 0;
        if (!SB::ReadUpgrades(sb, cur) || cur == p.entries[i].level) continue;
        if (SB::WriteUpgrades(sb, p.entries[i].level)) ++changed;
    }
    ++g_adopted;
    if (changed)
        UE_LOGI("server_upgrade: canonical page %u/%u adopted -- %d box(es) moved (n=%llu)",
                p.page, p.pageCount, changed, static_cast<unsigned long long>(g_adopted));
    return true;
}

// The two verbs, each body's entry reading its box's level and its exit sending what it changed. Neither
// runs the other, but a body can nest inside another watched body of the same box, so after a send every
// enclosing body's snapshot of that box moves to the level as sent, and a change is sent once.
struct InFlight {
    int     depth;  // the body's place on the gate's chain of watched bodies
    void*   stack;
    void*   box;
    int32_t before;
    void*   heldBefore;  // the local player's hand at the entry
};
std::vector<InFlight> g_inFlight;  // game thread only

// The gate's own chain is the scope: an entry at `depth` or deeper belongs to a body that ended without
// its exit (another watcher's Cancel, or a fault the firewall absorbed, skips every exit).
void DropFrom(int depth) {
    while (!g_inFlight.empty() && g_inFlight.back().depth >= depth) g_inFlight.pop_back();
}

sg::Verdict OnVerbPre(const sg::Call& call) {
    DropFrom(call.depth);
    int32_t lvl = 0;
    if (call.object && SB::ReadUpgrades(call.object, lvl))
        g_inFlight.push_back({call.depth, call.stack, call.object, lvl, HeldActor()});
    return sg::Verdict::Run;
}

void OnVerbPost(const sg::Call& call) {
    DropFrom(call.depth + 1);
    if (g_inFlight.empty() || g_inFlight.back().depth != call.depth || g_inFlight.back().stack != call.stack)
        return;  // its entry read no level
    const InFlight f = g_inFlight.back();
    g_inFlight.pop_back();
    int32_t live = 0;
    if (!SB::ReadUpgrades(f.box, live) || live == f.before) return;
    for (InFlight& outer : g_inFlight)
        if (outer.box == f.box) outer.before = live;
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected()) return;
    const uint64_t kh = SB::DeviceKeyHash(f.box);
    if (s->role() == coop::net::Role::Host) {
        UE_LOGI("server_upgrade: host box=0x%llX %d -> %d at its verb -- canonical broadcast",
                static_cast<unsigned long long>(kh), f.before, live);
        HostBroadcastCanonical(s);
        return;
    }
    if (kh == 0) {
        UE_LOGW("server_upgrade: a box moved %d -> %d but has empty DeviceKey -- not sent", f.before, live);
        return;
    }
    ServerUpgradeStatePayload p{};
    p.op = live > f.before ? kOpInstall : kOpTakeOut;
    p.targetKeyHash = kh;
    if (p.op == kOpTakeOut) {
        void* held = HeldActor();
        g_handed.Reset();
        if (held && held != f.heldBefore && SB::IsUpgradeClass(R::ClassOf(held))) g_handed.Set(held);
        g_handedKeyHash = kh;
    }
    s->SendReliableToSlot(0, coop::net::ReliableKind::ServerUpgradeState, &p, sizeof(p));
    UE_LOGI("server_upgrade: local %s box=0x%llX (%d -> %d) -- op to host",
            p.op == kOpInstall ? "INSTALL" : "TAKE-OUT",
            static_cast<unsigned long long>(kh), f.before, live);
}

void RecordDeny(uint8_t sender) {
    const auto now = Clock::now();
    DenyRec* slot = &g_denies[0];
    for (auto& d : g_denies) {
        if (d.sender == 0xFF || now >= d.until) { slot = &d; break; }
        if (d.until < slot->until) slot = &d;  // the bound: the oldest record gives way
    }
    *slot = {sender, now + kDenyTtl};
}

// The upgrade a refused take-out handed this client is a ghost. In the hand it goes as the box's own install
// consumes a held upgrade: its hand actor destroyed, and the game's holdActorDestroy_main takes it from its hotbar
// slot. Once out of the hand (dropped into the world before the refusal landed) the host reaps its birth, and here
// the untracked upgrades in reach of this player go.
void ClientRemoveTakeOutGhost(uint64_t keyHash) {
    void* handed = (g_handedKeyHash == keyHash) ? g_handed.Get() : nullptr;
    g_handed.Reset();
    g_handedKeyHash = 0;
    if (handed && handed == HeldActor()) {
        ue_wrap::engine::DestroyActor(handed);
        UE_LOGW("server_upgrade: take-out at box=0x%llX refused by the host -- the upgrade it handed over removed",
                static_cast<unsigned long long>(keyHash));
        return;
    }
    void* pawn = coop::players::Registry::Get().Local();
    ue_wrap::FVector at{};
    if (!pawn || !ue_wrap::engine::TryGetActorLocation(pawn, at)) return;
    struct Ctx { ue_wrap::FVector at; int swept; } ctx{at, 0};
    SB::ForEachUpgrade([](void* c, void* obj) {
        auto* x = static_cast<Ctx*>(c);
        if (obj == HeldActor()) return;
        if (coop::prop_element_tracker::GetPropElementIdForActor(obj) != coop::element::kInvalidId) return;
        ue_wrap::FVector p{};
        if (!ue_wrap::engine::TryGetActorLocation(obj, p)) return;
        const float dx = p.X - x->at.X, dy = p.Y - x->at.Y, dz = p.Z - x->at.Z;
        if (dx * dx + dy * dy + dz * dz > 500.f * 500.f) return;
        coop::prop_lifecycle::DestroyLocalProp(obj, /*deferred*/ true);
        ++x->swept;
    }, &ctx);
    UE_LOGW("server_upgrade: take-out at box=0x%llX refused by the host -- swept %d untracked upgrade(s) in reach",
            static_cast<unsigned long long>(keyHash), ctx.swept);
}

void HostApplyOp(coop::net::Session* s, const ServerUpgradeStatePayload& p, uint8_t senderSlot) {
    void* box = SB::FindByDeviceKeyHash(p.targetKeyHash);
    if (!box) {
        UE_LOGW("server_upgrade: host op=%u box=0x%llX from slot %u -- no such box, refused",
                p.op, static_cast<unsigned long long>(p.targetKeyHash), senderSlot);
        HostBroadcastCanonical(s, senderSlot);
        return;
    }
    int32_t lvl = 0;
    if (!SB::ReadUpgrades(box, lvl)) {
        HostBroadcastCanonical(s, senderSlot);
        return;
    }
    if (p.op == kOpInstall) {
        if (lvl >= SB::kMaxUpgrades || g_debugRefuse) {
            SendDeny(s, senderSlot, p.op, p.targetKeyHash);
            ++g_hostCounts.refused;
            ue_wrap::FVector at{};
            coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(senderSlot);
            void* body = rp ? rp->GetActor() : nullptr;
            bool placed = body && ue_wrap::engine::TryGetActorLocation(body, at);
            if (!placed && ue_wrap::engine::TryGetActorLocation(box, at)) {
                at.Z += 80.f;
                placed = true;
            }
            void* refund = placed ? SB::SpawnUpgradeProp(at) : nullptr;
            UE_LOGW("server_upgrade: install box=0x%llX from slot %u -- %s, denied + refund %s",
                    static_cast<unsigned long long>(p.targetKeyHash), senderSlot,
                    g_debugRefuse ? "the refusal probe" : "the box is full",
                    refund ? "spawned" : "NOT spawned (item lost)");
            return;
        }
        ++lvl;
    } else {
        if (lvl <= 0 || g_debugRefuse) {
            RecordDeny(senderSlot);
            SendDeny(s, senderSlot, p.op, p.targetKeyHash);
            ++g_hostCounts.refused;
            UE_LOGW("server_upgrade: take-out box=0x%llX from slot %u -- %s, deny sent",
                    static_cast<unsigned long long>(p.targetKeyHash), senderSlot,
                    g_debugRefuse ? "the refusal probe" : "raced (the box is empty)");
            return;
        }
        --lvl;
    }
    if (!SB::WriteUpgrades(box, lvl)) {
        UE_LOGW("server_upgrade: host write failed -- op=%u box=0x%llX not applied",
                p.op, static_cast<unsigned long long>(p.targetKeyHash));
        HostBroadcastCanonical(s, senderSlot);
        return;
    }
    HostBroadcastCanonical(s);
    if (p.op == kOpInstall) ++g_hostCounts.installs;
    else ++g_hostCounts.takeOuts;
    UE_LOGI("server_upgrade: host applied %s box=0x%llX from slot %u -> %d -- canonical broadcast",
            p.op == kOpInstall ? "install" : "take-out",
            static_cast<unsigned long long>(p.targetKeyHash), senderSlot, lvl);
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (!g_watched)
        g_watched = sg::WatchName(kRowPlayerUsedOn, kTagInstall, &OnVerbPre, &OnVerbPost) &&
                    sg::WatchName(kRowActionOptionIndex, kTagTakeOut, &OnVerbPre, &OnVerbPost);
}

void Tick() {
    if (!g_haveParked) return;
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running()) return;
    const auto now = Clock::now();
    if (now < g_nextParkedTry) return;
    g_nextParkedTry = now + kParkedRetry;
    if (!AdoptCanonical(g_parked)) return;
    g_haveParked = false;
    UE_LOGI("server_upgrade: parked canonical applied once the servers resolved");
}

void OnState(const ServerUpgradeStatePayload& p, uint8_t senderSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s) return;
    const bool isHost = (s->role() == coop::net::Role::Host);
    switch (p.op) {
    case kOpCanonical:
        if (isHost) return;  // the host IS the canonical
        if (senderSlot != 0) {
            UE_LOGW("server_upgrade: canonical from non-host slot=%u -- dropping", senderSlot);
            return;
        }
        if (!AdoptCanonical(p)) {
            g_parked = p;
            g_haveParked = true;
            UE_LOGI("server_upgrade: canonical parked (servers unresolved)");
            return;
        }
        g_haveParked = false;  // an older parked canonical is behind this one
        return;
    case kOpDeny:
        if (isHost || senderSlot != 0) return;
        if (p.refused == kOpInstall)
            UE_LOGW("server_upgrade: install box=0x%llX refused by the host -- its refund comes from the host",
                    static_cast<unsigned long long>(p.targetKeyHash));
        else
            ClientRemoveTakeOutGhost(p.targetKeyHash);
        return;
    case kOpInstall:
    case kOpTakeOut:
        if (!isHost) {
            UE_LOGW("server_upgrade: op=%u reached a client -- dropping", p.op);
            return;
        }
        HostApplyOp(s, p, senderSlot);
        return;
    default:
        return;
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    HostBroadcastCanonical(s, slot);
}

bool HostShouldReapUpgradeBirth(uint8_t senderSlot) {
    const auto now = Clock::now();
    for (auto& d : g_denies) {
        if (d.sender == senderSlot && now < d.until) {
            d = DenyRec{};  // one reap per refusal
            UE_LOGW("server_upgrade: an upgrade born on slot %u after its take-out was refused -- reaped",
                    senderSlot);
            return true;
        }
    }
    return false;
}

uint64_t CanonicalsAdopted() {
    return g_adopted;
}

HostCounts HostOpCounts() {
    return g_hostCounts;
}

void DebugRefuseOps(bool on) {
    if (on != g_debugRefuse) UE_LOGI("server_upgrade: [dev] the host %s client ops", on ? "refuses" : "applies");
    g_debugRefuse = on;
}

void OnDisconnect() {
    g_inFlight.clear();
    g_handed.Reset();
    g_handedKeyHash = 0;
    g_haveParked = false;
    for (auto& d : g_denies) d = DenyRec{};
    g_adopted = 0;
    g_hostCounts = HostCounts{};
    g_debugRefuse = false;
    g_saidCap = false;
}

}  // namespace coop::server_upgrade_sync
