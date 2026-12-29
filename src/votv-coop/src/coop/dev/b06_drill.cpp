// Opt-in integration checks on an isolated world. No gameplay changes unless B06 is requested.
#include "coop/config/config.h"
#include "coop/dev/b06_drill.h"
#include "coop/dev/drill_chat.h"
#include "coop/element/death_seam.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/hand_history.h"
#include "coop/player/players_registry.h"
#include "coop/player/puppet_identity.h"
#include "coop/player/remote_player.h"
#include "coop/props/host_spawn_watcher.h"
#include "coop/props/prop_key_index.h"
#include "coop/props/prop_snapshot.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/text/utf8_codec.h"
#include "coop/world/event_cue_sync.h"
#include "coop/world/event_fire_sync.h"
#include "ue_wrap/actors/chip_pile.h"
#include "ue_wrap/actors/kerfus.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_family.h"
#include "ue_wrap/core/script_fingerprint.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/ufunction_hook.h"
#include "ue_wrap/devices/miner.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_pawn.h"
#include "ue_wrap/engine/engine_physics.h"
#include "ue_wrap/facts/function_row.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>
#include <utility>

namespace coop::dev::b06_drill {
namespace {
namespace R = ue_wrap::reflection;
namespace OI = ue_wrap::object_index;
namespace FP = ue_wrap::script_fingerprint;
namespace SG = ue_wrap::script_gate;
namespace HH = coop::hand_history;
struct Target { const wchar_t* folder; const wchar_t* name; const wchar_t* fn; };
constexpr Target kLate[] = {
    {L"", L"kelura", L"BndEvt__kelura_Sphere_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature"},
    {L"triggers/", L"trigger_box_openMapTransition", L"BndEvt__Box_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature"},
    {L"triggers/", L"trigger_openLevel", L"runTrigger"},
    {L"", L"tutorWall_spikes", L"runTrigger"},
    {L"tickers/", L"ticker_egSpawner", L"ReceiveTick"},
};
void* Load(const Target& row) {
    std::wstring path = std::wstring(L"/Game/objects/") + row.folder + row.name + L"." + row.name + L"_C";
    return ue_wrap::asset_load::LoadObjectByPath(path.c_str());
}
int created[12]{};
void OnCreated(void* ctx, void*, void*, int32_t) { ++*static_cast<int*>(ctx); }
UE_FACT_FN(kProbe, "dev.b06_drill", nullptr, L"runEvent", AnyClass);
void Probe(const SG::Call&) {}
void RegisterProbes() {
    UE_LOGI("[B06] isolated native128=%d fifo1100=%d",
            int(ue_wrap::ufunction_hook::DebugCapacity()), int(host_spawn_watcher::DebugBirthQueue()));
    bool ok = true;
    for (int& v : created) {
        OI::Listener l{&v, &OnCreated, nullptr};
        ok &= OI::AddListener(l) && OI::AddListener(l);
    }
    constexpr int base = 0x620000;
    constexpr int count = 820;
    for (int i = 0; i < count; ++i)
        for (int j = 0; j < 2; ++j)
            ok &= SG::WatchName(kProbe, base + i, nullptr, &Probe);
    SG::ResolvePendingNames();
    int n = 0;
    SG::DebugForEachWatch([](void* ctx, void*, const wchar_t*, const wchar_t*, int tag) {
        if (tag >= base && tag < base + count) ++*static_cast<int*>(ctx);
    }, &n);
    for (int i = 0; i < count; ++i) {
        ok &= SG::NameWatchLive(kProbe, base + i);
        ok &= SG::UnwatchName(kProbe, base + i, nullptr, &Probe);
    }
    int hooks = 0;
    ue_wrap::ufunction_hook::DebugForEachHook([](void* ctx, void*, bool) {
        ++*static_cast<int*>(ctx);
    }, &hooks);
    UE_LOGI("[B06] registrations ok=%d name=%d/%d hooks=%d", int(ok), n, count, hooks);
}
void LoadLate() {
    for (const auto& row : kLate) {
        void* cls = Load(row);
        void* fn = cls ? R::FindFunction(cls, row.fn) : nullptr;
        if (!fn) {
            UE_LOGW("[B06] unresolved %ls class=%p", row.name, cls);
            continue;
        }
        auto fp = FP::Of(fn);
        UE_LOGI("[B06] ref %ls ok=%d sig=%016llx body=%016llx path=%s", row.name,
                int(fp.ok), fp.sigHash, fp.bodyHash, FP::PathOf(fn).c_str());
    }
    Load({L"", L"prop_roomba_mx", nullptr});
}
namespace E = ue_wrap::engine;
namespace PR = ue_wrap::prop;
struct Wall {
    ue_wrap::CachedObjRef actor;
    std::wstring key;
    ue_wrap::FVector pos{};
    ue_wrap::FRotator rot{};
    uint64_t at = 0;
    int phase = 0;
    bool last = false;
};
bool Stuck(void* o) { return PR::IsFrozen(o) || PR::IsStatic(o); }
void* Component(void* o) {
    const int off = R::FindPropertyOffset(R::ClassOf(o), L"comp_wallAttachable");
    return off >= 0 ? *reinterpret_cast<void**>(static_cast<uint8_t*>(o) + off) : nullptr;
}
void PickWall(Wall& w) {
    void* cls = OI::ClassByName(L"prop_wallAttachable_pryable_C");
    OI::ForEachInstanceIncludingDerived(cls, [](void* data, void* o, int32_t) {
        auto& row = *static_cast<Wall*>(data);
        if (R::NameStartsWith(R::NameOf(o), L"Default__") || !Stuck(o)) return;
        const auto key = PR::GetInteractableKeyString(o);
        if (key.empty() || key == L"None" || (!row.key.empty() && row.key <= key)) return;
        if (!Component(o)) return;
        row.key = key;
        row.actor.Set(o);
    }, &w);
}
bool SetHolding(void* comp, bool on) {
    int32_t off = -1;
    uint8_t mask = 0;
    if (!R::FindBoolProperty(R::ClassOf(comp), L"holding", off, mask) || off < 0) return false;
    auto& flags = static_cast<uint8_t*>(comp)[off];
    flags = on ? (flags | mask) : (flags & ~mask);
    return true;
}
bool Unstick(void* comp) {
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(comp), L"unstick");
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && f.Set<bool>(L"withTool", true) && ue_wrap::Call(comp, f);
}
// Hold the sign against its original wall while the actual Blueprint traces the wall
// and its half-second timer runs. Only the game may change the stuck flags.
void WallTick(net::Session& s, bool late) {
    static Wall w;
    const bool host = s.role() == net::Role::Host;
    const auto now = net::NowMs();
    if (w.phase == 8 && !s.IsSlotWorldReady(1)) w.phase = 9;
    if (w.phase == 99 || !s.connected()) return;
    if (host ? (!s.IsSlotWorldReady(1) || !prop_snapshot::IsBracketClosed(1))
             : (!net_pump::HasAnnouncedWorldReady() || join_progress::CurrentPhase() != join_progress::Phase::Idle)) return;
    if (w.phase == 9) {
        drill_chat::Say("[wall-key] " + text::ToUtf8(w.key));
        UE_LOGI("[B06-wall] rejoined key=%ls stuck=%d", w.key.c_str(), w.actor.Get() ? int(Stuck(w.actor.Get())) : -1);
        w.phase = 99;
        return;
    }
    if (late) {
        if (!w.at) {
            std::string key;
            if (!drill_chat::SeenRestOf("[wall-key] ", &key)) return;
            if (!text::FromUtf8Strict(key.data(), key.size(), &w.key)) return;
            w.at = now;
        }
        if (now - w.at < 5000) return;
        void* copy = prop_key_index::Find(w.key);
        UE_LOGI("[B06-wall] late key=%ls exists=%d stuck=%d", w.key.c_str(), int(copy != nullptr), copy ? int(Stuck(copy)) : -1);
        w.phase = 99;
        return;
    }
    if (!w.phase) {
        PickWall(w);
        void* actor = w.actor.Get();
        if (!actor || !E::TryGetActorLocation(actor, w.pos) || !E::TryGetActorRotation(actor, w.rot)) {
            UE_LOGW("[B06-wall] INVALID no attached prop");
            w.phase = 99;
            return;
        }
        UE_LOGI("[B06-wall] key=%ls cls=%ls", w.key.c_str(), R::ClassNameOf(actor).c_str());
        w.at = now;
        w.last = true;
        w.phase = host ? 1 : 4;
    }
    void* o = w.actor.Get();
    if (!o) return;
    void* c = Component(o);
    if (!c) return;
    const bool stuck = Stuck(o);
    if (stuck != w.last) {
        UE_LOGI("[B06-wall] edge key=%ls phase=%d stuck=%d", w.key.c_str(), w.phase, int(stuck));
        w.last = stuck;
    }
    const auto elapsed = now - w.at;
    auto next = [&](int p) { w.phase = p; w.at = now; };
    if (elapsed > 35000) {
        SetHolding(c, false);
        UE_LOGW("[B06-wall] INVALID timeout phase=%d", w.phase);
        next(99);
    } else if (w.phase == 1 && elapsed > (host ? 9000 : 2200)) {
        bool ok = Unstick(c);
        UE_LOGI("[B06-wall] unstick call=%d stuck=%d", int(ok), int(Stuck(o)));
        next(2);
    } else if (w.phase == 2 || w.phase == 3) {
        if (stuck && w.phase == 3) {
            SetHolding(c, false);
            UE_LOGI("[B06-wall] own commit key=%ls", w.key.c_str());
            next(host ? 4 : 6);
            return;
        }
        if (stuck) return;
        E::SetActorLocation(o, w.pos);
        E::SetActorRotation(o, w.rot);
        if (auto* mesh = PR::GetStaticMesh(o)) {
            E::SetComponentLinearVelocity(mesh, 0, 0, 0);
            E::SetComponentAngularVelocity(mesh, 0, 0, 0);
        }
        if (w.phase == 2 && elapsed > 2200) {
            E::SetActorSimulatePhysics(o, true);
            void* fn = R::FindDispatchFunctionCached(R::ClassOf(c), L"sticking");
            bool ran = false;
            if (fn && SetHolding(c, true)) {
                ue_wrap::ParamFrame f(fn);
                ran = f.valid() && ue_wrap::Call(c, f);
            }
            UE_LOGI("[B06-wall] sticking ran=%d", int(ran));
            next(3);
        }
    } else if (w.phase == 4 && !stuck) next(5);
    else if (w.phase == 5 && stuck) {
        UE_LOGI("[B06-wall] peer commit key=%ls", w.key.c_str());
        next(host ? 7 : 1);
    } else if (w.phase == 6 && elapsed > 2500) {
        UE_LOGI("[B06-wall] client done");
        next(99);
    } else if (w.phase == 7 && elapsed > 4000) {
        bool ok = Unstick(c);
        UE_LOGI("[B06-wall] ready for rejoin key=%ls ok=%d free=%d", w.key.c_str(), int(ok), int(!Stuck(o)));
        next(8);
    }
}

ue_wrap::CachedObjRef pile, miner, kerfus;
namespace DS = coop::element::death_seam;
int minerEnds[20]{};
int propEnds[20]{};
template<size_t I> void MinerEnd(const DS::ActorEnd&) { ++minerEnds[I]; }
template<size_t I> void PropEnd(const DS::Death&) { ++propEnds[I]; }
template<size_t... I> bool SubscribeAll(std::index_sequence<I...>) {
    return ((DS::SubscribeClass(L"prop_miner_C", &MinerEnd<I>) &&
             DS::Subscribe(element::ElementType::Prop, &PropEnd<I>)) && ...);
}
void SpawnSubjects() {
    ue_wrap::FVector p{};
    if (!E::TryGetActorLocation(players::Registry::Get().Local(), p)) return;
    auto spawn = [&](const wchar_t* name, ue_wrap::CachedObjRef& ref, float right) {
        void* cls = Load({L"", name, nullptr});
        if (cls) ref.Set(E::SpawnActor(cls, {p.X + 175.f, p.Y + right, p.Z + 25.f}));
    };
    spawn(L"actorChipPile_leaves", pile, -120);
    spawn(L"prop_miner", miner, 0);
    spawn(L"p_kerfus_col_gamer", kerfus, 120);
}
void Subjects() {
    namespace M = ue_wrap::miner;
    namespace K = ue_wrap::kerfus;
    int piles = 0, rigs = 0;
    OI::ForEachInstanceIncludingDerived(OI::ClassByName(L"actorChipPile_C"),
        [](void* ctx, void* obj, int32_t) { if (obj == pile.Get()) ++*static_cast<int*>(ctx); }, &piles);
    ue_wrap::chip_pile::Look look{};
    const bool read = pile.Get() && ue_wrap::chip_pile::ReadLook(pile.Get(), look);
    void* rig = miner.Get();
    M::ForEachMiner([&](void* m) { if (m == rig) ++rigs; });
    M::State before{}, after{};
    bool ok = false;
    if (rig && M::ReadState(rig, before)) {
        if (before.slots <= before.gpus) M::CallUpgrade(rig, L"scrap_metal", ok);
        ok = false;
        M::CallUpgrade(rig, L"miner_gpu", ok);
        ok = ok && M::ReadState(rig, after) && after.gpus == before.gpus + 1;
    }
    void* robot = kerfus.Get();
    bool found = robot && K::IsKerfus(robot) && K::FindLive([](void* a, const void* b) { return a == b; }, robot) == robot;
    UE_LOGI("[B06] subjects pile=%d look=%d miner=%d gpu=%d->%d ok=%d Kerfus=%d unrelated=%d",
            piles, int(read), rigs, before.gpus, after.gpus, int(ok), int(found),
            int(M::IsMiner(robot) || K::IsKerfus(rig)));
    DS::Acquire("b06_drill");
    auto indices = std::make_index_sequence<20>{};
    const bool registered = SubscribeAll(indices) && SubscribeAll(indices);
    const bool ended = rig && E::DestroyActor(rig);
    UE_LOGI("[B06] element registered=%d destroyed=%d", int(registered), int(ended));
}
void Family() {
    void* base = OI::ClassByName(L"prop_roomba_C");
    void* child = OI::ClassByName(L"prop_roomba_mx_C");
    void* other = OI::ClassByName(L"mainPlayer_C");
    void* fn = base ? R::FindFunction(base, L"use") : nullptr;
    const bool dispatch = fn && child && other && !R::FindFunction(child, L"use") &&
        R::FindDispatchFunctionCached(child, L"use") == fn &&
        R::FindDispatchFunctionCached(other, L"use") != fn;
    struct Counts { void* base; void* child; int parents, children, invalid; std::unordered_set<void*> seen; };
    Counts counts{base, child, 0, 0, 0, {}};
    OI::ForEachInstanceIncludingDerived(base, [](void* ctx, void* obj, int32_t) {
        auto& c = *static_cast<Counts*>(ctx);
        void* cls = R::ClassOf(obj);
        if (!c.seen.insert(obj).second || !R::IsDescendantOfAny(cls, &c.base, 1)) ++c.invalid;
        if (cls == c.base) ++c.parents;
        if (cls == c.child) ++c.children;
    }, &counts);
    const auto exact = child ? OI::ForEachInstance(child, [](void*,void*,int32_t){}, nullptr) : 0;
    // Solo drill only. Keep all connected players' histories untouched.
    constexpr uint8_t slot = players::kMaxPeers - 1;
    HH::Clear(slot);
    HH::Note(slot, true, L"prop_roomba_mx_C", 100);
    auto held = [&](const wchar_t* cls){return HH::HeldWithin(slot, cls, 10, 100, HH::Match::IncludeDerived);};
    const bool hand = held(L"prop_roomba_C") && held(L"prop_roomba_mx_C") && !held(L"mainPlayer_C") &&
                      !HH::HeldWithin(slot, L"prop_roomba_C", 10, 100);
    HH::Clear(slot);
    UE_LOGI("[B06] family dispatch=%d hand=%d parent=%d child=%d exact=%zu invalid=%d",
            int(dispatch), int(hand), counts.parents, counts.children, exact, counts.invalid);
    auto mm = std::minmax_element(std::begin(created), std::end(created));
    UE_LOGI("[B06] listeners=12 min=%d max=%d", *mm.first, *mm.second);
}
uint32_t Refused() {
    int n = 0;
    auto* rows = puppet_identity::Counters(n);
    for (int i = 0; i < n; ++i)
        if (!std::strcmp(rows[i].row, "mapTransition")) return rows[i].refused;
    return 0;
}
bool Touch() {
    auto* remote = players::Registry::Get().Puppet(1);
    void* puppet = remote && remote->valid() ? remote->actor() : nullptr;
    if (!puppet || !players::Registry::Get().IsPuppetBody(puppet)) return false;
    // The save-transfer collection can reclaim the unreferenced map class between the
    // census and the guest's arrival. Reload only for this explicit gameplay probe.
    void* cls = Load(kLate[1]);
    void* cdo = cls ? R::FindClassDefaultObject(L"trigger_box_openMapTransition_C") : nullptr;
    void* fn = cdo ? R::FindFunction(R::ClassOf(cdo), kLate[1].fn) : nullptr;
    if (!fn) {
        UE_LOGW("[B06] transition fixture missing cls=%p cdo=%p puppet=%p", cls, cdo, puppet);
        return false;
    }
    ue_wrap::ParamFrame args(fn);
    const auto before = Refused();
    const bool ran = args.valid() && args.Set<void*>(L"OtherActor", puppet) && ue_wrap::Call(cdo, args);
    UE_LOGI("[B06] mapTransition called=%d puppetRefused=%u", int(ran), Refused() - before);
    return true;
}
} // namespace
void Tick(net::Session& s) {
    static const std::string mode = config::ReadEnv("VOTVCOOP_B06_DRILL");
    if (mode.empty() || !s.running() || !players::Registry::Get().Local()) return;
    if (mode == "wall" || mode == "late") return WallTick(s, mode == "late");
    static const auto start = net::NowMs();
    static int phase = 0;
    const auto ms = net::NowMs() - start;
    if (mode == "throw") {
        if (!phase && ms > 5000 && s.role() == net::Role::Host) {
            ++phase;
            if (!ue_wrap::kerfus::FindLive()) {
                void* cls = Load({L"", L"p_kerfus", nullptr});
                void* k = cls ? E::SpawnActor(cls, {-1730.f, 740.f, 6340.f}) : nullptr;
                const bool ok = k && ue_wrap::kerfus::WriteEnergy(k, 100.f);
                UE_LOGI("[B06] Kerfus fixture actor=%p energy=%d", k, int(ok));
            }
        }
        return;
    }
    if (mode != "solo" && mode != "pair") return;
    if (phase == 0 && ms > 7000) {
        ++phase;
        if (mode == "solo" && !s.connected()) {
            RegisterProbes();
            SpawnSubjects();
        }
        LoadLate();
    }
    if (phase == 1 && ms > 15000 && mode == "solo" && !s.connected()) {
        Family();
        Subjects();
        ++phase;
    }
    if (phase == 2 && mode == "solo" && ms > 18000) {
        ++phase;
        auto byClass = std::minmax_element(std::begin(minerEnds), std::end(minerEnds));
        auto byType = std::minmax_element(std::begin(propEnds), std::end(propEnds));
        UE_LOGI("[B06] element 20 class=%d..%d prop=%d..%d", *byClass.first, *byClass.second,
                *byType.first, *byType.second);
        DS::Release("b06_drill");
        UE_LOGI("[B06] solo done");
    }
    if (mode == "pair" && phase == 1 && s.role() == net::Role::Host &&
        s.IsSlotWorldReady(1) && prop_snapshot::IsBracketClosed(1)) {
        static const auto ready = net::NowMs();
        auto* remote = players::Registry::Get().Puppet(1);
        if (net::NowMs() - ready < 6000 || !remote || !remote->valid() ||
            !players::Registry::Get().IsPuppetBody(remote->actor())) return;
        const bool touch = Touch();
        UE_LOGI("[B06] tested transition=%d", int(touch));
        ++phase;
        event_cue_sync::Install(&s);
        event_cue_sync::Install(&s);
        const bool fired = event_fire_sync::HostFire(event_fire_sync::FireKind::RunEvent, L"starRain", L"None");
        UE_LOGI("[B06] host fired starRain=%d", int(fired));
    }
}
} // namespace coop::dev::b06_drill
