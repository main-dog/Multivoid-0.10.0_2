// coop/dev/b17_drill.cpp -- see coop/dev/b17_drill.h.

#include "coop/dev/b17_drill.h"

#include "coop/config/config.h"
#include "coop/interactables/laptop_buffer_sync.h"
#include "coop/items/link_policy.h"
#include "coop/items/link_sync.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/props/rc_control_policy.h"
#include "coop/props/rc_control_sync.h"
#include "coop/session/net_pump.h"
#include "coop/world/building_policy.h"
#include "coop/world/building_sync.h"
#include "coop/world/bury_policy.h"
#include "coop/world/bury_sync.h"
#include "coop/world/content_policy.h"
#include "coop/world/content_sync.h"
#include "coop/world/shot_policy.h"
#include "coop/world/shot_sync.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/engine/world_identity.h"

#include <cstdint>
#include <string>

namespace coop::dev::b17_drill {
namespace {

enum class Mode : uint8_t { Off, BuildLink, ContentBury, ShotsRc };

Mode ReadMode() {
    static Mode s_mode = Mode::Off;
    static bool s_checked = false;
    if (s_checked) return s_mode;
    s_checked = true;
    const std::string v = coop::config::ReadEnv("VOTVCOOP_B17_DRILL");
    if (v == "build_link") s_mode = Mode::BuildLink;
    else if (v == "content_bury") s_mode = Mode::ContentBury;
    else if (v == "shots_rc") s_mode = Mode::ShotsRc;
    if (s_mode != Mode::Off) UE_LOGI("[B17-DRILL] armed mode=%s", v.c_str());
    return s_mode;
}

uint64_t g_startMs = 0;
uint64_t g_replayMetMs = 0;
uint32_t g_step = 0;
bool g_done = false;
bool g_isHostLatched = false;
uint32_t g_worldGen = 0;

bool HostShouldFinish(uint64_t nowMs, uint64_t elapsed, bool met) {
    if (met) {
        if (g_replayMetMs == 0) g_replayMetMs = nowMs;
        if ((nowMs - g_replayMetMs) >= 4000ull) return true;
    }
    return elapsed >= 110000ull;
}

void TickBuildLink(bool isHost, uint64_t nowMs, uint64_t elapsed) {
    using BOp = coop::building_policy::BuildOp;
    using LOp = coop::link_policy::LinkOp;
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            coop::building_sync::HostCommitPiece(8001u, 0, BOp::Place, 100.0f, 200.0f, 50.0f,
                                                 0.0f, 0.0f, 0.0f, 100.0f, 0, "builtWall_C");
            coop::link_sync::HostCommitLink(8101u, 0, LOp::HosePlace, 10u, 20u,
                                            10.0f, 20.0f, 30.0f, 400.0f, 0, "hose_host");
            UE_LOGI("[B17-BUILD] role=HOST seeded piece=8001 link=8101");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto bs = coop::building_sync::DebugStats();
            const auto ls = coop::link_sync::DebugStats();
            UE_LOGI("[B17-BUILD] role=HOST READY_REJOIN bAcc=%llu bRef=%llu bLed=%zu bRep=%llu lAcc=%llu lRef=%llu lLed=%zu lRep=%llu",
                    static_cast<unsigned long long>(bs.intentsAccepted),
                    static_cast<unsigned long long>(bs.intentsRefused),
                    bs.ledgerSize,
                    static_cast<unsigned long long>(bs.replaySent),
                    static_cast<unsigned long long>(ls.intentsAccepted),
                    static_cast<unsigned long long>(ls.intentsRefused),
                    ls.ledgerSize,
                    static_cast<unsigned long long>(ls.replaySent));
            g_step = 2;
        } else if (g_step == 2) {
            const auto bs = coop::building_sync::DebugStats();
            const auto ls = coop::link_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, bs.replaySent >= 2 && ls.replaySent >= 1)) {
                UE_LOGI("[B17-BUILD] role=HOST DONE bAcc=%llu bRef=%llu bLed=%zu bRep=%llu lAcc=%llu lRef=%llu lLed=%zu lRep=%llu",
                        static_cast<unsigned long long>(bs.intentsAccepted),
                        static_cast<unsigned long long>(bs.intentsRefused),
                        bs.ledgerSize,
                        static_cast<unsigned long long>(bs.replaySent),
                        static_cast<unsigned long long>(ls.intentsAccepted),
                        static_cast<unsigned long long>(ls.intentsRefused),
                        ls.ledgerSize,
                        static_cast<unsigned long long>(ls.replaySent));
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            // Building: 3 valid (wall, nail_ax_super, poster), 2 invalid (bad class, NaN/huge coord)
            coop::building_sync::ClientSendIntent(8002u, BOp::Place, 120.0f, 220.0f, 50.0f, 0.0f, 90.0f, 0.0f, 1.0f, 0, "wall_C");
            coop::building_sync::ClientSendIntent(8003u, BOp::Place, 125.0f, 225.0f, 55.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0, "nail_ax_super_C");
            coop::building_sync::ClientSendIntent(8004u, BOp::Place, 130.0f, 230.0f, 60.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0, "poster_C");
            coop::building_sync::ClientSendIntent(8005u, BOp::Place, 10.0f, 10.0f, 10.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0, "prop_evilBuild_C");
            coop::building_sync::ClientSendIntent(8006u, BOp::Place, 9999999.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0, "wall_C");
            // Links: 2 valid (wire connect, hook take), 1 invalid (bad op 99)
            coop::link_sync::ClientSendIntent(8102u, LOp::WireConnect, 11u, 22u, 15.0f, 25.0f, 35.0f, 300.0f, 0, "wire_1");
            coop::link_sync::ClientSendIntent(8103u, LOp::HookTake, 0u, 0u, 0.0f, 0.0f, 0.0f, 0.0f, 0, "mvhook_none");
            coop::link_sync::ClientSendIntent(8104u, static_cast<LOp>(99), 1u, 2u, 0.0f, 0.0f, 0.0f, 0.0f, 0, "bad");
            UE_LOGI("[B17-BUILD] role=CLIENT sent building+link intents");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto bs = coop::building_sync::DebugStats();
            const auto ls = coop::link_sync::DebugStats();
            UE_LOGI("[B17-BUILD] role=CLIENT DONE bSent=%llu bApp=%llu bRef=%llu bLed=%zu lSent=%llu lApp=%llu lRef=%llu lLed=%zu",
                    static_cast<unsigned long long>(bs.intentsSent),
                    static_cast<unsigned long long>(bs.statesApplied),
                    static_cast<unsigned long long>(bs.intentsRefused),
                    bs.ledgerSize,
                    static_cast<unsigned long long>(ls.intentsSent),
                    static_cast<unsigned long long>(ls.statesApplied),
                    static_cast<unsigned long long>(ls.intentsRefused),
                    ls.ledgerSize);
            g_done = true;
        }
    }
}

void TickContentBury(bool isHost, uint64_t nowMs, uint64_t elapsed) {
    using CKind = coop::content_policy::ContentKind;
    using BOp = coop::bury_policy::BuryOp;
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            coop::content_sync::SetPolicyMode(coop::content_policy::ContentPolicyMode::AllowAll);
            coop::content_sync::HostCommitContent(8201u, 0, CKind::Whiteboard, 0x11223344ull, 0, "board_main.png");
            coop::bury_sync::HostSeedMound(8301u, 50.0f, 60.0f, 10.0f, "prop_gold_C");
            UE_LOGI("[B17-CONTENT] role=HOST seeded content=8201 mound=8301 (mode=AllowAll)");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto cs = coop::content_sync::DebugStats();
            const auto bs = coop::bury_sync::DebugStats();
            UE_LOGI("[B17-CONTENT] role=HOST READY_REJOIN cAcc=%llu cRef=%llu cLed=%zu cRep=%llu bAcc=%llu bRef=%llu digs=%llu dupRef=%llu drops=%llu bRep=%llu",
                    static_cast<unsigned long long>(cs.intentsAccepted),
                    static_cast<unsigned long long>(cs.intentsRefused),
                    cs.ledgerSize,
                    static_cast<unsigned long long>(cs.replaySent),
                    static_cast<unsigned long long>(bs.intentsAccepted),
                    static_cast<unsigned long long>(bs.intentsRefused),
                    static_cast<unsigned long long>(bs.digsAwarded),
                    static_cast<unsigned long long>(bs.duplicateDigsRefused),
                    static_cast<unsigned long long>(bs.oreDrops),
                    static_cast<unsigned long long>(bs.replaySent));
            g_step = 2;
        } else if (g_step == 2) {
            const auto cs = coop::content_sync::DebugStats();
            const auto bs = coop::bury_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, cs.replaySent >= 1 && bs.replaySent >= 1)) {
                UE_LOGI("[B17-CONTENT] role=HOST DONE cAcc=%llu cRef=%llu cLed=%zu cRep=%llu bAcc=%llu bRef=%llu digs=%llu dupRef=%llu drops=%llu bRep=%llu",
                        static_cast<unsigned long long>(cs.intentsAccepted),
                        static_cast<unsigned long long>(cs.intentsRefused),
                        cs.ledgerSize,
                        static_cast<unsigned long long>(cs.replaySent),
                        static_cast<unsigned long long>(bs.intentsAccepted),
                        static_cast<unsigned long long>(bs.intentsRefused),
                        static_cast<unsigned long long>(bs.digsAwarded),
                        static_cast<unsigned long long>(bs.duplicateDigsRefused),
                        static_cast<unsigned long long>(bs.oreDrops),
                        static_cast<unsigned long long>(bs.replaySent));
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            // Content: 2 valid (poster, 3d model), 1 path traversal refused
            coop::content_sync::ClientSendIntent(8202u, CKind::CustomPoster, 0xAABBCCDDull, 0, "posters/map.png");
            coop::content_sync::ClientSendIntent(8203u, CKind::Print3DModel, 0x55667788ull, 0, "models/vase.obj");
            coop::content_sync::ClientSendIntent(8204u, CKind::CustomPoster, 0xDEADull, 0, "../evil.png");
            // Bury: detect mound, dig mound (first succeeds, second returns RefusedAlreadyDug), mine coal vein x3 (1 drop)
            coop::bury_sync::ClientSendIntent(0u, BOp::DetectMound, 55.0f, 65.0f, 10.0f, 500.0f, nullptr);
            coop::bury_sync::ClientSendIntent(8301u, BOp::DigMound, 50.0f, 60.0f, 10.0f, 0.0f, nullptr);
            coop::bury_sync::ClientSendIntent(8301u, BOp::DigMound, 50.0f, 60.0f, 10.0f, 0.0f, nullptr);
            coop::bury_sync::ClientSendIntent(8401u, BOp::MineVein, 0.0f, 0.0f, 0.0f, 0.0f, "prop_coalVein_C");
            coop::bury_sync::ClientSendIntent(8401u, BOp::MineVein, 0.0f, 0.0f, 0.0f, 0.0f, "prop_coalVein_C");
            coop::bury_sync::ClientSendIntent(8401u, BOp::MineVein, 0.0f, 0.0f, 0.0f, 0.0f, "prop_coalVein_C");
            UE_LOGI("[B17-CONTENT] role=CLIENT sent content+bury intents");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto cs = coop::content_sync::DebugStats();
            const auto bs = coop::bury_sync::DebugStats();
            const int lapCanon = coop::laptop_buffer_sync::HasAdoptedFirstCanonical() ? 1 : 0;
            UE_LOGI("[B17-CONTENT] role=CLIENT DONE cSent=%llu cApp=%llu cRef=%llu cLed=%zu bSent=%llu bApp=%llu bRef=%llu laptopCanon=%d",
                    static_cast<unsigned long long>(cs.intentsSent),
                    static_cast<unsigned long long>(cs.statesApplied),
                    static_cast<unsigned long long>(cs.intentsRefused),
                    cs.ledgerSize,
                    static_cast<unsigned long long>(bs.intentsSent),
                    static_cast<unsigned long long>(bs.statesApplied),
                    static_cast<unsigned long long>(bs.intentsRefused),
                    lapCanon);
            g_done = true;
        }
    }
}

void TickShotsRc(bool isHost, uint64_t nowMs, uint64_t elapsed) {
    using SOp = coop::shot_policy::ShotOp;
    using ROp = coop::rc_control_policy::RcOp;
    if (isHost) {
        if (g_step == 0 && elapsed >= 2000) {
            UE_LOGI("[B17-SHOTS] role=HOST armed for shot+rc verification");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 12000) {
            const auto ss = coop::shot_sync::DebugStats();
            const auto rs = coop::rc_control_sync::DebugStats();
            UE_LOGI("[B17-SHOTS] role=HOST READY_REJOIN sAcc=%llu sRef=%llu muzzle=%llu rAcc=%llu rRef=%llu autoRel=%llu leases=%zu",
                    static_cast<unsigned long long>(ss.intentsAccepted),
                    static_cast<unsigned long long>(ss.intentsRefused),
                    static_cast<unsigned long long>(ss.muzzleOffsetsApplied),
                    static_cast<unsigned long long>(rs.intentsAccepted),
                    static_cast<unsigned long long>(rs.intentsRefused),
                    static_cast<unsigned long long>(rs.autoReleased),
                    rs.activeLeases);
            g_step = 2;
        } else if (g_step == 2) {
            const auto ss = coop::shot_sync::DebugStats();
            const auto rs = coop::rc_control_sync::DebugStats();
            if (HostShouldFinish(nowMs, elapsed, rs.autoReleased >= 1 && rs.intentsAccepted >= 4)) {
                UE_LOGI("[B17-SHOTS] role=HOST DONE sAcc=%llu sRef=%llu muzzle=%llu rAcc=%llu rRef=%llu autoRel=%llu leases=%zu",
                        static_cast<unsigned long long>(ss.intentsAccepted),
                        static_cast<unsigned long long>(ss.intentsRefused),
                        static_cast<unsigned long long>(ss.muzzleOffsetsApplied),
                        static_cast<unsigned long long>(rs.intentsAccepted),
                        static_cast<unsigned long long>(rs.intentsRefused),
                        static_cast<unsigned long long>(rs.autoReleased),
                        rs.activeLeases);
                g_done = true;
            }
        }
    } else {
        if (g_step == 0 && elapsed >= 3000) {
            // Shots: 2 valid (fungun_igetis, prop_funGun_C), 1 dup shotId, 1 bad class
            coop::shot_sync::ClientSendShot(8501u, SOp::Fire, 0.0f, 0.0f, 100.0f, 1.0f, 0.0f, 0.0f, "fungun_igetis_C");
            coop::shot_sync::ClientSendShot(8502u, SOp::Fire, 0.0f, 0.0f, 100.0f, 0.0f, 1.0f, 0.0f, "prop_funGun_C");
            coop::shot_sync::ClientSendShot(8501u, SOp::Fire, 0.0f, 0.0f, 100.0f, 1.0f, 0.0f, 0.0f, "fungun_igetis_C");
            coop::shot_sync::ClientSendShot(8503u, SOp::Fire, 0.0f, 0.0f, 100.0f, 1.0f, 0.0f, 0.0f, "prop_fakeGun_C");
            // RC: acquire prop_rdrone_C, update state, intentionally refuse cargo drone_C
            coop::rc_control_sync::ClientSendOp(8601u, ROp::AcquireLease, 10.0f, 20.0f, 30.0f, 90.0f, 1u, "prop_rdrone_C");
            coop::rc_control_sync::ClientSendOp(8601u, ROp::UpdateState, 15.0f, 25.0f, 35.0f, 88.5f, 3u, "prop_rdrone_C");
            coop::rc_control_sync::ClientSendOp(8602u, ROp::AcquireLease, 0.0f, 0.0f, 0.0f, 100.0f, 0u, "drone_C");
            UE_LOGI("[B17-SHOTS] role=CLIENT sent shot+rc intents (kept rdrone lease for disconnect test)");
            g_step = 1;
        } else if (g_step == 1 && elapsed >= 10000) {
            const auto ss = coop::shot_sync::DebugStats();
            const auto rs = coop::rc_control_sync::DebugStats();
            UE_LOGI("[B17-SHOTS] role=CLIENT DONE sSent=%llu sApp=%llu sRef=%llu rSent=%llu rApp=%llu rRef=%llu leases=%zu",
                    static_cast<unsigned long long>(ss.intentsSent),
                    static_cast<unsigned long long>(ss.statesApplied),
                    static_cast<unsigned long long>(ss.intentsRefused),
                    static_cast<unsigned long long>(rs.intentsSent),
                    static_cast<unsigned long long>(rs.statesApplied),
                    static_cast<unsigned long long>(rs.intentsRefused),
                    rs.activeLeases);
            g_done = true;
        }
    }
}

}  // namespace

void Tick(coop::net::Session& session) {
    const Mode mode = ReadMode();
    if (mode == Mode::Off || g_done || !session.connected()) return;
    const bool isHost = (session.role() == coop::net::Role::Host);
    g_isHostLatched = isHost;
    ue_wrap::world_identity::CurrentWorld();
    g_worldGen = ue_wrap::world_identity::Generation();
    if (!isHost && !coop::net_pump::HasAnnouncedWorldReady()) return;
    if (isHost && g_step == 0 && !session.AnyWorldReadyPeer()) return;
    const uint64_t nowMs = coop::net::NowMs();
    if (g_startMs == 0) g_startMs = nowMs;
    const uint64_t elapsed = nowMs - g_startMs;
    switch (mode) {
    case Mode::BuildLink:   TickBuildLink(isHost, nowMs, elapsed);   break;
    case Mode::ContentBury: TickContentBury(isHost, nowMs, elapsed); break;
    case Mode::ShotsRc:     TickShotsRc(isHost, nowMs, elapsed);     break;
    case Mode::Off:         break;
    }
}

void OnDisconnect() {
    ue_wrap::world_identity::CurrentWorld();
    const uint32_t gen = ue_wrap::world_identity::Generation();
    if (g_isHostLatched && gen == g_worldGen && g_step >= 1 && !g_done) {
        return;  // keep host drill waiting in step 2 across CLIENT -> REJOIN gap
    }
    g_startMs = 0;
    g_replayMetMs = 0;
    g_step = 0;
    g_done = false;
}

}  // namespace coop::dev::b17_drill
