// coop/interactables/serverbox_sync.cpp -- see coop/interactables/serverbox_sync.h.
//
// The engine's break state -- the box's IsBroken, damaged and minigame, the notify-free check() it re-skins from, the
// farm's three totals, the verbs and the repair widget -- is ue_wrap/devices/serverbox's; this lane owns the wire half:
// the row, its width, the poll, the repair intent and who may author any of it.

#include "coop/interactables/serverbox_sync.h"

#include "coop/element/intent_authority.h"  // IntentTarget: a repair's presser within reach of its box
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"  // kMaxPeers
#include "coop/player/roster_ledger.h"     // PerSlotState

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/serverbox.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/economy.h"           // AddPoints and the saveSlot: the repair reward, paid on the host
#include "ue_wrap/engine/world_identity.h"   // Generation, the baseline's anchor
#include "ue_wrap/world/world_singleton.h"   // Gamemode, its other anchor

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::serverbox_sync {
namespace {

namespace R  = ue_wrap::reflection;
namespace GT = ue_wrap::game_thread;
namespace SB = ue_wrap::serverbox;
namespace sg = ue_wrap::script_gate;

std::atomic<coop::net::Session*> g_session{nullptr};
Counts g_counts;

constexpr int       kMaxServers     = 256;   // RAW-312/314: DeviceKey-addressed cap
constexpr long long kPollIntervalMs = 1000;
constexpr float     kRepairReachUU  = 400.0f;  // the repair widget is used standing at the box
constexpr auto      kSayEvery       = std::chrono::seconds(10);

UE_FACT_FN(kRowBreakServer, "serverbox_sync", L"serverBox_C", L"breakServer", Declared);
UE_FACT_FN(kRowBreakType, "serverbox_sync", L"serverBox_C", L"break_type", Declared);
UE_FACT_FN(kRowFix, "serverbox_sync", L"serverBox_C", L"fix", Declared);
UE_FACT_FN(kRowAddPoints, "serverbox_sync", L"lib_C", L"addPoints", Declared);
constexpr int kTagBreak = 0x53424231;  // 'SBB1'
constexpr int kTagType  = 0x53425432;  // 'SBT2'
constexpr int kTagFix   = 0x53424633;  // 'SBF3'

coop::net::Session* ClientSession() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->connected() && s->role() == coop::net::Role::Client ? s : nullptr;
}
coop::net::Session* HostSession() {
    auto* s = g_session.load(std::memory_order_acquire);
    return s && s->connected() && s->role() == coop::net::Role::Host ? s : nullptr;
}

long long NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// The box list has one owner, ue_wrap/devices/serverbox: this lane keeps only its own cap, the row's width.
int32_t ReadServers(std::vector<void*>& out) {
    out.clear();
    const int32_t num = static_cast<int32_t>(SB::ReadServers(out));
    if (num > kMaxServers) out.resize(kMaxServers);
    return num;
}

// Snapshot of all servers, serialized into DeviceKeyHash-addressed pages (RAW-314).
struct FullServerState {
    int32_t brokenServers = 0;
    float   effCalc = 0.f;
    float   effDownl = 0.f;
    float   timeBest = 0.f;
    std::vector<coop::net::ServerStateEntry> entries;
    bool operator==(const FullServerState& o) const {
        if (brokenServers != o.brokenServers || timeBest != o.timeBest) return false;
        if (std::fabs(effCalc - o.effCalc) > 0.005f || std::fabs(effDownl - o.effDownl) > 0.005f) return false;
        if (entries.size() != o.entries.size()) return false;
        return entries.empty() || std::memcmp(entries.data(), o.entries.data(),
                                              entries.size() * sizeof(coop::net::ServerStateEntry)) == 0;
    }
};

bool ReadFullState(FullServerState& out) {
    SB::Aggregates agg;
    if (!SB::ReadAggregates(agg)) return false;
    std::vector<void*> servers;
    ReadServers(servers);
    out.entries.clear();
    out.entries.reserve(servers.size());
    const bool repair = SB::EnsureRepairResolved();
    for (void* sb : servers) {
        if (!sb || !R::IsLive(sb)) continue;
        const uint64_t kh = SB::DeviceKeyHash(sb);
        if (kh == 0) continue;
        coop::net::ServerStateEntry e{};
        e.keyHash = kh;
        if (SB::ReadIsBroken(sb)) e.flags |= 1u;
        SB::RepairState r;
        if (repair && SB::ReadRepairState(sb, r)) {
            if (r.damaged) e.flags |= 2u;
            e.minigame = static_cast<uint8_t>(r.minigame);
        }
        out.entries.push_back(e);
    }
    out.brokenServers = agg.brokenServers;
    out.effCalc = agg.efficiencyCalc;
    out.effDownl = agg.efficiencyDownload;
    if (!SB::ReadRepairBest(out.timeBest) || !std::isfinite(out.timeBest)) out.timeBest = 0.f;
    return true;
}

uint32_t g_polledWorldGen = 0;
void* g_polledGm = nullptr;
bool  g_primed = false;
FullServerState g_last{};
uint32_t g_seq = 1;
long long g_lastPollMs = 0;

bool SendFullState(coop::net::Session* s, const FullServerState& fs, int onlySlot) {
    const size_t total = fs.entries.size();
    const size_t cap = static_cast<size_t>(coop::net::kServerStatePageCap);
    const uint8_t pageCount = static_cast<uint8_t>(total == 0 ? 1 : (total + cap - 1) / cap);
    const uint32_t seq = ++g_seq;
    bool allOk = true;
    for (uint8_t pg = 0; pg < pageCount; ++pg) {
        coop::net::ServerStatePayload p{};
        p.brokenServers = fs.brokenServers;
        p.effCalc = fs.effCalc;
        p.effDownl = fs.effDownl;
        p.timeBest = fs.timeBest;
        p.page = pg;
        p.pageCount = pageCount;
        p.totalCount = static_cast<uint8_t>(total > 255 ? 255 : total);
        p.seq = seq;
        const size_t start = static_cast<size_t>(pg) * cap;
        const size_t n = start < total ? (total - start < cap ? total - start : cap) : 0;
        p.count = static_cast<uint8_t>(n);
        for (size_t i = 0; i < n; ++i) p.entries[i] = fs.entries[start + i];
        const bool ok = (onlySlot >= 0)
            ? s->SendReliableToSlot(onlySlot, coop::net::ReliableKind::ServerState, &p, sizeof(p))
            : s->SendReliable(coop::net::ReliableKind::ServerState, &p, sizeof(p));
        allOk = allOk && ok;
    }
    return allOk;
}

void BroadcastIfChanged(coop::net::Session* s, const char* why) {
    FullServerState cur;
    if (!ReadFullState(cur) || cur == g_last) return;
    g_last = cur;
    if (SendFullState(s, cur, -1))
        UE_LOGI("serverbox_sync: host broadcast, %s (broken=%d count=%zu)", why,
                cur.brokenServers, cur.entries.size());
    else
        UE_LOGW("serverbox_sync: host broadcast send FAILED (broken=%d)", cur.brokenServers);
}

bool SendStateTo(coop::net::Session* s, int slot) {
    FullServerState cur;
    return ReadFullState(cur) && SendFullState(s, cur, slot);
}

void ApplyState(const coop::net::ServerStatePayload& p) {
    SB::Aggregates agg;
    agg.brokenServers      = p.brokenServers;
    agg.efficiencyCalc     = p.effCalc;
    agg.efficiencyDownload = p.effDownl;
    if (!SB::WriteAggregates(agg)) return;
    if (std::isfinite(p.timeBest) && p.timeBest >= 0.f) SB::WriteRepairBest(p.timeBest);
    const bool repair = SB::EnsureRepairResolved();
    int reskinned = 0;
    const uint8_t take = p.count <= coop::net::kServerStatePageCap ? p.count : coop::net::kServerStatePageCap;
    for (uint8_t i = 0; i < take; ++i) {
        const auto& e = p.entries[i];
        void* sb = SB::FindByDeviceKeyHash(e.keyHash);
        if (!sb || !R::IsLive(sb)) continue;
        if (repair) {
            SB::RepairState r;
            r.damaged = (e.flags & 2u) != 0;
            r.minigame = e.minigame;
            SB::WriteRepairState(sb, r);
        }
        const bool desired = (e.flags & 1u) != 0;
        if (SB::ReadIsBroken(sb) == desired) continue;
        if (SB::ApplyBreak(sb, desired)) ++reskinned;
    }
    if (reskinned)
        UE_LOGI("serverbox_sync: client applied host page %u/%u (broken=%d, %d server(s) re-skinned)",
                p.page, p.pageCount, p.brokenServers, reskinned);
}

// ---- the verbs at the gate ------------------------------------------------------------------------
std::chrono::steady_clock::time_point g_nextBreakSay{}, g_nextFixSay{};
coop::roster_ledger::PerSlotState<std::chrono::steady_clock::time_point> g_nextRefusedSay;

bool SayNow(std::chrono::steady_clock::time_point& next) {
    const auto now = std::chrono::steady_clock::now();
    if (now < next) return false;
    next = now + kSayEvery;
    return true;
}

std::wstring CallerName(const sg::Call& call) {
    return call.callerFunction ? R::ToString(R::NameOf(call.callerFunction)) : std::wstring(L"ProcessEvent");
}

// CLIENT: a break is the host's world event or its save's; the host's row brings it.
sg::Verdict OnBreakPre(const sg::Call& call) {
    if (!ClientSession()) return sg::Verdict::Run;
    ++g_counts.refusedBreaks;
    if (SayNow(g_nextBreakSay))
        UE_LOGI("serverbox_sync: this client's own %ls refused (called from %ls; %llu refused) -- the break is the "
                "host's", call.tag == kTagType ? kRowBreakType.Name() : kRowBreakServer.Name(),
                CallerName(call).c_str(),
                static_cast<unsigned long long>(g_counts.refusedBreaks));
    return sg::Verdict::Cancel;
}

// The minigame's reward, read from ui_serverMinigame's end(correct): a box broken by damage pays nothing;
// any other pays SelectInt(50, 15, isLol) and runs fix; then a solve time under saveSlot.servertimeBest
// pays SelectInt(100, 30, isLol) more, and the best becomes the time (the first solve only sets it).
constexpr int32_t kRewardPlain = 15, kRewardLol = 50, kRecordPlain = 30, kRecordLol = 100;

// CLIENT: the widget's own fields the reward reads, at the moment its fix is sent.
void ReadWidgetReward(void* widget, coop::net::ServerRepairPayload& p) {
    bool lol = false;
    float t = 0.f;
    if (!SB::ReadRepairReward(widget, lol, t)) {
        UE_LOGW("serverbox_sync: the repair widget's isLol/time did not resolve -- the host fixes without the reward");
        return;
    }
    p.flags = static_cast<uint8_t>(coop::net::kRepairSettles | (lol ? coop::net::kRepairLol : 0));
    const float ds = std::isfinite(t) && t > 0.f ? t * 10.f + 0.5f : 0.f;
    p.timeDs = static_cast<uint16_t>(ds >= 65535.f ? 65535.f : ds);
}

// CLIENT: the widget's points are the host's to pay with the fix, so its own credit is refused here: the
// shared balance would take it, then drop it when the host's row lands, and the host's later payment showed
// as the difference (a +15 reward, then +60 from the task, read +45).
uint64_t g_rewardsRefused = 0;
std::chrono::steady_clock::time_point g_nextRewardSay{};
sg::Verdict OnRewardPre(const sg::Call& call) {
    if (!ClientSession() || !SB::IsRepairWidget(call.callerObject)) return sg::Verdict::Run;
    ++g_rewardsRefused;
    if (SayNow(g_nextRewardSay))
        UE_LOGI("serverbox_sync: this client's repair reward refused (%llu) -- the host pays it with the fix",
                static_cast<unsigned long long>(g_rewardsRefused));
    return sg::Verdict::Cancel;
}

// The lol mode and the solve time are the client's report: the host cannot see the minigame, so it bounds what it
// takes (bounds apply to clients). A time under this settles no record and leaves the host's best alone -- one
// impossible time written there would sit out of every honest solve's reach for the life of the save. One second
// is an assumption, not a measurement: no solve of the eight puzzles has been timed, and the bound only has to
// sit under the fastest honest one.
constexpr uint16_t kMinSolveDs = 10;

// HOST: the reward of a client's repair the host just ran, as the widget computes it, from the host's own
// box and saveSlot. Returns the base reward paid; `record` gets the record bonus paid.
int32_t PayRepairReward(const coop::net::ServerRepairPayload& p, bool damaged, int32_t& record) {
    record = 0;
    if (!(p.flags & coop::net::kRepairSettles) || damaged) return 0;
    const bool lol = (p.flags & coop::net::kRepairLol) != 0;
    const int32_t reward = lol ? kRewardLol : kRewardPlain;
    if (!ue_wrap::economy::AddPoints(reward)) return 0;
    if (p.timeDs < kMinSolveDs) return reward;   // no time, or none a hand makes: the reward, no record
    float best = 0.f;
    if (!SB::ReadRepairBest(best)) return reward;
    const float t = static_cast<float>(p.timeDs) / 10.f;
    const int32_t bonus = lol ? kRecordLol : kRecordPlain;
    if (t < best && ue_wrap::economy::AddPoints(bonus)) record = bonus;
    SB::WriteRepairBest(best == 0.f ? t : std::fmin(best, t));
    return reward;
}

// CLIENT: its player's repair, the gamemode's repair widget calling fix, goes to the host; any other fix is refused.
sg::Verdict OnFixPre(const sg::Call& call) {
    auto* s = ClientSession();
    if (!s) return sg::Verdict::Run;
    if (!SB::IsRepairWidget(call.callerObject)) {
        ++g_counts.refusedFixes;
        if (SayNow(g_nextFixSay))
            UE_LOGI("serverbox_sync: this client's own fix refused (called from %ls; %llu refused) -- a repair is the "
                    "host's", CallerName(call).c_str(), static_cast<unsigned long long>(g_counts.refusedFixes));
        return sg::Verdict::Cancel;
    }
    const uint64_t kh = SB::DeviceKeyHash(call.object);
    if (kh == 0) {
        UE_LOGW("serverbox_sync: this player's repair names a box with empty DeviceKey -- not sent");
        return sg::Verdict::Cancel;
    }
    coop::net::ServerRepairPayload p{};
    p.keyHash = kh;
    ReadWidgetReward(call.callerObject, p);
    g_counts.lastSentLol = (p.flags & coop::net::kRepairLol) != 0;
    if (s->SendReliableToSlot(0, coop::net::ReliableKind::ServerRepair, &p, sizeof(p))) ++g_counts.repairsSent;
    UE_LOGI("serverbox_sync: this player's repair of box key=0x%llX sent to the host (%llu sent)",
            static_cast<unsigned long long>(kh), static_cast<unsigned long long>(g_counts.repairsSent));
    return sg::Verdict::Cancel;
}

struct Watch {
    const ue_wrap::facts::Function* row;
    int            tag;
    sg::PreFn      pre;
    bool           registered = false;
    bool           settled = false;
};
Watch g_watches[] = {
    {&kRowBreakServer, kTagBreak, &OnBreakPre},
    {&kRowBreakType, kTagType, &OnBreakPre},
    {&kRowFix, kTagFix, &OnFixPre},
    {&kRowAddPoints, 0x53425034 /* 'SBP4' */, &OnRewardPre},
};
bool g_watchesSettled = false;

void DriveWatches() {
    if (g_watchesSettled) return;
    sg::ResolvePendingNames();
    bool all = true;
    for (Watch& w : g_watches) {
        if (w.settled) continue;
        if (!w.registered) {
            w.registered = sg::WatchName(*w.row, w.tag, w.pre, nullptr);
            if (!w.registered) {
                w.settled = true;
                UE_LOGE("serverbox_sync: the gate took no watch on %ls::%ls -- a client authors that verb",
                        w.row->Class(), w.row->Name());
                continue;
            }
        }
        if (sg::NameWatchSettled(*w.row, w.tag)) {
            w.settled = true;
            if (sg::NameWatchLive(*w.row, w.tag)) UE_LOGI("serverbox_sync: the watch on %ls::%ls is live",
                                                           w.row->Class(), w.row->Name());
            else UE_LOGE("serverbox_sync: the watch on %ls::%ls settled dead -- a client authors that verb",
                         w.row->Class(), w.row->Name());
            continue;
        }
        all = false;
    }
    g_watchesSettled = all;
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    DriveWatches();
}

void Tick() {
    if (!GT::IsGameThread()) return;
    DriveWatches();
    auto* s = HostSession();
    if (!s) return;
    const long long now = NowMs();
    if (now - g_lastPollMs < kPollIntervalMs) return;
    g_lastPollMs = now;
    if (!SB::EnsureBreakResolved()) return;
    // A world or save reload minted a new gamemode with its world -> the baseline is meaningless; re-prime silently
    // (a prime must never masquerade as an edge; the join edge and the next real transition deliver state). The
    // gamemode is the anchor as much as the generation: in a travel the world reads unknown for a while, and a
    // gamemode swapped inside it keeps the generation.
    const uint32_t gen = ue_wrap::world_identity::Generation();
    void* const gm = ue_wrap::world_singleton::Gamemode();
    if (gen != g_polledWorldGen || gm != g_polledGm || !g_primed) {
        FullServerState fs;
        if (!ReadFullState(fs)) return;
        g_polledWorldGen = gen; g_polledGm = gm; g_primed = true; g_last = std::move(fs);
        return;
    }
    BroadcastIfChanged(s, "a change");
}

void QueueConnectBroadcastForSlot(int slot) {
    auto* s = HostSession();
    if (!s || slot < 0 || slot >= static_cast<int>(coop::players::kMaxPeers)) return;
    if (!SB::EnsureBreakResolved()) return;  // no world yet -> the first transition delivers state
    // Unconditional (even all-healthy): the joiner's load ran none of the verbs; this row is its state.
    if (SendStateTo(s, slot)) UE_LOGI("serverbox_sync: connect-snapshot sent to slot %d", slot);
    else UE_LOGW("serverbox_sync: connect-snapshot to slot %d send FAILED", slot);
}

void OnReliable(const coop::net::ServerStatePayload& payload) {
    if (!GT::IsGameThread()) {
        UE_LOGW("serverbox_sync: OnReliable off-game-thread -- dropping");
        return;
    }
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->connected()) return;  // from the host alone: its receive edge refuses a client's copy
    if (!SB::EnsureBreakResolved()) {
        UE_LOGW("serverbox_sync: ServerState arrived before resolution -- dropped (the next host change / "
                "connect-snapshot re-delivers)");
        return;
    }
    ApplyState(payload);
}

void OnRepair(const coop::net::ServerRepairPayload& payload, int senderPeerSlot) {
    if (!GT::IsGameThread()) {
        UE_LOGW("serverbox_sync: OnRepair off-game-thread -- dropping");
        return;
    }
    auto* s = HostSession();
    if (!s || senderPeerSlot < 1 || senderPeerSlot >= static_cast<int>(coop::players::kMaxPeers)) return;
    if (!SB::EnsureBreakResolved() || !SB::EnsureRepairResolved()) return;
    const uint8_t slot = static_cast<uint8_t>(senderPeerSlot);
    void* box = SB::FindByDeviceKeyHash(payload.keyHash);
    const char* why = nullptr;
    SB::RepairState repair{};   // the damage flag the reward reads, taken before the fix clears it
    if (!box || !R::IsLive(box)) why = "no such box";
    else if (!SB::ReadIsBroken(box)) why = "the box is not broken here";
    else {
        const auto token = coop::element::IntentTarget::ForClientIntent(*s, slot, kRepairReachUU);
        if (!token.HasBody()) why = "the host has no body for that player";
        else if (const auto outcome = token.Authorize(box).outcome; outcome != coop::element::IntentOutcome::Ok)
            why = outcome == coop::element::IntentOutcome::NoTarget ? "the box's place did not read"
                                                                      : "the box is out of its reach";
        else if (!SB::ReadRepairState(box, repair) || !SB::CallFix(box)) why = "the box's fix did not run";
    }
    if (why) {
        ++g_counts.repairsRefused;
        SendStateTo(s, slot);
        if (SayNow(g_nextRefusedSay[slot]))
            UE_LOGI("serverbox_sync: slot %u's repair of box key=0x%llX refused (%s) -- answered with the host's row",
                    slot, static_cast<unsigned long long>(payload.keyHash), why);
        return;
    }
    ++g_counts.repairsRun;
    int32_t record = 0;
    const int32_t reward = PayRepairReward(payload, repair.damaged, record);
    g_counts.lastPaid = reward;
    g_counts.lastRecord = record;
    g_counts.lastPaidLol = (payload.flags & coop::net::kRepairLol) != 0;
    UE_LOGI("serverbox_sync: HOST ran slot %u's repair of box key=0x%llX (reward %d, record %d%s)", slot,
            static_cast<unsigned long long>(payload.keyHash), reward, record,
            (payload.flags & coop::net::kRepairSettles) ? "" : ", the sender sent no reward fields");
    BroadcastIfChanged(s, "a client's repair");
}

void OnDisconnect() {
    if (g_counts.refusedBreaks || g_counts.refusedFixes || g_counts.repairsSent || g_counts.repairsRun ||
        g_counts.repairsRefused)
        UE_LOGI("serverbox_sync: session end -- refused breaks=%llu fixes=%llu, repairs sent=%llu run=%llu "
                "refused=%llu", static_cast<unsigned long long>(g_counts.refusedBreaks),
                static_cast<unsigned long long>(g_counts.refusedFixes),
                static_cast<unsigned long long>(g_counts.repairsSent),
                static_cast<unsigned long long>(g_counts.repairsRun),
                static_cast<unsigned long long>(g_counts.repairsRefused));
    g_counts = Counts{};
    g_polledWorldGen = 0; g_polledGm = nullptr; g_primed = false;
    g_last = FullServerState{};
    g_lastPollMs = 0;
    g_session.store(nullptr, std::memory_order_release);
}

Counts LaneCounts() { return g_counts; }

}  // namespace coop::serverbox_sync
