// coop/dev/b15_drill.cpp -- Live verification drills & benchmarks for Block B15
// (performance, rest/pacing, nameplate trace cache, census, logs, keepalive, verdict JSON).
// Controlled via env VOTVCOOP_B15_DRILL in {solo_base, perf}.

#include "coop/dev/b15_drill.h"

#include "coop/creatures/npc_mirror.h"
#include "coop/creatures/npc_sync.h"
#include "coop/dev/race_barrier.h"
#include "coop/dev/spawn_npc.h"
#include "coop/net/session.h"
#include "coop/player/nameplate.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/core/walk_census.h"
#include "ue_wrap/engine/engine.h"

#include <windows.h>
#include <psapi.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace coop::dev::b15_drill {
namespace {

namespace E  = ue_wrap::engine;
namespace P  = ue_wrap::profile;
namespace R  = ue_wrap::reflection;
namespace RB = coop::dev::race_barrier;
using Clock = std::chrono::steady_clock;
using ue_wrap::FRotator;
using ue_wrap::FVector;

std::string Setting() {
    static int s_init = 0;
    static std::string s_mode;
    if (!s_init) {
        s_init = 1;
        char buf[32]{};
        if (const auto len = ::GetEnvironmentVariableA("VOTVCOOP_B15_DRILL", buf, sizeof(buf));
            len > 0 && len < sizeof(buf))
            s_mode = buf;
    }
    return s_mode;
}

double ProcessMemMB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (::K32GetProcessMemoryInfo(::GetCurrentProcess(),
                                  reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                  sizeof(pmc))) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

std::string FmtDouble(double v, int prec = 2) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return buf;
}

bool g_done = false;
int g_step = 0;
Clock::time_point g_phaseStart{};
Clock::time_point g_lastSample{};
bool g_haveLastSample = false;
std::vector<double> g_samplesMs;
uint64_t g_walksBase = 0;
uint64_t g_callsBase = 0;
double g_phaseElapsedSec = 0.0;
FVector g_baseLoc{};
FRotator g_baseRot{};
bool g_haveBase = false;
void* g_nearNpc = nullptr;
void* g_farNpc = nullptr;
int32_t g_nearNpcIdx = -1;
bool g_movedNearNpc = false;

void ResetSampleWindow(Clock::time_point now) {
    g_samplesMs.clear();
    g_samplesMs.reserve(1024);
    g_phaseStart = now;
    g_lastSample = now;
    g_haveLastSample = true;
    g_walksBase = ue_wrap::walk_census::ArrayWalkCountTotal();
    g_callsBase = R::CoopCallCountTotal();
}

void CollectSample(Clock::time_point now) {
    if (g_haveLastSample) {
        const double ms = std::chrono::duration<double, std::milli>(now - g_lastSample).count();
        if (ms > 0.0 && ms < 5000.0) g_samplesMs.push_back(ms);
    }
    g_lastSample = now;
    g_haveLastSample = true;
    g_phaseElapsedSec = std::chrono::duration<double>(now - g_phaseStart).count();
}

RB::FrameStatsSummary LogBench(const char* role, const char* phase) {
    const auto stats = RB::ComputeFramePercentiles(g_samplesMs);
    const double secs = g_phaseElapsedSec > 0.001 ? g_phaseElapsedSec : 1.0;
    const uint64_t dWalks = ue_wrap::walk_census::ArrayWalkCountTotal() - g_walksBase;
    const uint64_t dCalls = R::CoopCallCountTotal() - g_callsBase;
    const double memMB = ProcessMemMB();
    const int32_t objs = R::NumObjects();
    UE_LOGI("[B15-BENCH] role=%s phase=%s samples=%zu fps=%.1f p50=%.2f p95=%.2f p99=%.2f "
            "memMB=%.1f objs=%d walks=%.2f calls=%.1f",
            role, phase, stats.samples, stats.fps, stats.p50Ms, stats.p95Ms, stats.p99Ms,
            memMB, objs, static_cast<double>(dWalks) / secs, static_cast<double>(dCalls) / secs);
    return stats;
}

bool HasLivePuppet() {
    auto& reg = coop::players::Registry::Get();
    for (uint8_t slot = 1; slot < coop::players::kMaxPeers; ++slot) {
        if (coop::RemotePlayer* pp = reg.Puppet(slot)) {
            if (pp->valid() && pp->GetActor()) return true;
        }
    }
    return false;
}

// ---- SOLO BASELINE (RAW-591, Q-04, Q-11) ----
void StepSoloBase() {
    if (g_done) return;
    const auto now = Clock::now();
    void* local = coop::players::Registry::Get().Local();
    if (!local) return;

    if (g_step == 0) {
        if (g_phaseStart.time_since_epoch().count() == 0) {
            g_phaseStart = now;
            return;
        }
        if (std::chrono::duration<double>(now - g_phaseStart).count() < 3.0) return;
        g_haveBase = E::TryGetActorLocation(local, g_baseLoc);
        E::TryGetActorRotation(local, g_baseRot);
        ResetSampleWindow(now);
        g_step = 1;
        return;
    }

    if (g_step == 1) {
        CollectSample(now);
        if (g_phaseElapsedSec < 12.0) return;
        const auto baseStats = LogBench("SOLO", "base");
        if (g_haveBase) {
            FVector farLoc = g_baseLoc;
            farLoc.X += 45000.f;
            farLoc.Z += 500.f;
            E::TeleportTo(local, farLoc, g_baseRot);
        }
        ResetSampleWindow(now);
        g_step = 2;
        (void)baseStats;
        return;
    }

    if (g_step == 2) {
        CollectSample(now);
        if (g_phaseElapsedSec < 10.0) return;
        const auto farStats = LogBench("SOLO", "far");
        if (g_haveBase) E::TeleportTo(local, g_baseLoc, g_baseRot);
        const bool pass = farStats.samples >= 10 && farStats.p95Ms > 0.0;
        const std::string json = RB::FormatVerdictJson(
            "b15_solo_base", pass, pass ? "ok" : "insufficient_samples",
            {
                {"samples", std::to_string(farStats.samples)},
                {"fps", FmtDouble(farStats.fps, 1)},
                {"p95Ms", FmtDouble(farStats.p95Ms, 2)},
                {"memMB", FmtDouble(ProcessMemMB(), 1)},
            });
        UE_LOGI("[B15-SOLO] DONE %s verdict=%s", pass ? "PASS" : "FAIL", json.c_str());
        g_done = true;
    }
}

// ---- LAN PERF / REST / PACING / NAMEPLATE CACHE (RAW-113, RAW-114, RAW-680, RAW-591, Q-04) ----
void StepPerf(net::Session& session) {
    if (g_done) return;
    if (!session.connected()) return;
    const bool host = (session.role() == net::Role::Host);
    const char* role = host ? "HOST" : "CLIENT";
    const auto now = Clock::now();
    void* local = coop::players::Registry::Get().Local();
    if (!local) return;

    if (g_step == 0) {
        // Wait for world settle + puppet presence on both peers before starting base phase.
        if (host && !HasLivePuppet()) return;
        if (g_phaseStart.time_since_epoch().count() == 0) {
            g_phaseStart = now;
            return;
        }
        if (std::chrono::duration<double>(now - g_phaseStart).count() < 3.0) return;

        g_haveBase = E::TryGetActorLocation(local, g_baseLoc);
        E::TryGetActorRotation(local, g_baseRot);
        if (host && g_haveBase) {
            coop::npc_sync::ResetPoseStreamRestState();
            const FVector nearLoc{g_baseLoc.X + 350.f, g_baseLoc.Y, g_baseLoc.Z + 50.f};
            const FVector farLoc{g_baseLoc.X + 9500.f, g_baseLoc.Y, g_baseLoc.Z + 250.f};
            g_nearNpc = coop::dev::spawn_npc::SpawnAt(P::name::NpcClass_KerfurOmega, nearLoc);
            if (g_nearNpc) g_nearNpcIdx = R::InternalIndexOf(g_nearNpc);
            g_farNpc = coop::dev::spawn_npc::SpawnAt(P::name::NpcClass_KerfurOmega, farLoc);
            UE_LOGI("[B15-PERF] role=HOST spawned nearNpc=%p farNpc=%p", g_nearNpc, g_farNpc);
        }
        ResetSampleWindow(now);
        g_step = 1;
        return;
    }

    if (g_step == 1) {
        CollectSample(now);
        // Move the near NPC once mid-base so RAW-113 proves both suppression and immediate wake on move.
        if (host && !g_movedNearNpc && g_phaseElapsedSec >= 6.0) {
            g_movedNearNpc = true;
            if (g_nearNpc && g_nearNpcIdx >= 0 && R::IsLiveByIndex(g_nearNpc, g_nearNpcIdx)) {
                FVector cur{};
                if (E::TryGetActorLocation(g_nearNpc, cur)) {
                    cur.X += 150.f;
                    E::SetActorLocation(g_nearNpc, cur);
                    UE_LOGI("[B15-PERF] role=HOST moved nearNpc +150cm X");
                }
            }
        }
        if (g_phaseElapsedSec < 12.0) return;

        LogBench(role, "base");
        if (host) {
            uint64_t sent = 0, supp = 0, moved = 0;
            coop::npc_sync::DebugPoseStreamStats(sent, supp, moved);
            UE_LOGI("[B15-REST] role=HOST poseSent=%llu poseSuppressed=%llu poseMoved=%llu",
                    static_cast<unsigned long long>(sent),
                    static_cast<unsigned long long>(supp),
                    static_cast<unsigned long long>(moved));
        }
        if (g_haveBase) {
            FVector farLoc = g_baseLoc;
            farLoc.X += 45000.f;
            farLoc.Z += 500.f;
            E::TeleportTo(local, farLoc, g_baseRot);
        }
        ResetSampleWindow(now);
        g_step = 2;
        return;
    }

    if (g_step == 2) {
        CollectSample(now);
        if (g_phaseElapsedSec < 10.0) return;

        const auto farStats = LogBench(role, "far");
        if (g_haveBase) E::TeleportTo(local, g_baseLoc, g_baseRot);
        if (host) {
            // Brief grace hold so CLIENT logs its DONE line before BeforeRestart triggers.
            g_phaseStart = now;
            g_step = 3;
            (void)farStats;
            return;
        }
        uint64_t sent = 0, supp = 0, moved = 0;
        const uint64_t pacedSkips = coop::npc_mirror::DebugPacedSkips();
        uint64_t npTraces = 0, npHits = 0;
        coop::nameplate::DebugTraceStats(npTraces, npHits);
        const bool pass = (farStats.samples >= 10 && pacedSkips > 0);
        const std::string json = RB::FormatVerdictJson(
            "b15_perf_client",
            pass, pass ? "ok" : "metric_check_failed",
            {
                {"samples", std::to_string(farStats.samples)},
                {"fps", FmtDouble(farStats.fps, 1)},
                {"p95Ms", FmtDouble(farStats.p95Ms, 2)},
                {"memMB", FmtDouble(ProcessMemMB(), 1)},
                {"poseSent", std::to_string(sent)},
                {"poseSuppressed", std::to_string(supp)},
                {"poseMoved", std::to_string(moved)},
                {"pacedSkips", std::to_string(pacedSkips)},
                {"npTraces", std::to_string(npTraces)},
                {"npCacheHits", std::to_string(npHits)},
            });
        UE_LOGI("[B15-PERF] role=%s DONE %s poseSent=%llu poseSuppressed=%llu poseMoved=%llu "
                "pacedSkips=%llu npTraces=%llu npCacheHits=%llu verdict=%s",
                role, pass ? "PASS" : "FAIL",
                static_cast<unsigned long long>(sent),
                static_cast<unsigned long long>(supp),
                static_cast<unsigned long long>(moved),
                static_cast<unsigned long long>(pacedSkips),
                static_cast<unsigned long long>(npTraces),
                static_cast<unsigned long long>(npHits),
                json.c_str());
        g_done = true;
        return;
    }

    if (g_step == 3 && host) {
        if (std::chrono::duration<double>(now - g_phaseStart).count() < 4.0) return;
        const auto farStats = RB::ComputeFramePercentiles(g_samplesMs);
        uint64_t sent = 0, supp = 0, moved = 0;
        coop::npc_sync::DebugPoseStreamStats(sent, supp, moved);
        const uint64_t pacedSkips = coop::npc_mirror::DebugPacedSkips();
        uint64_t npTraces = 0, npHits = 0;
        coop::nameplate::DebugTraceStats(npTraces, npHits);
        const bool pass = (farStats.samples >= 10 && supp > 0 && moved > 0);
        const std::string json = RB::FormatVerdictJson(
            "b15_perf_host",
            pass, pass ? "ok" : "metric_check_failed",
            {
                {"samples", std::to_string(farStats.samples)},
                {"fps", FmtDouble(farStats.fps, 1)},
                {"p95Ms", FmtDouble(farStats.p95Ms, 2)},
                {"memMB", FmtDouble(ProcessMemMB(), 1)},
                {"poseSent", std::to_string(sent)},
                {"poseSuppressed", std::to_string(supp)},
                {"poseMoved", std::to_string(moved)},
                {"pacedSkips", std::to_string(pacedSkips)},
                {"npTraces", std::to_string(npTraces)},
                {"npCacheHits", std::to_string(npHits)},
            });
        UE_LOGI("[B15-PERF] role=%s DONE %s poseSent=%llu poseSuppressed=%llu poseMoved=%llu "
                "pacedSkips=%llu npTraces=%llu npCacheHits=%llu verdict=%s",
                role, pass ? "PASS" : "FAIL",
                static_cast<unsigned long long>(sent),
                static_cast<unsigned long long>(supp),
                static_cast<unsigned long long>(moved),
                static_cast<unsigned long long>(pacedSkips),
                static_cast<unsigned long long>(npTraces),
                static_cast<unsigned long long>(npHits),
                json.c_str());
        g_done = true;
    }
}

}  // namespace

void TickSolo() {
    if (Setting() == "solo_base") StepSoloBase();
}

void Tick(net::Session& session) {
    if (Setting() == "perf") StepPerf(session);
}

void OnDisconnect() {
    g_done = false;
    g_step = 0;
    g_phaseStart = {};
    g_lastSample = {};
    g_haveLastSample = false;
    g_samplesMs.clear();
    g_walksBase = 0;
    g_callsBase = 0;
    g_phaseElapsedSec = 0.0;
    g_haveBase = false;
    g_nearNpc = nullptr;
    g_farNpc = nullptr;
    g_nearNpcIdx = -1;
    g_movedNearNpc = false;
}

}  // namespace coop::dev::b15_drill
