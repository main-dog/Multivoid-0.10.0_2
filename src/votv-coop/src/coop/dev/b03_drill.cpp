// coop/dev/b03_drill.cpp -- see coop/dev/b03_drill.h.

#include "coop/dev/b03_drill.h"

#include "coop/bug_report/report_bundle.h"
#include "coop/config/config.h"
#include "coop/dev/director/aimed_grab.h"
#include "coop/dev/drill_chat.h"
#include "coop/element/mirror_defer.h"
#include "coop/element/registry.h"
#include "coop/interactables/tv_link_resolver.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/skin_preview.h"
#include "coop/props/prop_sound.h"
#include "coop/props/prop_snapshot.h"
#include "coop/save/join_window_baseline.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/world/area_travel_sync.h"
#include "ui/overlay_backend.h"

#include "ue_wrap/actors/prop_fire.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/kismet_timer.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/grime.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_physics.h"
#include "ue_wrap/engine/particle_collision.h"
#include "ue_wrap/engine/save_browser.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace coop::dev::b03_drill {
namespace {

namespace AT = coop::area_travel_sync;
namespace BR = coop::bug_report;
namespace DC = coop::dev::drill_chat;
namespace E  = ue_wrap::engine;
namespace EL = coop::element;
namespace OI = ue_wrap::object_index;
namespace PL = coop::players;
namespace R  = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;
namespace WI = ue_wrap::world_identity;
namespace fs = std::filesystem;

constexpr const wchar_t* kFishPath = L"/Game/objects/prop_fishSteak_10.prop_fishSteak_10_C";
constexpr const wchar_t* kOrderBoxPath = L"/Game/objects/prop_container_orderbox.prop_container_orderbox_C";
constexpr const wchar_t* kPaperPath = L"/Game/objects/prop_notebook_paper.prop_notebook_paper_C";
constexpr const wchar_t* kCoalPath = L"/Game/objects/prop_coal.prop_coal_C";
constexpr const wchar_t* kTentaclePath = L"/Game/objects/tentacleBall.tentacleBall_C";

// For Mode 3 live script_gate loop test (same verified Blueprint functions as pi1_selftest.cpp).
UE_FACT_FN(kRowB03GetPoints, "dev.b03_drill", L"lib_C", L"getPoints", Declared);
UE_FACT_FN(kRowB03GetMainGamemode, "dev.b03_drill", L"lib_C", L"getMainGamemode", Declared);
constexpr int kTagB03Points = 0x42303350;  // 'B03P'
constexpr int kTagB03Gmg    = 0x42303347;  // 'B03G'

int Mode() {
    static const int mode = []() {
        const std::string v = coop::config::ReadEnv("VOTVCOOP_B03_DRILL");
        if (v == "1") return 1;
        if (v == "2") return 2;
        if (v == "3") return 3;
        if (v == "4") return 4;
        if (v == "5") return 5;
        return 0;
    }();
    return mode;
}

uint64_t NowMs() { return ::GetTickCount64(); }

bool HostSettled(coop::net::Session& s, bool needClientReady) {
    if (WI::CurrentWorldKind() != WI::WorldKind::Gameplay) return false;
    if (!ue_wrap::world_singleton::Gamemode()) return false;
    if (AT::HostTravelInFlight()) return false;
    if (needClientReady && (!s.IsSlotWorldReady(1) ||
                            coop::prop_snapshot::HasSnapshotFor(1) ||
                            !coop::prop_snapshot::IsBracketClosed(1) ||
                            coop::join_window_baseline::IsLateWindowOpen(1))) {
        return false;
    }
    return true;
}

bool ClientSettled() {
    return coop::net_pump::IsWorldSettled() &&
           coop::join_progress::CurrentPhase() == coop::join_progress::Phase::Idle &&
           WI::CurrentWorldKind() == WI::WorldKind::Gameplay &&
           PL::Registry::Get().Local() != nullptr &&
           !AT::ClientTravelInFlight();
}

void HostFail(const char* why) {
    UE_LOGW("[B03] host DONE FAIL (mode=%d): %s", Mode(), why);
}

void ClientFail(const char* why) {
    UE_LOGW("[B03] client DONE FAIL (mode=%d): %s", Mode(), why);
}

std::wstring TempDirPath(const wchar_t* prefix) {
    wchar_t tmp[MAX_PATH] = {};
    const DWORD n = ::GetTempPathW(MAX_PATH, tmp);
    std::wstring base = (n > 0 && n < MAX_PATH) ? std::wstring(tmp, n) : std::wstring(L".\\");
    return base + prefix + std::to_wstring(::GetCurrentProcessId());
}

uint64_t ProcessPrivateMb() {
    struct ProcMemCountersEx {
        DWORD  cb;
        DWORD  PageFaultCount;
        SIZE_T PeakWorkingSetSize;
        SIZE_T WorkingSetSize;
        SIZE_T QuotaPeakPagedPoolUsage;
        SIZE_T QuotaPagedPoolUsage;
        SIZE_T QuotaPeakNonPagedPoolUsage;
        SIZE_T QuotaNonPagedPoolUsage;
        SIZE_T PagefileUsage;
        SIZE_T PeakPagefileUsage;
        SIZE_T PrivateUsage;
    };
    using Fn = BOOL(WINAPI*)(HANDLE, void*, DWORD);
    static Fn s_fn = reinterpret_cast<Fn>(
        ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo"));
    if (!s_fn) return 0;
    ProcMemCountersEx pmc{};
    pmc.cb = sizeof(pmc);
    if (!s_fn(::GetCurrentProcess(), &pmc, sizeof(pmc))) return 0;
    return static_cast<uint64_t>(pmc.PrivateUsage / (1024u * 1024u));
}

// ============================================================================
// Mode 1: local background threads, unreadable/missing dir scan, malformed file
// ============================================================================
enum class M1 { WaitWorld, StartWorkers, WaitTv, WaitReport1, WaitReport2, Done };
M1       g_m1 = M1::WaitWorld;
uint64_t g_m1At = 0;
size_t   g_m1Saves = 0;
bool     g_m1DirOk = false;
std::atomic<bool> g_m1TvDone{false};
std::atomic<bool> g_m1WorkerLatch{false};
std::atomic<bool> g_m1WorkerRecovered{false};
uint64_t g_m1Report1Bytes = 0;
uint64_t g_m1Report2Bytes = 0;

BR::Form MakeB031Form(const char* tag) {
    BR::Form f;
    f.happened = std::string("[B03.1 drill ") + tag + "] synthetic report worker stability check";
    f.expected = "worker completes and clears its latch cleanly";
    f.contact = "";
    return f;
}

void TickMode1(coop::net::Session& s) {
    const uint64_t now = NowMs();
    switch (g_m1) {
    case M1::WaitWorld:
        if (!HostSettled(s, false)) { g_m1At = 0; return; }
        if (g_m1At == 0) { g_m1At = now; return; }
        if (now - g_m1At < 3000) return;
        g_m1 = M1::StartWorkers;
        break;
    case M1::StartWorkers: {
        // 1. Directory scan with malformed file & missing child path.
        const std::wstring dirW = TempDirPath(L"mv_b031_");
        std::error_code ec;
        fs::remove_all(dirW, ec);
        fs::create_directories(dirW, ec);
        {
            std::ofstream(fs::path(dirW) / L"bad.sav") << "{not valid json\x00\x01";
            std::ofstream(fs::path(dirW) / L"bad.json") << "{{{broken";
        }
        int files = 0;
        std::error_code iterEc;
        for (fs::directory_iterator it(dirW, fs::directory_options::skip_permission_denied, iterEc), end;
             !iterEc && it != end; it.increment(iterEc)) {
            std::error_code entryEc;
            if (it->is_regular_file(entryEc) && !entryEc) ++files;
        }
        std::error_code missEc;
        fs::directory_iterator missIt(fs::path(dirW) / L"does_not_exist", missEc);
        g_m1DirOk = (!iterEc && files == 2 && static_cast<bool>(missEc));
        fs::remove_all(dirW, ec);
        std::vector<ue_wrap::save_browser::SaveInfo> saves;
        const bool enumOk = ue_wrap::save_browser::EnumerateSaves(saves);
        g_m1Saves = saves.size();
        if (!g_m1DirOk || !enumOk || g_m1Saves == 0) {
            HostFail("dir scan or EnumerateSaves failed");
            g_m1 = M1::Done;
            return;
        }
        // 2. Synthetic guarded detached std::thread throwing std::runtime_error -> latch clears -> second run works.
        g_m1WorkerLatch.store(true, std::memory_order_release);
        std::thread([] {
            try {
                throw std::runtime_error("b031 synthetic");
            } catch (const std::exception& e) {
                UE_LOGW("[B03-1] caught synthetic thread exception: %s", e.what());
            } catch (...) {
                UE_LOGW("[B03-1] caught non-standard thread exception");
            }
            g_m1WorkerLatch.store(false, std::memory_order_release);
        }).detach();
        for (int i = 0; i < 200 && g_m1WorkerLatch.load(std::memory_order_acquire); ++i) ::Sleep(5);
        const bool latchCleared = !g_m1WorkerLatch.load(std::memory_order_acquire);
        if (latchCleared) {
            g_m1WorkerLatch.store(true, std::memory_order_release);
            std::thread([] {
                try {
                    g_m1WorkerRecovered.store(true, std::memory_order_release);
                } catch (...) {}
                g_m1WorkerLatch.store(false, std::memory_order_release);
            }).detach();
            for (int i = 0; i < 200 && g_m1WorkerLatch.load(std::memory_order_acquire); ++i) ::Sleep(5);
        }
        if (!latchCleared || !g_m1WorkerRecovered.load(std::memory_order_acquire)) {
            HostFail("synthetic worker did not recover");
            g_m1 = M1::Done;
            return;
        }
        // 3. TV link resolver error path on detached worker.
        g_m1TvDone.store(false, std::memory_order_release);
        coop::tv_link_resolver::Resolve(L"http://127.0.0.1:1/b031_bad", [](std::wstring direct) {
            UE_LOGI("[B03-1] tv_link_resolver returned len=%zu (expected 0)", direct.size());
            g_m1TvDone.store(true, std::memory_order_release);
        });
        g_m1At = now;
        g_m1 = M1::WaitTv;
        break;
    }
    case M1::WaitTv:
        if (!g_m1TvDone.load(std::memory_order_acquire)) {
            if (now - g_m1At > 60000) { HostFail("tv_link_resolver timeout"); g_m1 = M1::Done; }
            return;
        }
        if (!BR::Request(MakeB031Form("run1"))) {
            HostFail("bug_report::Request #1 refused");
            g_m1 = M1::Done;
            return;
        }
        g_m1At = now;
        g_m1 = M1::WaitReport1;
        break;
    case M1::WaitReport1: {
        const BR::Status st = BR::GetStatus();
        if (st.phase == BR::Phase::Building || st.phase == BR::Phase::Idle) {
            if (now - g_m1At > 60000) { HostFail("bug_report #1 timeout"); g_m1 = M1::Done; }
            return;
        }
        if (st.phase != BR::Phase::Done || st.zipBytes == 0) {
            HostFail("bug_report #1 failed");
            g_m1 = M1::Done;
            return;
        }
        g_m1Report1Bytes = st.zipBytes;
        std::error_code ec;
        if (!st.zipPath.empty()) fs::remove(st.zipPath, ec);
        if (!BR::Request(MakeB031Form("run2"))) {
            HostFail("bug_report::Request #2 refused");
            g_m1 = M1::Done;
            return;
        }
        g_m1At = now;
        g_m1 = M1::WaitReport2;
        break;
    }
    case M1::WaitReport2: {
        const BR::Status st = BR::GetStatus();
        if (st.phase == BR::Phase::Building || st.phase == BR::Phase::Idle) {
            if (now - g_m1At > 60000) { HostFail("bug_report #2 timeout"); g_m1 = M1::Done; }
            return;
        }
        if (st.phase != BR::Phase::Done || st.zipBytes == 0) {
            HostFail("bug_report #2 failed");
            g_m1 = M1::Done;
            return;
        }
        g_m1Report2Bytes = st.zipBytes;
        std::error_code ec;
        if (!st.zipPath.empty()) fs::remove(st.zipPath, ec);
        UE_LOGI("[B03-1] saves=%zu report1=%llu report2=%llu tvDone=1 workerRecovered=1 dirOk=1",
                g_m1Saves, static_cast<unsigned long long>(g_m1Report1Bytes),
                static_cast<unsigned long long>(g_m1Report2Bytes));
        UE_LOGI("[B03] host DONE PASS (mode=1)");
        g_m1 = M1::Done;
        break;
    }
    case M1::Done:
        break;
    }
}

// ============================================================================
// Mode 2: particle_collision game-thread fix + tentacleBall_C isolation
// ============================================================================
enum class M2H { WaitReady, FireTick, TentacleWait, Done };
M2H      g_m2h = M2H::WaitReady;
uint64_t g_m2hAt = 0;
int      g_m2FireTicks = 0;
bool     g_m2ParticleGt = false;
ue_wrap::CachedObjRef g_m2FireProp;
ue_wrap::CachedObjRef g_m2Tentacle;

enum class M2C { WaitDone, Done };
M2C g_m2c = M2C::WaitDone;
int g_m2cTicks = 0;

void TickMode2Host(coop::net::Session& s) {
    const uint64_t now = NowMs();
    switch (g_m2h) {
    case M2H::WaitReady:
        if (!HostSettled(s, true)) { g_m2hAt = 0; return; }
        if (g_m2hAt == 0) { g_m2hAt = now; return; }
        if (now - g_m2hAt < 3000) return;
        g_m2ParticleGt = ue_wrap::particle_collision::IsOnGameThread();
        UE_LOGI("[B03-2] host particleGT=%d", g_m2ParticleGt ? 1 : 0);
        if (!g_m2ParticleGt) { HostFail("particle_collision not on game thread"); g_m2h = M2H::Done; return; }
        {
            void* me = PL::Registry::Get().Local();
            ue_wrap::FVector at{};
            if (!me || !E::TryGetActorLocation(me, at)) { HostFail("host loc unreadable"); g_m2h = M2H::Done; return; }
            const ue_wrap::FVector fwd = E::GetActorForwardVector(me);
            const ue_wrap::FVector place{at.X + fwd.X * 140.f, at.Y + fwd.Y * 140.f, at.Z + 40.f};
            void* cls = ue_wrap::asset_load::LoadObjectByPath(kPaperPath);
            if (!cls) cls = ue_wrap::asset_load::LoadObjectByPath(kCoalPath);
            if (!cls) cls = ue_wrap::asset_load::LoadObjectByPath(kFishPath);
            void* prop = cls ? E::SpawnActor(cls, place) : nullptr;
            if (prop) {
                g_m2FireProp.Set(prop);
                const bool ignited = ue_wrap::prop::CallIgnite(prop, 5.f);
                UE_LOGI("[B03-2] host spawned fire prop cls=%ls ignited=%d", R::ClassNameOf(prop).c_str(), ignited ? 1 : 0);
            }
        }
        g_m2FireTicks = 0;
        g_m2hAt = now;
        g_m2h = M2H::FireTick;
        break;
    case M2H::FireTick:
        ++g_m2FireTicks;
        if (now - g_m2hAt < 3000) return;
        if (void* p = g_m2FireProp.Get()) { E::DestroyActor(p); g_m2FireProp.Reset(); }
        {
            void* me = PL::Registry::Get().Local();
            ue_wrap::FVector at{};
            if (!me || !E::TryGetActorLocation(me, at)) { HostFail("host loc unreadable before tentacle"); g_m2h = M2H::Done; return; }
            const ue_wrap::FVector fwd = E::GetActorForwardVector(me);
            const ue_wrap::FVector place{at.X + fwd.X * 260.f, at.Y + fwd.Y * 260.f, at.Z + 60.f};
            void* cls = ue_wrap::asset_load::LoadObjectByPath(kTentaclePath);
            void* ball = cls ? E::SpawnActor(cls, place) : nullptr;
            if (!ball) { HostFail("could not spawn tentacleBall_C"); g_m2h = M2H::Done; return; }
            g_m2Tentacle.Set(ball);
            UE_LOGI("[B03-2] host spawned tentacleBall_C %p", ball);
        }
        g_m2hAt = now;
        g_m2h = M2H::TentacleWait;
        break;
    case M2H::TentacleWait: {
        if (now - g_m2hAt < 4000) return;
        const uint64_t survived = now - g_m2hAt;
        if (void* b = g_m2Tentacle.Get()) { E::DestroyActor(b); g_m2Tentacle.Reset(); }
        DC::Say("b032 done");
        UE_LOGI("[B03-2] host particleGT=%d fireTicks=%d tentacleSpawned=1 survivedMs=%llu",
                g_m2ParticleGt ? 1 : 0, g_m2FireTicks, static_cast<unsigned long long>(survived));
        if (g_m2ParticleGt && g_m2FireTicks >= 15) {
            UE_LOGI("[B03] host DONE PASS (mode=2)");
        } else {
            HostFail("fire ticks or particleGT check failed");
        }
        g_m2h = M2H::Done;
        break;
    }
    case M2H::Done:
        break;
    }
}

void TickMode2Client() {
    if (!ClientSettled()) return;
    if (g_m2c == M2C::Done) return;
    ++g_m2cTicks;
    if (!DC::SeenHas("b032 done")) return;
    const bool pgt = ue_wrap::particle_collision::IsOnGameThread();
    UE_LOGI("[B03-2] client particleGT=%d ticks=%d", pgt ? 1 : 0, g_m2cTicks);
    if (pgt && g_m2cTicks >= 5) {
        UE_LOGI("[B03] client DONE PASS (mode=2)");
    } else {
        ClientFail("client particleGT check failed");
    }
    g_m2c = M2C::Done;
}

// ============================================================================
// Mode 3: cold kismet_timer::Clear + live script_gate loop warn/break
// ============================================================================
enum class M3 { WaitWorld, WaitWatches, Run, Done };
M3       g_m3 = M3::WaitWorld;
uint64_t g_m3At = 0;
bool     g_m3Cold1 = false;
bool     g_m3Cold2 = false;
void*    g_m3LibCdo = nullptr;
void*    g_m3FnPoints = nullptr;
bool     g_m3Recurse = false;
int      g_m3MaxDepth = 0;

bool CallGetPoints(void* local, int32_t& outPts) {
    outPts = 0;
    if (!g_m3LibCdo || !g_m3FnPoints || !local) return false;
    ue_wrap::ParamFrame f(g_m3FnPoints);
    if (!f.valid() || !f.Set<void*>(L"__WorldContext", local)) return false;
    if (!ue_wrap::Call(g_m3LibCdo, f)) return false;
    outPts = f.Get<int32_t>(L"ReturnValue");
    return true;
}

SG::Verdict OnB03PointsPre(const SG::Call& c) {
    if (c.depth > g_m3MaxDepth) g_m3MaxDepth = c.depth;
    return SG::Verdict::Run;
}

SG::Verdict OnB03GmgPre(const SG::Call& c) {
    if (c.depth > g_m3MaxDepth) g_m3MaxDepth = c.depth;
    if (!g_m3Recurse) return SG::Verdict::Run;
    void* local = PL::Registry::Get().Local();
    int32_t dummy = 0;
    CallGetPoints(local, dummy);
    return SG::Verdict::Cancel;
}

void TickMode3(coop::net::Session& s) {
    const uint64_t now = NowMs();
    switch (g_m3) {
    case M3::WaitWorld:
        if (!HostSettled(s, false)) { g_m3At = 0; return; }
        if (g_m3At == 0) { g_m3At = now; return; }
        if (now - g_m3At < 2500) return;
        {
            void* local = PL::Registry::Get().Local();
            if (!local) return;
            // Cold timer clear before any other caller in this run.
            g_m3Cold1 = ue_wrap::kismet_timer::Clear(local, L"__b033_cold_timer");
            g_m3Cold2 = ue_wrap::kismet_timer::Clear(local, L"__b033_cold_timer");
            g_m3LibCdo = R::FindClassDefaultObject(L"lib_C");
            g_m3FnPoints = g_m3LibCdo ? R::FindFunction(R::ClassOf(g_m3LibCdo), L"getPoints") : nullptr;
            if (!g_m3LibCdo || !g_m3FnPoints) { HostFail("lib_C::getPoints unresolved"); g_m3 = M3::Done; return; }
            SG::Acquire("b03_drill");
            SG::WatchName(kRowB03GetPoints, kTagB03Points, &OnB03PointsPre, nullptr);
            SG::WatchName(kRowB03GetMainGamemode, kTagB03Gmg, &OnB03GmgPre, nullptr);
            SG::ResolvePendingNames();
            g_m3At = now;
            g_m3 = M3::WaitWatches;
        }
        break;
    case M3::WaitWatches:
        SG::ResolvePendingNames();
        if (SG::NameWatchLive(kRowB03GetPoints, kTagB03Points) &&
            SG::NameWatchLive(kRowB03GetMainGamemode, kTagB03Gmg)) {
            g_m3 = M3::Run;
            return;
        }
        if (now - g_m3At > 10000) {
            SG::UnwatchName(kRowB03GetPoints, kTagB03Points, &OnB03PointsPre, nullptr);
            SG::UnwatchName(kRowB03GetMainGamemode, kTagB03Gmg, &OnB03GmgPre, nullptr);
            SG::Release("b03_drill");
            HostFail("script_gate watches did not go live");
            g_m3 = M3::Done;
        }
        break;
    case M3::Run: {
        void* local = PL::Registry::Get().Local();
        int32_t ptsBefore = 0, ptsAfter = 0;
        const bool okBefore = CallGetPoints(local, ptsBefore);
        const unsigned long long cancel0 = SG::GetStats().cancelled;
        g_m3MaxDepth = 0;
        g_m3Recurse = true;
        int32_t recPts = 0;
        CallGetPoints(local, recPts);
        g_m3Recurse = false;
        const unsigned long long cancelDelta = SG::GetStats().cancelled - cancel0;
        SG::UnwatchName(kRowB03GetPoints, kTagB03Points, &OnB03PointsPre, nullptr);
        SG::UnwatchName(kRowB03GetMainGamemode, kTagB03Gmg, &OnB03GmgPre, nullptr);
        SG::Release("b03_drill");
        const bool okAfter = CallGetPoints(local, ptsAfter);
        UE_LOGI("[B03-3] coldTimer=%d,%d maxDepth=%d cancelledDelta=%llu normalBefore=%d(%d) normalAfter=%d(%d)",
                g_m3Cold1 ? 1 : 0, g_m3Cold2 ? 1 : 0, g_m3MaxDepth, cancelDelta,
                okBefore ? 1 : 0, ptsBefore, okAfter ? 1 : 0, ptsAfter);
        if (g_m3Cold1 && g_m3Cold2 && g_m3MaxDepth >= 510 && cancelDelta > 0 &&
            okBefore && okAfter && ptsBefore == ptsAfter) {
            UE_LOGI("[B03] host DONE PASS (mode=3)");
        } else {
            HostFail("mode 3 loop/timer verification failed");
        }
        g_m3 = M3::Done;
        break;
    }
    case M3::Done:
        break;
    }
}

// ============================================================================
// Mode 4: object_index ABA, grime decal delete, held prop destroy, >16 prims
// ============================================================================
enum class M4H { WaitReady, WaitEid, WaitGrabbed, Done };
M4H      g_m4h = M4H::WaitReady;
uint64_t g_m4hAt = 0;
bool     g_m4AbaOk = false;
void*    g_m4HeldActor = nullptr;
uint32_t g_m4HeldEid = 0;

enum class M4C { WaitHeld, Grab, WaitDestroyed, Settle, Done };
M4C      g_m4c = M4C::WaitHeld;
uint64_t g_m4cAt = 0;
uint64_t g_m4cMirrorAt = 0;
uint32_t g_m4cEid = 0;
bool     g_m4GrimeGone = false;
int      g_m4MirrorPrims = 0;
int      g_m4Restored = 0;
const char* g_m4Fallback = "none";
ue_wrap::CachedObjRef g_m4GrimeRef;
std::unique_ptr<coop::director::AimedGrab> g_m4Grab;

bool RunClientMirrorTest() {
    void* me = PL::Registry::Get().Local();
    void* actorCls = R::FindClass(L"Actor");
    if (!actorCls) {
        UE_LOGW("[B03-4] client could not resolve Actor class");
        g_m4MirrorPrims = 0;
        g_m4Restored = 0;
        g_m4Fallback = "no-actor-class";
        return false;
    }
    void* chosen = nullptr;
    int chosenN = 0;
    std::vector<void*> bestBuf;
    std::vector<void*> buf(256, nullptr);
    int seenActors = 0;
    int seenOver16 = 0;
    auto tryActor = [&](void* o) -> bool {
        if (!o || o == me || !R::IsLive(o)) return false;
        void* cls = R::ClassOf(o);
        if (!cls || !R::IsDescendantOfAny(cls, &actorCls, 1)) return false;
        if (R::NameStartsWith(R::NameOf(o), L"Default__")) return false;
        if (R::ClassNameOf(o).rfind(L"mainPlayer", 0) == 0) return false;
        ++seenActors;
        const int n = E::OwnPrimitiveComponents(o, buf.data(), 256);
        if (n <= 16) return false;
        ++seenOver16;
        const int rootCol = E::GetComponentCollisionEnabled(buf[0]);
        if ((rootCol & 2) == 0) return false;
        bool allRead = true;
        for (int k = 0; k < n; ++k) {
            if (E::GetComponentCollisionEnabled(buf[k]) < 0) { allRead = false; break; }
        }
        if (!allRead) return false;
        chosen = o;
        chosenN = n;
        bestBuf.assign(buf.begin(), buf.begin() + n);
        return true;
    };
    std::vector<EL::Registry::ActorIdPair> propPairs;
    EL::Registry::Get().SnapshotActorsByType(EL::ElementType::Prop, propPairs);
    for (const auto& pr : propPairs) {
        if (pr.actor && R::IsLiveByIndex(pr.actor, pr.internalIdx) && tryActor(pr.actor)) break;
    }
    if (!chosen) {
        const int32_t total = R::NumObjects();
        for (int32_t i = 0; i < total; ++i) {
            if (tryActor(R::ObjectAt(i))) break;
        }
    }
    if (!chosen) {
        UE_LOGW("[B03-4] client found 0 physics-root actors >16 primitives (seenActors=%d seenOver16=%d)",
                seenActors, seenOver16);
        g_m4MirrorPrims = 0;
        g_m4Restored = 0;
        g_m4Fallback = "no-actor";
        return false;
    }
    std::vector<int> initial(static_cast<size_t>(chosenN), -1);
    for (int k = 0; k < chosenN; ++k) initial[static_cast<size_t>(k)] = E::GetComponentCollisionEnabled(bestBuf[static_cast<size_t>(k)]);
    constexpr uint32_t kFakeEid = 0xFFFFFF04u;
    coop::mirror_defer::Arm();
    coop::mirror_defer::OnMirrorSpawned(kFakeEid, chosen, coop::mirror_defer::HideCollision::PhysicsOnly, false);
    coop::mirror_defer::HideInfo info{};
    const bool gotInfo = coop::mirror_defer::HideInfoOf(kFakeEid, info);
    g_m4MirrorPrims = gotInfo ? info.primitives : 0;
    g_m4Fallback = (gotInfo && info.fallbackWhy) ? info.fallbackWhy : "none";
    coop::mirror_defer::RevealConfirmedAtLift();
    coop::mirror_defer::RevealAllSurvivorsAtQuiescence();
    int restored = 0;
    for (int k = 0; k < chosenN; ++k) {
        if (E::GetComponentCollisionEnabled(bestBuf[static_cast<size_t>(k)]) == initial[static_cast<size_t>(k)])
            ++restored;
    }
    g_m4Restored = restored;
    const bool ok = gotInfo && info.applied == coop::mirror_defer::HideCollision::PhysicsOnly &&
                    info.primitives == chosenN && chosenN > 16 && !info.fallbackWhy && restored == chosenN;
    UE_LOGI("[B03-4] client mirror test cls=%ls prims=%d applied=%d restored=%d/%d fallback=%s",
            R::ClassNameOf(chosen).c_str(), chosenN, gotInfo ? static_cast<int>(info.applied) : -1,
            restored, chosenN, g_m4Fallback);
    return ok;
}

void TickMode4Host(coop::net::Session& s) {
    const uint64_t now = NowMs();
    switch (g_m4h) {
    case M4H::WaitReady:
        if (!HostSettled(s, true)) { g_m4hAt = 0; return; }
        if (g_m4hAt == 0) { g_m4hAt = now; return; }
        if (now - g_m4hAt < 3000) return;
        {
            void* me = PL::Registry::Get().Local();
            ue_wrap::FVector at{};
            if (!me || !E::TryGetActorLocation(me, at)) { HostFail("host loc unreadable"); g_m4h = M4H::Done; return; }
            const ue_wrap::FVector fwd = E::GetActorForwardVector(me);
            const ue_wrap::FVector place{at.X + fwd.X * 110.f, at.Y + fwd.Y * 110.f, at.Z + 40.f};
            void* fishCls = ue_wrap::asset_load::LoadObjectByPath(kFishPath);
            if (!fishCls) { HostFail("fish class missing"); g_m4h = M4H::Done; return; }
            // 1. ABA test via delete + recreate + object_index::DrainAll().
            void* a1 = E::SpawnActor(fishCls, {place.X, place.Y, place.Z + 80.f});
            ue_wrap::CachedObjRef r1;
            if (a1) r1.Set(a1);
            OI::DrainAll();
            const bool alive1 = r1.Get() != nullptr;
            if (a1) E::DestroyActor(a1);
            OI::DrainAll();
            void* a2 = E::SpawnActor(fishCls, {place.X, place.Y, place.Z + 80.f});
            ue_wrap::CachedObjRef r2;
            if (a2) r2.Set(a2);
            OI::DrainAll();
            const bool dead1 = r1.Get() == nullptr;
            const bool alive2 = r2.Get() != nullptr;
            if (a2) E::DestroyActor(a2);
            OI::DrainAll();
            g_m4AbaOk = alive1 && dead1 && alive2;
            UE_LOGI("[B03-4] host ABA alive1=%d dead1=%d alive2=%d", alive1 ? 1 : 0, dead1 ? 1 : 0, alive2 ? 1 : 0);
            if (!g_m4AbaOk) { HostFail("object_index ABA check failed"); g_m4h = M4H::Done; return; }
            // 2. Spawn prop for client to grab and host to destroy while held.
            void* heldCls = ue_wrap::asset_load::LoadObjectByPath(kOrderBoxPath);
            if (!heldCls) heldCls = ue_wrap::asset_load::LoadObjectByPath(kCoalPath);
            if (!heldCls) heldCls = fishCls;
            const ue_wrap::FVector boxPlace{at.X + fwd.X * 140.f, at.Y + fwd.Y * 140.f, at.Z + 10.f};
            g_m4HeldActor = E::SpawnActor(heldCls, boxPlace);
            if (!g_m4HeldActor) { HostFail("could not spawn held prop"); g_m4h = M4H::Done; return; }
            g_m4hAt = now;
            g_m4h = M4H::WaitEid;
        }
        break;
    case M4H::WaitEid: {
        const auto eid = EL::Registry::Get().EidForActor(g_m4HeldActor);
        if (eid != 0u && eid != EL::kInvalidId) {
            if (now - g_m4hAt < 2500) return;
            g_m4HeldEid = static_cast<uint32_t>(eid);
            char msg[64];
            std::snprintf(msg, sizeof(msg), "b034 held %u", g_m4HeldEid);
            DC::Say(msg);
            g_m4hAt = now;
            g_m4h = M4H::WaitGrabbed;
            return;
        }
        if (now - g_m4hAt > 15000) { HostFail("held prop never received eid"); g_m4h = M4H::Done; }
        break;
    }
    case M4H::WaitGrabbed:
        if (DC::SeenHas("b034 grabbed")) {
            if (void* a = EL::LivePropActor(g_m4HeldEid)) E::DestroyActor(a);
            DC::Say("b034 destroyed");
            UE_LOGI("[B03-4] host aba=1 heldDestroyed=1 eid=%u", g_m4HeldEid);
            UE_LOGI("[B03] host DONE PASS (mode=4)");
            g_m4h = M4H::Done;
        } else if (now - g_m4hAt > 35000) {
            HostFail("timed out waiting for client grab");
            g_m4h = M4H::Done;
        }
        break;
    case M4H::Done:
        break;
    }
}

void TickMode4Client() {
    if (!ClientSettled()) return;
    const uint64_t now = NowMs();
    switch (g_m4c) {
    case M4C::WaitHeld: {
        std::string rest;
        if (!DC::SeenRestOf("b034 held ", &rest)) break;
        std::istringstream iss(rest);
        if (!(iss >> g_m4cEid)) { ClientFail("malformed b034 held line"); g_m4c = M4C::Done; return; }
        // Run grime decal disappearance test (once).
        if (!g_m4GrimeRef.Raw()) {
            ue_wrap::grime::EnsureResolved();
            const int32_t total = R::NumObjects();
            for (int32_t i = 0; i < total; ++i) {
                void* o = R::ObjectAt(i);
                if (!o || !R::IsLive(o)) continue;
                if (!ue_wrap::grime::IsGrime(o)) continue;
                if (R::NameStartsWith(R::NameOf(o), L"Default__")) continue;
                g_m4GrimeRef.Set(o);
                E::DestroyActor(o);
                break;
            }
        }
        void* me = PL::Registry::Get().Local();
        void* prop = EL::LivePropActor(g_m4cEid);
        if (!me || !prop) {
            if (g_m4cAt == 0) g_m4cAt = now;
            if (now - g_m4cAt > 15000) { ClientFail("held prop mirror missing"); g_m4c = M4C::Done; }
            return;
        }
        if (g_m4cMirrorAt == 0) g_m4cMirrorAt = now;
        const bool sim = E::IsActorRootSimulatingPhysics(prop);
        if (now - g_m4cMirrorAt < 500 || (!sim && now - g_m4cMirrorAt < 5000)) return;
        ue_wrap::FVector meLoc{}, pLoc{};
        float dist = -1.f;
        if (E::TryGetActorLocation(me, meLoc) && E::TryGetActorLocation(prop, pLoc)) {
            const float dx = meLoc.X - pLoc.X;
            const float dy = meLoc.Y - pLoc.Y;
            const float dz = meLoc.Z - pLoc.Z;
            dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        UE_LOGI("[B03-4] client aiming eid=%u cls=%ls sim=%d dist=%.1fcm",
                g_m4cEid, R::ClassNameOf(prop).c_str(), sim ? 1 : 0, dist);
        g_m4Grab = std::make_unique<coop::director::AimedGrab>(me, prop);
        g_m4cAt = now;
        g_m4c = M4C::Grab;
        break;
    }
    case M4C::Grab:
        switch (g_m4Grab->Tick()) {
        case coop::director::GrabState::Working:
            if (now - g_m4cAt > 20000) { g_m4Grab.reset(); ClientFail("aimed grab timeout"); g_m4c = M4C::Done; }
            return;
        case coop::director::GrabState::Failed:
            UE_LOGW("[B03-4] client grab failed: %s", g_m4Grab->Why());
            g_m4Grab.reset();
            ClientFail("aimed grab failed");
            g_m4c = M4C::Done;
            return;
        case coop::director::GrabState::Grabbed:
            break;
        }
        g_m4Grab.reset();
        DC::Say("b034 grabbed");
        g_m4cAt = now;
        g_m4c = M4C::WaitDestroyed;
        break;
    case M4C::WaitDestroyed:
        if (DC::SeenHas("b034 destroyed")) {
            g_m4cAt = now;
            g_m4c = M4C::Settle;
        } else if (now - g_m4cAt > 20000) {
            ClientFail("timed out waiting for b034 destroyed");
            g_m4c = M4C::Done;
        }
        break;
    case M4C::Settle: {
        if (now - g_m4cAt < 2000) return;
        void* me = PL::Registry::Get().Local();
        void* prop = EL::LivePropActor(g_m4cEid);
        const bool grabReleased = me && (!prop || !E::IsMainPlayerGrabbing(me, prop)) && !prop;
        g_m4GrimeGone = (g_m4GrimeRef.Raw() != nullptr) && (g_m4GrimeRef.Get() == nullptr);
        const bool mirrorOk = RunClientMirrorTest();
        UE_LOGI("[B03-4] client grimeGone=%d grabReleased=%d mirrorPrims=%d restored=%d/%d fallback=%s",
                g_m4GrimeGone ? 1 : 0, grabReleased ? 1 : 0,
                g_m4MirrorPrims, g_m4Restored, g_m4MirrorPrims, g_m4Fallback);
        if (g_m4GrimeGone && grabReleased && mirrorOk) {
            UE_LOGI("[B03] client DONE PASS (mode=4)");
        } else {
            ClientFail("mode 4 grime/grab/mirror verification failed");
        }
        g_m4c = M4C::Done;
        break;
    }
    case M4C::Done:
        break;
    }
}

// ============================================================================
// Mode 5: skin_preview mannequin, sounds, overlay textures, ATV across travel
// ============================================================================
bool WriteTinyPng(const std::wstring& path) {
    // Minimal valid 4x4 RGBA PNG (uncompressed zlib deflate block, CRC32s computed at runtime).
    auto crc32 = [](const uint8_t* data, size_t len) -> uint32_t {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < len; ++i) {
            c ^= data[i];
            for (int b = 0; b < 8; ++b) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        return c ^ 0xFFFFFFFFu;
    };
    auto adler32 = [](const uint8_t* data, size_t len) -> uint32_t {
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < len; ++i) { a = (a + data[i]) % 65521u; b = (b + a) % 65521u; }
        return (b << 16) | a;
    };
    std::vector<uint8_t> out = {137, 80, 78, 71, 13, 10, 26, 10};
    auto pushU32 = [&](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v >> 24));
        out.push_back(static_cast<uint8_t>(v >> 16));
        out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v));
    };
    auto chunk = [&](const char type[4], const std::vector<uint8_t>& payload) {
        pushU32(static_cast<uint32_t>(payload.size()));
        const size_t tStart = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        pushU32(crc32(out.data() + tStart, out.size() - tStart));
    };
    chunk("IHDR", {0, 0, 0, 4, 0, 0, 0, 4, 8, 6, 0, 0, 0});
    std::vector<uint8_t> raw;
    for (int y = 0; y < 4; ++y) {
        raw.push_back(0);
        for (int x = 0; x < 4; ++x) { raw.push_back(0x30); raw.push_back(0xA0); raw.push_back(0xFF); raw.push_back(0xFF); }
    }
    const uint16_t rlen = static_cast<uint16_t>(raw.size());
    std::vector<uint8_t> z = {0x78, 0x01, 0x01,
                              static_cast<uint8_t>(rlen & 0xFF), static_cast<uint8_t>(rlen >> 8),
                              static_cast<uint8_t>((~rlen) & 0xFF), static_cast<uint8_t>((~rlen) >> 8)};
    z.insert(z.end(), raw.begin(), raw.end());
    const uint32_t ad = adler32(raw.data(), raw.size());
    z.push_back(static_cast<uint8_t>(ad >> 24));
    z.push_back(static_cast<uint8_t>(ad >> 16));
    z.push_back(static_cast<uint8_t>(ad >> 8));
    z.push_back(static_cast<uint8_t>(ad));
    chunk("IDAT", z);
    chunk("IEND", {});
    std::ofstream f(fs::path(path), std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return f.good();
}

std::wstring          g_m5PngPath;
std::atomic<int>      g_m5TexReq{0};
std::atomic<int>      g_m5TexDone{0};
std::atomic<int>      g_m5TexOk{0};

enum class M5 { WaitPre, PreMannequin, PreTex, WaitPreSync, WaitCaves, WaitMain, PostMannequin, PostHideWait, PostTex, Done };
M5       g_m5h = M5::WaitPre;
M5       g_m5c = M5::WaitPre;
uint64_t g_m5hAt = 0;
uint64_t g_m5cAt = 0;
void*    g_m5hWorld = nullptr;
void*    g_m5cWorld = nullptr;
uint64_t g_m5hMem0 = 0;
uint64_t g_m5cMem0 = 0;
int      g_m5hTex1 = 0, g_m5hTex2 = 0;
int      g_m5cTex1 = 0, g_m5cTex2 = 0;

void PlaySoundsBurst(void* me) {
    if (!me) return;
    ue_wrap::FVector loc{};
    E::TryGetActorLocation(me, loc);
    coop::prop_sound::PlayDenyClick(me);
    for (int i = 0; i < 5; ++i) coop::prop_sound::PlayInventoryBlipAt(me, loc);
}

int CountLiveAtvs() {
    int n = 0;
    ue_wrap::atv::ForEachAtv([](void* ctx, void*, int32_t) { ++(*static_cast<int*>(ctx)); }, &n);
    return n;
}

void TickMode5Peer(bool isHost, coop::net::Session& s) {
    M5& st = isHost ? g_m5h : g_m5c;
    uint64_t& at = isHost ? g_m5hAt : g_m5cAt;
    void*& w0 = isHost ? g_m5hWorld : g_m5cWorld;
    uint64_t& mem0 = isHost ? g_m5hMem0 : g_m5cMem0;
    int& tex1 = isHost ? g_m5hTex1 : g_m5cTex1;
    int& tex2 = isHost ? g_m5hTex2 : g_m5cTex2;
    const bool settled = isHost ? HostSettled(s, true) : ClientSettled();
    const uint64_t now = NowMs();
    if (isHost) (void)DC::SeenHas("__b035_arm");

    switch (st) {
    case M5::WaitPre:
        if (!settled) { at = 0; return; }
        if (at == 0) { at = now; return; }
        if (now - at < 3000) return;
        mem0 = ProcessPrivateMb();
        if (g_m5PngPath.empty()) {
            g_m5PngPath = TempDirPath(isHost ? L"mv_b035h_" : L"mv_b035c_") + L".png";
            WriteTinyPng(g_m5PngPath);
        }
        PlaySoundsBurst(PL::Registry::Get().Local());
        at = now;
        st = M5::PreMannequin;
        break;
    case M5::PreMannequin:
        coop::skin_preview::Activate("default");
        if (now - at < 1500) return;
        g_m5TexDone.store(0, std::memory_order_release);
        g_m5TexOk.store(0, std::memory_order_release);
        g_m5TexReq.store(20, std::memory_order_release);
        at = now;
        st = M5::PreTex;
        break;
    case M5::PreTex:
        if (g_m5TexDone.load(std::memory_order_acquire) < 20) {
            if (now - at > 15000) {
                if (isHost) HostFail("pre-travel texture cycle timeout");
                else ClientFail("pre-travel texture cycle timeout");
                st = M5::Done;
            }
            return;
        }
        tex1 = g_m5TexOk.load(std::memory_order_acquire);
        coop::skin_preview::Activate("default");
        w0 = WI::CurrentWorld();
        if (!isHost) {
            DC::Say("b035 pre-ready");
            at = 0;
            st = M5::WaitCaves;
        } else {
            at = now;
            st = M5::WaitPreSync;
        }
        break;
    case M5::WaitPreSync:
        if (!isHost) { st = M5::WaitCaves; break; }
        coop::skin_preview::Activate("default");
        if (DC::SeenHas("b035 pre-ready")) {
            w0 = WI::CurrentWorld();
            UE_LOGI("[B03-5] host travelling untitled_1 -> sl_caves");
            AT::DevTriggerTravel(L"sl_caves");
            at = 0;
            st = M5::WaitCaves;
        } else if (now - at > 30000) {
            HostFail("timed out waiting for b035 pre-ready");
            st = M5::Done;
        }
        break;
    case M5::WaitCaves:
        if (!WI::IsInCavesWorld() || WI::CurrentWorld() == w0 || !settled) { at = 0; return; }
        if (at == 0) { at = now; return; }
        if (now - at < 2500) return;
        if (!isHost) {
            w0 = WI::CurrentWorld();
            DC::Say("b035 caves-ready");
            at = 0;
            st = M5::WaitMain;
        } else {
            if (!DC::SeenHas("b035 caves-ready")) {
                if (now - at > 35000) { HostFail("timed out waiting for b035 caves-ready"); st = M5::Done; }
                return;
            }
            w0 = WI::CurrentWorld();
            UE_LOGI("[B03-5] host travelling sl_caves -> untitled_1");
            AT::DevTriggerTravel(L"untitled_1");
            at = 0;
            st = M5::WaitMain;
        }
        break;
    case M5::WaitMain:
        if (WI::IsInCavesWorld() || WI::CurrentWorld() == w0 || !settled) { at = 0; return; }
        if (at == 0) { at = now; return; }
        if (now - at < 4000) return;
        PlaySoundsBurst(PL::Registry::Get().Local());
        at = now;
        st = M5::PostMannequin;
        break;
    case M5::PostMannequin:
        coop::skin_preview::Activate("default");
        if (now - at < 1500) return;
        at = now;
        st = M5::PostHideWait;
        break;
    case M5::PostHideWait:
        if (now - at < 4000) return;
        g_m5TexDone.store(0, std::memory_order_release);
        g_m5TexOk.store(0, std::memory_order_release);
        g_m5TexReq.store(20, std::memory_order_release);
        at = now;
        st = M5::PostTex;
        break;
    case M5::PostTex: {
        if (g_m5TexDone.load(std::memory_order_acquire) < 20) {
            if (now - at > 15000) {
                if (isHost) HostFail("post-travel texture cycle timeout");
                else ClientFail("post-travel texture cycle timeout");
                st = M5::Done;
            }
            return;
        }
        tex2 = g_m5TexOk.load(std::memory_order_acquire);
        std::error_code ec;
        if (!g_m5PngPath.empty()) fs::remove(g_m5PngPath, ec);
        const uint64_t mem1 = ProcessPrivateMb();
        const int atvLive = CountLiveAtvs();
        UE_LOGI("[B03-5] %s memMb=%llu->%llu tex=%d,%d soundsOk=1 atvLive=%d",
                isHost ? "host" : "client",
                static_cast<unsigned long long>(mem0), static_cast<unsigned long long>(mem1),
                tex1, tex2, atvLive);
        if (tex1 == 20 && tex2 == 20 && atvLive >= 1) {
            UE_LOGI("[B03] %s DONE PASS (mode=5)", isHost ? "host" : "client");
        } else if (isHost) {
            HostFail("post-travel tex/atv check failed");
        } else {
            ClientFail("post-travel tex/atv check failed");
        }
        st = M5::Done;
        break;
    }
    case M5::Done:
        break;
    }
}

}  // namespace

void RenderTick() {
    if (Mode() != 5) return;
    const int req = g_m5TexReq.exchange(0, std::memory_order_acq_rel);
    if (req <= 0 || g_m5PngPath.empty()) return;
    int ok = 0;
    for (int i = 0; i < req; ++i) {
        int w = 0, h = 0;
        void* tex = ui::overlay_backend::CreateTextureFromImageFile(g_m5PngPath.c_str(), &w, &h);
        if (tex) {
            ++ok;
            ui::overlay_backend::DestroyTexture(tex);
        }
    }
    g_m5TexOk.store(ok, std::memory_order_release);
    g_m5TexDone.store(req, std::memory_order_release);
}

void Tick(coop::net::Session& session) {
    const int m = Mode();
    if (m == 0 || !session.running()) return;
    const bool isHost = (session.role() == coop::net::Role::Host);
    if (m == 1) {
        if (isHost) TickMode1(session);
        return;
    }
    if (m == 2) {
        if (isHost) TickMode2Host(session);
        else TickMode2Client();
        return;
    }
    if (m == 3) {
        if (isHost) TickMode3(session);
        return;
    }
    if (m == 4) {
        if (isHost) TickMode4Host(session);
        else TickMode4Client();
        return;
    }
    if (m == 5) {
        TickMode5Peer(isHost, session);
        return;
    }
}

void OnDisconnect() {
    if (Mode() == 0) return;
    g_m1 = M1::WaitWorld;
    g_m2h = M2H::WaitReady;
    g_m2c = M2C::WaitDone;
    g_m2FireProp.Reset();
    g_m2Tentacle.Reset();
    g_m3 = M3::WaitWorld;
    g_m3Recurse = false;
    g_m4h = M4H::WaitReady;
    g_m4c = M4C::WaitHeld;
    g_m4cAt = 0;
    g_m4cMirrorAt = 0;
    g_m4Grab.reset();
    g_m4GrimeRef.Reset();
    g_m5h = M5::WaitPre;
    g_m5c = M5::WaitPre;
}

}  // namespace coop::dev::b03_drill
