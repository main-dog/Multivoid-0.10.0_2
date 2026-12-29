// coop/dev/b16_drill.cpp -- see coop/dev/b16_drill.h.

#include "coop/dev/b16_drill.h"

#include "coop/config/config.h"
#include "coop/interactables/window_stroke_sync.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/props/bucket_sync.h"
#include "coop/props/fireext_thrust_sync.h"
#include "coop/props/prop_verb_policy.h"
#include "coop/props/prop_verb_sync.h"
#include "coop/session/net_pump.h"
#include "coop/world/spill_policy.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::dev::b16_drill {
namespace {

enum class Mode : uint8_t { Off, Actions, Fluids, World };

Mode ReadMode() {
    static Mode s_mode = Mode::Off;
    static bool s_checked = false;
    if (s_checked) return s_mode;
    s_checked = true;
    const std::string v = coop::config::ReadEnv("VOTVCOOP_B16_DRILL");
    if (v == "actions") s_mode = Mode::Actions;
    else if (v == "fluids") s_mode = Mode::Fluids;
    else if (v == "world") s_mode = Mode::World;
    if (s_mode != Mode::Off) UE_LOGI("[B16-DRILL] armed mode=%s", v.c_str());
    return s_mode;
}

uint64_t g_startMs = 0;
uint64_t g_replayMetMs = 0;
uint32_t g_step = 0;
bool g_done = false;

bool HostShouldFinish(uint64_t nowMs, uint64_t elapsed, uint64_t replaySent, uint64_t minExpectedReplay) {
    if (replaySent >= minExpectedReplay) {
        if (g_replayMetMs == 0) g_replayMetMs = nowMs;
        if ((nowMs - g_replayMetMs) >= 4000ull) return true;
    }
    return elapsed >= 110000ull;
}

void TickActions(coop::net::Session& s, bool isHost, uint64_t nowMs, uint64_t elapsed) {
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            coop::prop_verb_sync::HostCommitState(9001u, 0, coop::net::PropVerbKind::Nametag,
                                                  0, 0.0f, 0.0f, 0, "prop_nametag_C", "B16TAG");
            coop::prop_verb_sync::HostCommitState(9002u, 0, coop::net::PropVerbKind::ActionOption,
                                                  4, 0.0f, 0.0f, 0, "prop_food_mre_C", nullptr);
            UE_LOGI("[B16-ACTIONS] role=HOST committed ledger entries eid=9001,9002");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto st = coop::prop_verb_sync::DebugStats();
            UE_LOGI("[B16-ACTIONS] role=HOST READY_REJOIN accepted=%llu refused=%llu ledger=%zu replay=%llu",
                    static_cast<unsigned long long>(st.intentsAccepted),
                    static_cast<unsigned long long>(st.intentsRefused),
                    st.ledgerSize,
                    static_cast<unsigned long long>(st.replaySent));
            g_step = 2;
        } else if (g_step == 2) {
            const auto st = coop::prop_verb_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, st.replaySent, 2ull)) {
                UE_LOGI("[B16-ACTIONS] role=HOST DONE accepted=%llu refused=%llu ledger=%zu replay=%llu",
                        static_cast<unsigned long long>(st.intentsAccepted),
                        static_cast<unsigned long long>(st.intentsRefused),
                        st.ledgerSize,
                        static_cast<unsigned long long>(st.replaySent));
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            coop::prop_verb_sync::ClientSendIntent(9002u, coop::net::PropVerbKind::ActionOption,
                                                   4, 0.0f, 0.0f, 0, "prop_food_mre_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9001u, coop::net::PropVerbKind::Nametag,
                                                   0, 0.0f, 0.0f, 0, "prop_nametag_C", "TAG_OK");
            coop::prop_verb_sync::ClientSendIntent(9003u, coop::net::PropVerbKind::ActionOption,
                                                   4, 0.0f, 0.0f, 0, "prop_notAllowed_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9004u, coop::net::PropVerbKind::ActionOption,
                                                   0, 0.0f, 0.0f, 0, "prop_smokeDetec_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9005u, coop::net::PropVerbKind::ActionOption,
                                                   9, 0.0f, 0.0f, 0, "prop_food_mre_C", nullptr);
            UE_LOGI("[B16-ACTIONS] role=CLIENT sent 5 verb intents (2 valid, 3 invalid)");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto st = coop::prop_verb_sync::DebugStats();
            UE_LOGI("[B16-ACTIONS] role=CLIENT DONE sent=%llu applied=%llu refused=%llu ledger=%zu",
                    static_cast<unsigned long long>(st.intentsSent),
                    static_cast<unsigned long long>(st.statesApplied),
                    static_cast<unsigned long long>(st.intentsRefused),
                    st.ledgerSize);
            g_done = true;
        }
    }
    (void)s;
}

void TickFluids(coop::net::Session& s, bool isHost, uint64_t nowMs, uint64_t elapsed) {
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            coop::prop_verb_sync::HostCommitState(9101u, 0, coop::net::PropVerbKind::FireExtState,
                                                  0, 0.55f, 0.0f, 1u, "prop_fireExt_C", nullptr);
            coop::prop_verb_sync::HostCommitState(9102u, 0, coop::net::PropVerbKind::BucketEdit,
                                                  0, 62.5f, 25.0f, 0, "prop_bucket_mop_C", nullptr);
            UE_LOGI("[B16-FLUIDS] role=HOST committed ext=0.55(spray=1) bucket=62.5/25.0");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto vs = coop::prop_verb_sync::DebugStats();
            const auto bs = coop::bucket_sync::DebugStats();
            UE_LOGI("[B16-FLUIDS] role=HOST READY_REJOIN accepted=%llu refused=%llu ledger=%zu replay=%llu bucketPolls=%llu",
                    static_cast<unsigned long long>(vs.intentsAccepted),
                    static_cast<unsigned long long>(vs.intentsRefused),
                    vs.ledgerSize,
                    static_cast<unsigned long long>(vs.replaySent),
                    static_cast<unsigned long long>(bs.polls));
            g_step = 2;
        } else if (g_step == 2) {
            const auto vs = coop::prop_verb_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, vs.replaySent, 2ull)) {
                const auto bs = coop::bucket_sync::DebugStats();
                UE_LOGI("[B16-FLUIDS] role=HOST DONE accepted=%llu refused=%llu ledger=%zu replay=%llu bucketPolls=%llu",
                        static_cast<unsigned long long>(vs.intentsAccepted),
                        static_cast<unsigned long long>(vs.intentsRefused),
                        vs.ledgerSize,
                        static_cast<unsigned long long>(vs.replaySent),
                        static_cast<unsigned long long>(bs.polls));
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            coop::prop_verb_sync::ClientSendIntent(9101u, coop::net::PropVerbKind::FireExtState,
                                                   0, 0.40f, 0.0f, 1u, "prop_fireExt_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9101u, coop::net::PropVerbKind::FireExtState,
                                                   0, 0.99f, 0.0f, 0u, "prop_fireExt_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9102u, coop::net::PropVerbKind::BucketEdit,
                                                   0, 48.0f, 12.5f, 0, "prop_bucket_mop_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9102u, coop::net::PropVerbKind::BucketEdit,
                                                   0, 150.0f, 0.0f, 0, "prop_bucket_C", nullptr);
            UE_LOGI("[B16-FLUIDS] role=CLIENT sent 4 fluid intents (2 valid, 2 invalid)");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto vs = coop::prop_verb_sync::DebugStats();
            const auto bs = coop::bucket_sync::DebugStats();
            UE_LOGI("[B16-FLUIDS] role=CLIENT DONE sent=%llu applied=%llu refused=%llu ledger=%zu bucketRecv=%llu bucketApplied=%llu bucketPending=%zu",
                    static_cast<unsigned long long>(vs.intentsSent),
                    static_cast<unsigned long long>(vs.statesApplied),
                    static_cast<unsigned long long>(vs.intentsRefused),
                    vs.ledgerSize,
                    static_cast<unsigned long long>(bs.statesReceived),
                    static_cast<unsigned long long>(bs.statesApplied),
                    bs.pending);
            g_done = true;
        }
    }
    (void)s;
}

void TickWorld(coop::net::Session& s, bool isHost, uint64_t nowMs, uint64_t elapsed) {
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            const bool pooAllowed = coop::spill_policy::IsAllowedSpillClass(L"grime_poo_C");
            const bool blood2Allowed = coop::spill_policy::IsAllowedSpillClass(L"grime_blood2_C");
            const bool dustDenied = !coop::spill_policy::IsAllowedSpillClass(L"grime_dust_C");
            bool waspListed = false;
            for (size_t i = 0; i < ue_wrap::profile::name::kNpcAllowlistSize; ++i) {
                if (std::wstring(ue_wrap::profile::name::kNpcAllowlist[i]) == L"waspSwarm_C") {
                    waspListed = true;
                    break;
                }
            }
            coop::prop_verb_sync::HostCommitState(9201u, 0, coop::net::PropVerbKind::PlantHarvest,
                                                  4, 0.0f, 0.0f, 0, "growingPlant_C", nullptr);
            UE_LOGI("[B16-WORLD] role=HOST checks poo=%d blood2=%d dustDenied=%d waspListed=%d lateCount=%zu",
                    pooAllowed ? 1 : 0, blood2Allowed ? 1 : 0, dustDenied ? 1 : 0,
                    waspListed ? 1 : 0, ue_wrap::profile::name::kNpcAllowlistLate);
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto ws = coop::window_stroke_sync::DebugStats();
            const auto vs = coop::prop_verb_sync::DebugStats();
            UE_LOGI("[B16-WORLD] role=HOST READY_REJOIN winAccept=%llu winRefuse=%llu accepted=%llu refused=%llu ledger=%zu replay=%llu",
                    static_cast<unsigned long long>(ws.accepted),
                    static_cast<unsigned long long>(ws.refusedReach),
                    static_cast<unsigned long long>(vs.intentsAccepted),
                    static_cast<unsigned long long>(vs.intentsRefused),
                    vs.ledgerSize,
                    static_cast<unsigned long long>(vs.replaySent));
            g_step = 2;
        } else if (g_step == 2) {
            const auto vs = coop::prop_verb_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, vs.replaySent, 1ull)) {
                const auto ws = coop::window_stroke_sync::DebugStats();
                UE_LOGI("[B16-WORLD] role=HOST DONE winAccept=%llu winRefuse=%llu accepted=%llu refused=%llu ledger=%zu replay=%llu",
                        static_cast<unsigned long long>(ws.accepted),
                        static_cast<unsigned long long>(ws.refusedReach),
                        static_cast<unsigned long long>(vs.intentsAccepted),
                        static_cast<unsigned long long>(vs.intentsRefused),
                        vs.ledgerSize,
                        static_cast<unsigned long long>(vs.replaySent));
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            coop::prop_verb_sync::ClientSendIntent(9201u, coop::net::PropVerbKind::PlantHarvest,
                                                   4, 0.0f, 0.0f, 0, "growingPlant_C", nullptr);
            coop::prop_verb_sync::ClientSendIntent(9201u, coop::net::PropVerbKind::PlantHarvest,
                                                   1, 0.0f, 0.0f, 0, "growingPlant_C", nullptr);
            coop::net::WindowStrokePayload dab{};
            dab.x = 64.0f; dab.y = 64.0f; dab.size = 16.0f; dab.opac = 0.5f; dab.col = 0.0f;
            s.SendReliable(coop::net::ReliableKind::WindowStroke, &dab, sizeof(dab));
            UE_LOGI("[B16-WORLD] role=CLIENT sent plant harvest intents (1 valid, 1 invalid) + window dab");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto vs = coop::prop_verb_sync::DebugStats();
            UE_LOGI("[B16-WORLD] role=CLIENT DONE sent=%llu applied=%llu refused=%llu ledger=%zu",
                    static_cast<unsigned long long>(vs.intentsSent),
                    static_cast<unsigned long long>(vs.statesApplied),
                    static_cast<unsigned long long>(vs.intentsRefused),
                    vs.ledgerSize);
            g_done = true;
        }
    }
}

}  // namespace

void Tick(coop::net::Session& session) {
    const Mode mode = ReadMode();
    if (mode == Mode::Off || g_done || !session.connected()) return;
    const bool isHost = (session.role() == coop::net::Role::Host);
    if (!isHost && !coop::net_pump::HasAnnouncedWorldReady()) return;
    if (isHost && g_step == 0 && !session.AnyWorldReadyPeer()) return;
    const uint64_t nowMs = coop::net::NowMs();
    if (g_startMs == 0) g_startMs = nowMs;
    const uint64_t elapsed = nowMs - g_startMs;
    switch (mode) {
    case Mode::Actions: TickActions(session, isHost, nowMs, elapsed); break;
    case Mode::Fluids:  TickFluids(session, isHost, nowMs, elapsed);  break;
    case Mode::World:   TickWorld(session, isHost, nowMs, elapsed);   break;
    case Mode::Off:     break;
    }
}

void OnDisconnect() {
    g_startMs = 0;
    g_replayMetMs = 0;
    g_step = 0;
    g_done = false;
}

}  // namespace coop::dev::b16_drill
