// Opt-in LAN exercises. Use only on a disposable world: "full" saves it.
#include "coop/dev/b10_drill.h"
#include "atv_seat.h"
#include "coop/dev/director/director.h"
#include "coop/dev/set_clock.h"
#include "harness/screenshot.h"
#include <charconv>
#include "coop/config/config.h"
#include "coop/dev/director/clear_hand.h"
#include "coop/dev/drill_chat.h"
#include "coop/dev/drill_hand.h"
#include "coop/player/hand_item.h"
#include "coop/interactables/atv_sync.h"
#include "coop/interactables/atv_passenger.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/session/net_pump.h"
#include "coop/session/teleport_client.h"
#include "coop/session/join_progress.h"
#include "ue_wrap/actors/inventory.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/devices/atv_condition.h"
#include "ue_wrap/devices/atv_passenger.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/world_identity.h"
#include <cmath>

namespace coop::dev::b10_drill {
namespace {
namespace A = ue_wrap::atv;
namespace P = ue_wrap::atv_passenger;
namespace C = ue_wrap::atv_condition;
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace CC = ue_wrap::component_calls;
namespace DC = coop::dev::drill_chat;
using ue_wrap::FVector;
using coop::atv_sync::TableView;
struct State {
    uint64_t time = 0, lastLog = 0;
    int step = 0;
    atv_seat::SitTry sit;
    director::ClearHand clear;
    FVector prev{}, start{};
    float low = 0.f, high = 0.f;
    unsigned legs = 0;
    bool reverse = false;
    unsigned seen = 0;
    float distance = 0, maxErr = 0;
    unsigned samples = 0, attempts = 0;
    uint64_t nextTry = 0;
};
State g;
void Next(int step) {
    g.step = step;
    g.time = net::NowMs();
    UE_LOGI("[B10] step=%d", step);
}
float Dist(FVector a, FVector b) {
    const float x = a.X-b.X, y = a.Y-b.Y, z = a.Z-b.Z;
    return std::sqrt(x*x+y*y+z*z);
}
int Count() {
    int n = 0;
    const auto pending = A::ForEachAtv([](void* ctx, void* a, int32_t) {
        if (ue_wrap::world_identity::WorldOf(a) == ue_wrap::world_identity::CurrentWorld() && P::HasDeck(a))
            ++*static_cast<int*>(ctx);
    }, &n);
    return pending ? -1 : n;
}
bool SetFlag(void* a, const wchar_t* name, bool on) {
    int off = -1;
    uint8_t mask = 0;
    if (!R::FindBoolProperty(R::ClassOf(a), name, off, mask)) return false;
    auto& b = static_cast<uint8_t*>(a)[off];
    b = static_cast<uint8_t>(on ? b | mask : b & ~mask);
    return true;
}
void Done(bool ok, const char* why) {
    UE_LOGI("[B10] %s %s distance=%.1f samples=%u maxSeatErr=%.2f", ok ? "PASS" : "FAIL", why,
            g.distance, g.samples, g.maxErr);
    if (!ok) DC::Say("b10 failed");
    g.step = -1;
}
bool Full(const TableView& v) {
    unsigned mask = 0;
    for (auto who : v.passengerSlot) if (who < 4) mask |= 1u << who;
    return v.occupantSlot == 1 && v.syncerSlot == 1 && mask == 13;
}
void Sample(const TableView& v, uint8_t me) {
    auto& reg = players::Registry::Get();
    for (int seat = 0; seat <= P::kDriver; ++seat) {
        const uint8_t who = seat == P::kDriver ? v.occupantSlot : v.passengerSlot[seat];
        if (who >= 4 || (who == me && seat == P::kDriver)) continue;
        auto* rp = who == me ? nullptr : reg.Puppet(who);
        void* body = who == me ? reg.Local() : (rp && rp->valid() ? rp->GetActor() : nullptr);
        FVector pos{}, expected{};
        if (!body || !P::SeatWorldLocation(v.actor, seat, expected) || !E::TryGetActorLocation(body, pos)) continue;
        const auto d = Dist(pos, expected);
        if (d > 40.f && g.maxErr <= 40.f)
            UE_LOGI("[B10] seat error who=%u seat=%d d=%.1f attached=%d", who, seat, d, P::IsRiderOf(body, v.actor));
        g.seen |= 1u << who;
        ++g.samples;
        if (d > g.maxErr) g.maxErr = d;
    }
}
void* DriveLoop(void* a) {
    const int off = R::FindPropertyOffset(R::ClassOf(a), L"audio_car_drive_loop");
    return off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(a)+off) : nullptr;
}

// Three local processes share the same monotonic Windows clock. Schedule
// two real sit verbs before either peer can have seen the other's packet.
void Race(net::Session& session, uint8_t me, void* player, const TableView& v, FVector at, uint64_t elapsed) {
    if (elapsed > 65000) return Done(false, "race timeout");
    void* a = v.actor;
    const auto now = net::NowMs();
    if (!g.step) {
        if (me == 0 && (!session.IsSlotWorldReady(1) || !session.IsSlotWorldReady(2))) return;
        const auto state = g.clear.Tick();
        if (state == director::ClearState::Failed) return Done(false, "clear hand");
        if (state != director::ClearState::Cleared) return;
        if (me == 0) {
            int h=0, m=0, day=1;
            float sun=0;
            if (set_clock::ReadCurrent(h,m,day,sun)) set_clock::SetClock(day,12,0);
        }
        const float side = me==0 ? -210.f : me==1 ? 210.f : -390.f;
        if (!teleport_client::ApplyLocally({at.X+side,at.Y+(me==2 ? -100.f : 0.f),at.Z+120.f,0,0,0}))
            return Done(false, "place");
        if (me) DC::Say(me==1 ? "b10 ready one" : "b10 ready two");
        Next(1);
    } else if (g.step==1) {
        if (me==0) {
            if (!DC::SeenHas("b10 ready one") || !DC::SeenHas("b10 ready two")) return;
            g.nextTry = now + 5000;
            DC::Say("b10 schedule " + std::to_string(g.nextTry));
        } else {
            std::string stamp;
            if (!DC::SeenRestOf("b10 schedule ", &stamp)) return;
            if (std::from_chars(stamp.data(),stamp.data()+stamp.size(),g.nextTry).ec != std::errc{} ||
                g.nextTry < now || g.nextTry > now+6000) return Done(false, "race clock");
        }
        Next(2);
    } else if (g.step==2) {
        if (now < g.nextTry) return;
        if (me < 2) {
            atv_seat::TrySit(player, a, g.sit);
            UE_LOGI("[B10] race request slot=%u now=%llu took=%d", me, now, g.sit.called);
            if (!g.sit.called) return Done(false, "native seat");
        }
        Next(3);
    } else if (g.step==3 && elapsed > 2500) {
        if (v.occupantSlot > 1 || v.syncerSlot != v.occupantSlot ||
            A::IsDriven(a) != (me == v.occupantSlot)) return Done(false, "race ownership");
        UE_LOGI("[B10] race winner=%u local=%d", v.occupantSlot, A::IsDriven(a));
        if (me < 2 && me != v.occupantSlot && !atv_passenger::BoardFromUse(a)) return Done(false, "race passenger");
        if (me == v.occupantSlot) {
            SetFlag(a,L"lights",true);
            CC::CallParamlessNamed(a,L"Upd Lights");
        }
        Next(4);
    } else if (g.step==4) {
        if (me==2) {
            at.Z += 75.f;
            E::SetControlRotation(E::GetController(player), coop::director::LookAt(E::GetCameraLocation(),at));
        }
        if (elapsed < 4500) return;
        if (v.occupantSlot > 1 || v.passengerSlot[0] != 1-v.occupantSlot || !(A::DriveBits(a)&1))
            return Done(false, "race table");
        if (me==2) {
            void* loop = DriveLoop(a);
            const bool audible = loop && R::IsLive(loop) && E::IsAudioComponentPlaying(loop);
            UE_LOGI("[B10] observer loop=%d capture=%d", audible, harness::screenshot::Capture(L"b10-race"));
            if (!audible) return Done(false, "engine silent");
        }
        Next(5);
    } else if (g.step==5 && elapsed >= 3000) {
        if (me == v.occupantSlot && !A::Dismount(a)) return Done(false, "dismount");
        Next(6);
    } else if (g.step==6 && elapsed >= 4000) {
        if (me==2) {
            void* loop = DriveLoop(a);
            if (!loop || !R::IsLive(loop) || E::IsAudioComponentPlaying(loop)) return Done(false, "engine playing");
            UE_LOGI("[B10] observer loop=0 after dismount");
        }
        Done(v.occupantSlot==255 && v.passengerSlot[0]<2, "race");
    }
}
// Parked ATV service followed by a fresh connection to the same host.
void Service(net::Session& session, bool host, bool returning, void* player, void* a, FVector at, uint64_t elapsed) {
    if (elapsed > 140000) return Done(false, "service timeout");
    if (returning) {
        if (elapsed < 4500) return;
        const bool ok = A::GetHealth(a) == 100.f && A::GetFuel(a) > 20.f;
        if (ok) DC::Say("b10 rejoined");
        return Done(ok, "rejoin");
    }
    if (host) {
        // Losing the last guest resets dev_lanes but keeps this same world alive.
        static bool serviced = false;
        if (!g.step && serviced) Next(2);
        if (!g.step) {
            if (!session.IsSlotWorldReady(1)) return;
            C::Snapshot snap{};
            if (!C::Read(a, snap)) return;
            snap.health = 55.f;
            snap.fuel = 20.f;
            if (!C::WriteAccumulators(a, snap)) return Done(false, "service fixture");
            Next(1);
        } else if (g.step == 1 && A::GetHealth(a) == 100.f && A::GetFuel(a) > 20.f) {
            serviced = true;
            UE_LOGI("[B10] host serviced fuel=%.2f hp=%.2f", A::GetFuel(a), A::GetHealth(a));
            Next(2);
        } else if (g.step == 2 && DC::SeenHas("b10 rejoined")) {
            Done(A::GetHealth(a) == 100.f && A::GetFuel(a) > 20.f, "service");
        }
        return;
    }
    if (!g.step) {
        if (A::GetFuel(a) != 20.f || A::GetHealth(a) != 55.f) return;
        if (!teleport_client::ApplyLocally({at.X+205.f,at.Y,at.Z+100.f,0,0,0})) return Done(false, "place");
        Next(1);
    } else if (elapsed >= 3000) {
        const float amount = 35.f;
        if (g.step == 1 || g.step == 3) {
            bool took = g.step == 1 ? drill_hand::TakeIntoHandNow(L"toolbox", L"prop_toolbox_C")
                                   : drill_hand::TakeIntoHandNow(L"gascan", L"prop_gascan_C", &amount);
            if (!took) return Done(false, "tool hand");
        } else if (g.step == 2 || g.step == 4) {
            const bool fuel = g.step == 4;
            void* fn = R::FindDispatchFunctionCached(R::ClassOf(a), fuel ? L"gascanFuel" : L"toolboxFix");
            if (!fn) return Done(false, "service function");
            ue_wrap::ParamFrame frame(fn);
            void* held = hand_item::LocalHandActor();
            if (!held || !frame.valid() || !frame.Set<void*>(fuel ? L"gascan" : L"toolbox", held) ||
                (fuel && !frame.Set<void*>(L"player", player)) || !ue_wrap::Call(a, frame))
                return Done(false, "service call");
        } else {
            return Done(A::GetHealth(a)==100.f && A::GetFuel(a)>20.f, "service");
        }
        Next(g.step+1);
    }
}
}  // namespace

void Tick(net::Session& session) {
    static const auto mode = config::ReadEnv("VOTVCOOP_B10_DRILL");
    const bool full = mode == "full";
    const bool service = mode == "service" || mode == "rejoin";
    if ((!full && !service && mode != "race" && mode != "ride" && mode != "reload" && mode != "fleet") || g.step < 0 ||
        (!session.connected() && mode != "reload")) return;
    const bool host = session.role() == net::Role::Host;
    if (!host && (!net_pump::HasAnnouncedWorldReady() || join_progress::CurrentPhase() != join_progress::Phase::Idle)) return;
    auto& reg = players::Registry::Get();
    void* player = reg.Local();
    const uint8_t me = reg.LocalPeerId();
    TableView v{};
    if (!player || !atv_sync::ReadTable(L"ATV", v) || !v.actor) return;
    if (DC::SeenHas("b10 failed")) return Done(false, "peer");
    const uint64_t now = net::NowMs();
    if (!g.time) g.time = now;
    const uint64_t elapsed = now - g.time;
    void* a = v.actor;
    FVector at{};
    if (!E::TryGetActorLocation(a, at)) return;
    if (now - g.lastLog >= 3000) {
        g.lastLog = now;
        float rig[3][6]{};
        UE_LOGI("[B10] slot=%u step=%d count=%d driver=%u sync=%u seats=%u,%u,%u fuel=%.2f hp=%.2f lights=%u rig=%d distance=%.1f",
                me, g.step, Count(), v.occupantSlot, v.syncerSlot, v.passengerSlot[0], v.passengerSlot[1],
                v.passengerSlot[2], A::GetFuel(a), A::GetHealth(a), A::DriveBits(a)&1, A::ReadRig(a, rig), g.distance);
    }
    if (mode == "race") return Race(session, me, player, v, at, elapsed);
    if (service) return Service(session, host, mode == "rejoin", player, a, at, elapsed);
    if (mode == "reload") {
        if (elapsed > 12000) Done(Count() == 1, "reload");
        return;
    }
    if (elapsed > (g.step == 2 ? 40000 : 155000)) return Done(false, "step timeout");
    switch (g.step) {
    case 0: {
        if (mode == "fleet") { Next(3); break; }
        if (host && !session.IsSlotWorldReady(full ? 3 : 1)) break;
        if (me == 4) { Next(3); break; }
        const auto state = g.clear.Tick();
        if (state == director::ClearState::Failed) return Done(false, "clear hand");
        if (state != director::ClearState::Cleared) break;
        FVector dest{at.X + (me % 2 ? 210.f : -210.f), at.Y + (me >= 2 ? 105.f : -105.f), at.Z+120.f};
        if (!teleport_client::ApplyLocally({dest.X, dest.Y, dest.Z, 0, 0, 0})) return Done(false, "placement");
        Next(1);
        break;
    }
    case 1:
        if (elapsed < 3500) break;
        if (me == 1) {
            if (!atv_seat::TrySit(player, a, g.sit)) break;
            if (v.occupantSlot != 1) return Done(false, "sit");
        }
        if (v.occupantSlot != 1) break;
        Next(2);
        break;
    case 2:
        if (me != 1 && elapsed > 1200 && !atv_passenger::LocalIsPassenger()) {
            if (now < g.nextTry) break;
            g.nextTry = now + 2500;
            if (++g.attempts > 3) return Done(false, "lost seat");
            if (!atv_passenger::BoardFromUse(a)) return Done(false, "board");
            break;
        }
        if (full ? Full(v) : v.passengerSlot[0] == 0) {
            if (host) UE_LOGI("[B10] riders ready");
            Next(full && me == 2 ? 6 : 3);
        }
        break;
    case 6:
        if (elapsed < 500) break;
        E::DetachActorFromParent(player);
        Next(7);
        break;
    case 7:
        if (elapsed < 2000) break;
        if (atv_passenger::LocalIsPassenger() || Full(v)) return Done(false, "lost rider still seated");
        if (!atv_passenger::BoardFromUse(a)) return Done(false, "reboard");
        UE_LOGI("[B10] detached rider slot=2 confirmed out, boarding again");
        Next(3);
        break;
    case 3: {
        if (full && (!Full(v) || Count() != 2)) break;
        if (mode == "fleet" && Count() != 2) break;
        if (elapsed < 2500) break;
        if (host) {
            if (full || mode == "fleet") {
                if (!session.IsSlotWorldReady(full ? 4 : 1)) break;
                void* save = ue_wrap::inventory::ResolveSaveSlot();
                if (!save || !CC::CallParamlessNamed(save, L"save")) return Done(false, "save");
                UE_LOGI("[B10] save called count=%d", Count());
            }
            DC::Say("b10 start");
        } else if (!DC::SeenHas("b10 start")) break;
        if (me == 1 && mode != "fleet") {
            SetFlag(a, L"lights", true);
            CC::CallParamlessNamed(a, L"Upd Lights");
            SetFlag(a, L"Brake", false);
            CC::CallParamlessNamed(a, L"setBrake");
            // A measured strip inside the test garage. The stock rig points
            // towards -Y. Keep clear of the door and the loaned ATV behind us.
            if (std::fabs(at.Y - 965.f) > 60.f || std::fabs(at.X + 1955.f) > 60.f)
                return Done(false, "unexpected garage");
            g.start = at;
            g.low = g.high = at.Y;
            SetFlag(a, L"input_forward", true);
        }
        g.prev = at;
        Next(4);
        break;
    }
    case 4: {
        if (mode == "fleet") {
            if (elapsed >= 12000) Done(Count()==2, "fleet");
            break;
        }
        const float delta = Dist(g.prev, at);
        if (delta < 600.f) g.distance += std::fabs(at.Y - g.prev.Y);
        g.prev = at;
        if (A::GetHealth(a) > 0.f) Sample(v, me);
        if (me == 1) {
            // Exercise the native throttle first, then pace the physical body
            // on the guest only. Count actual shuttle travel, never correction
            // jitter or motion across the strip. No teleport or mirror writes.
            if (at.Y < g.low) g.low = at.Y;
            if (at.Y > g.high) g.high = at.Y;
            if (elapsed < 115000 && (g.legs < 38 || g.distance < 22000.f)) {
                if ((!g.reverse && at.Y <= 340.f) || (g.reverse && at.Y >= 955.f)) {
                    ++g.legs;
                    g.reverse = !g.reverse;
                    SetFlag(a, L"input_back", g.reverse);
                    SetFlag(a, L"input_forward", !g.reverse);
                    UE_LOGI("[B10] garage leg=%u Y=%.1f", g.legs, at.Y);
                }
                if (g.start.Y - at.Y > 100.f || elapsed > 1200 || g.legs) {
                    FVector lin{}, ang{};
                    if (!E::GetActorRootPhysicsVelocity(a, lin, ang)) return Done(false, "velocity");
                    const float remain = g.reverse ? 955.f - at.Y : at.Y - 340.f;
                    const float speed = remain > 185.f ? 530.f : 130.f + 2.16f * remain;
                    lin.Y = g.reverse ? speed : -speed;
                    lin.X = (g.start.X-at.X) * 2.f;
                    if (std::fabs(lin.X) > 300.f || remain > 800.f ||
                        !E::SetActorRootPhysicsVelocity(a, lin, ang)) return Done(false, "strip");
                }
                break;
            }
            UE_LOGI("[B10] garage legs=%u Y=%.1f..%.1f", g.legs, g.low, g.high);
            if (g.legs < 38) return Done(false, "short drive");
            SetFlag(a, L"input_back", false);
            SetFlag(a, L"input_forward", false);
            C::Snapshot snap{};
            if (!C::Read(a, snap)) return Done(false, "no condition");
            snap.fuel = 0.f;
            snap.health = 0.f;
            snap.fixes[0] = -90;
            snap.spareFixes = 90;
            if (!C::WriteAccumulators(a, snap)) return Done(false, "write");
            C::CallVerb(a, C::Verb::CheckRunout);
            DC::Say("b10 empty");
        } else if (!DC::SeenHas("b10 empty")) break;
        Next(5);
        break;
    }
    case 5: {
        if (elapsed < 8000) break;
        C::Snapshot snap{};
        if (!C::Read(a, snap)) return Done(false, "no final condition");
        // Native explode moves a broken ATV from zero health to -1.
        const bool empty = snap.fuel == 0.f && (snap.health == 0.f || snap.health == -1.f);
        UE_LOGI("[B10] final fuel=%.2f hp=%.2f", snap.fuel, snap.health);
        const bool released = v.occupantSlot==255 && !A::IsDriven(a) && v.passengerSlot[0]==255 && v.passengerSlot[1]==255 && v.passengerSlot[2]==255;
        const bool bounded = me==1 || (snap.fixes[0]==-1 && snap.spareFixes==3);
        UE_LOGI("[B10] empty=%d released=%d fixes=%d spareFixes=%d", empty, released, snap.fixes[0], snap.spareFixes);
        const unsigned expected = (full ? 15u : 3u) & (me == 1 ? ~2u : ~0u);
        UE_LOGI("[B10] measured riders mask=%u expected=%u", g.seen, expected);
        Done(empty && released && bounded && g.distance >= (me == 1 ? 20000.f : 19500.f) &&
             g.seen == expected && g.samples && g.maxErr < 40.f, "ride");
        break;
    }
    }
}

void OnDisconnect() { g = State{}; }
}  // namespace coop::dev::b10_drill
