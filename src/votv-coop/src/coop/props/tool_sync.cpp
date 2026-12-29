#include "coop/props/tool_sync.h"
#include "coop/net/session.h"
#include "coop/net/net_clock.h"
#include "coop/element/registry.h"
#include "coop/player/hand_item.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_drive_host.h"
#include "coop/props/prop_syncer.h"
#include "coop/props/prop_hold_claim.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/field_io.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include <cstring>
#include <vector>

namespace coop::tool_sync {
namespace {
namespace R = ue_wrap::reflection;
namespace S = ue_wrap::script_gate;
namespace E = ue_wrap::engine;
namespace P = ue_wrap::prop;
UE_FACT_FN(kGravity, "tool_sync", L"comp_gravitygun_C", L"ReceiveTick", Declared);
UE_FACT_FN(kPower, "tool_sync", L"prop_roomba_C", L"use", Declared);
UE_FACT_FN(kRobot, "tool_sync", L"prop_roomba_C", L"ReceiveTick", Declared);
UE_FACT_FN(kOverlap, "tool_sync", L"prop_roomba_C", L"BndEvt__prop_roomba_overlap_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature", Declared);
UE_FACT_FN(kGarbage, "tool_sync", L"prop_garbageGun_C", L"playerHandUse_LMB", Declared);
UE_FACT_FN(kVacuum, "tool_sync", L"trashBitsPile_C", L"vacuumed", Declared);
UE_FACT_FN(kSuck, "tool_sync", L"prop_vacuum2_C", L"suck", Declared);
UE_FACT_FN(kGather, "tool_sync", L"prop_vacuum2_C", L"gather", Declared);
UE_FACT_FN(kBeam, "tool_sync", L"prop_physgun_C", L"ReceiveTick", Declared);
UE_FACT_FN(kSoft, "tool_sync", L"prop_physgun_soft_C", L"ReceiveTick", Declared);

enum { Gravity=0x42375400, Robot, Overlap, Garbage, Vacuum, Suck, Gather, Beam, Soft, Power };
bool applyingPower=false;
net::Session* session=nullptr;
uint16_t seq=0;
struct Pace { uint64_t last=0; uint16_t seq=0; uint32_t generation=0; };
Pace seen[net::kMaxPeers]{};
struct Drive { ue_wrap::CachedObjRef target; uint64_t lastMs=0; };
std::vector<Drive> drives;
void* Field(void* a,const wchar_t* name) {
    const auto off=R::FindPropertyOffset(R::ClassOf(a),name);
    void* result=nullptr;
    if (off>=0) std::memcpy(&result,static_cast<uint8_t*>(a)+off,sizeof(result));
    return result && R::IsLive(result)?result:nullptr;
}
bool Flag(void* a,const wchar_t* name) {
    int32_t off=-1; uint8_t mask=0;
    return R::FindBoolProperty(R::ClassOf(a),name,off,mask) && off>=0 && (static_cast<uint8_t*>(a)[off]&mask);
}
void DriveTarget(void* target,net::PropSyncReason reason) {
    if (!target || !R::IsLive(target) || !P::IsDescendantOfProp(target)) return;
    if (session->role()==net::Role::Client) {
        prop_syncer::Claim(target,reason);
        return;
    }
    for (auto& d:drives) if (d.target.Get()==target) {
        d.lastMs=net::NowMs();
        return;
    }
    if (prop_hold_claim::IsNailed(target)) return;
    prop_drive_host::Claim(target,"tool");
    auto& d=drives.emplace_back();
    d.target.Set(target); d.lastMs=net::NowMs();
}
bool Mirror(void* a) {
    if (hand_item::IsLocalHandViewActor(a)) return false;
    return hand_item::IsHandAxisActor(a);
}
// Two overlap arrays exist in suck. The first is for dust dispensers,
// the second holds the actual physics targets of the game's force loop.
// Read the latter only at the post hook, while the VM frame is alive.
void AfterSuck(const S::Call& c) {
    if (!session || !session->connected() || !c.locals || !c.object ||
        !hand_item::IsLocalHandViewActor(c.object)) return;
    static ue_wrap::CachedObjRef fn;
    static int off=-1;
    if (fn.Get()!=c.function) {
        fn.Set(c.function);
        off=-1;
        for (auto& f:R::EnumerateStructFields(c.function))
            if (f.name==L"CallFunc_SphereOverlapActors_OutActors_1" &&
                f.size==sizeof(ue_wrap::field_io::TArrayView)) off=f.offset;
    }
    if (off<0) return;
    ue_wrap::field_io::TArrayView out{};
    std::memcpy(&out,c.locals+off,sizeof(out));
    if (!out.data || out.num<=0 || out.num>out.max || out.num>4096) return;
    for (int i=0;i<out.num;++i) {
        void* prop=nullptr;
        std::memcpy(&prop,out.data+i*sizeof(void*),sizeof(prop));
        if (prop && prop!=c.object && R::IsLive(prop) && P::IsDescendantOfProp(prop)
            && E::IsActorRootSimulatingPhysics(prop) && !hand_item::IsHandAxisActor(prop))
            DriveTarget(prop,net::PropSyncReason::Vacuum);
    }
}
S::Verdict Pre(const S::Call& c) {
    using V=S::Verdict;
    if (!session || !session->connected() || !c.object) return V::Run;
    const bool client=session->role()==net::Role::Client;
    auto& reg=players::Registry::Get();
    void* a=c.object;
    switch (c.tag) {
    case Gravity: {
        auto* owner=R::OuterOf(a);
        if (reg.IsPuppetBody(owner)) {
            static bool reported=false;
            if (!reported) { UE_LOGI("[TOOLS] puppet gravity tick suppressed"); reported=true; }
            return V::Cancel;
        }
        if (owner==reg.Local()) DriveTarget(Field(a,L"obj"),net::PropSyncReason::GravityGun);
        return V::Run;
    }
    case Power: {
        if (applyingPower) return V::Run;
        net::ToolUseIntentPayload p{};
        p.action=net::ToolUse::RobotPower;
        p.target=element::Registry::Get().EidForActor(a);
        if (!element::Registry::IsAllowedHostAllocatedEid(p.target)) return V::Run;
        p.variant=Flag(a,L"Active")?1:0;
        p.seq=++seq;
        if (!client) {
            session->SendReliable(net::ReliableKind::ToolUseIntent,&p,sizeof(p));
            return V::Run;
        }
        // actionOptionIndex already flipped Active. Wait for the host's
        // authoritative echo before enabling sound or motion.
        int32_t off=-1; uint8_t mask=0;
        if (R::FindBoolProperty(R::ClassOf(a),L"Active",off,mask) && off>=0)
            static_cast<uint8_t*>(a)[off]^=mask;
        session->SendReliableToSlot(0,net::ReliableKind::ToolUseIntent,&p,sizeof(p));
        return V::Cancel;
    }
    case Robot:
    case Overlap:
        if (client) {
            static bool reported=false;
            if (!reported) { UE_LOGI("[TOOLS] client robot simulation suppressed"); reported=true; }
            return V::Cancel;
        }
        if (c.tag==Robot && Flag(a,L"Active")) DriveTarget(a,net::PropSyncReason::Vacuum);
        return V::Run;
    case Suck:
    case Gather:
        return Mirror(a) || reg.IsPuppetBody(Field(a,L"Player")) ? V::Cancel : V::Run;
    case Beam:
    case Soft:
        if (Mirror(a)) return V::Cancel;
        if (Flag(a,L"hold") && hand_item::IsLocalHandViewActor(a)) {
            auto* component=Field(a,L"Component");
            DriveTarget(component?R::OuterOf(component):Field(a,L"attachActor"),net::PropSyncReason::Physgun);
        }
        return V::Run;
    }
    net::ToolUseIntentPayload p{};
    if (c.tag==Garbage) {
        if (Mirror(a) && !c.fromOurCode) return V::Cancel;
        if (!client) return V::Run;
        if (!hand_item::IsLocalHandViewActor(a)) return V::Cancel;
        p.action=net::ToolUse::GarbageGun;
        const auto off=R::FindPropertyOffset(R::ClassOf(a),L"Type");
        if (off<0) return V::Cancel;
        p.variant=static_cast<uint8_t*>(a)[off];
    } else {
        if (!client) return V::Run;
        p.action=net::ToolUse::VacuumPile;
        p.target=element::Registry::Get().EidForActor(a);
        if (!element::Registry::IsAllowedHostAllocatedEid(p.target)) return V::Cancel;
    }
    p.seq=++seq;
    const bool sent=session->SendReliableToSlot(0,net::ReliableKind::ToolUseIntent,&p,sizeof(p));
    UE_LOGI("[TOOLS] ask=%u variant=%u eid=%u seq=%u sent=%d",unsigned(p.action),p.variant,p.target,p.seq,sent);
    return V::Cancel;
}
} // namespace

void Tick(net::Session& s) {
    session=&s;
    static bool installed=false;
    if (!installed) installed=S::WatchName(kPower,Power,Pre,nullptr) && S::WatchName(kGravity,Gravity,Pre,nullptr) && S::WatchName(kRobot,Robot,Pre,nullptr)
        && S::WatchName(kOverlap,Overlap,Pre,nullptr) && S::WatchName(kGarbage,Garbage,Pre,nullptr)
        && S::WatchName(kVacuum,Vacuum,Pre,nullptr) && S::WatchName(kSuck,Suck,Pre,AfterSuck)
        && S::WatchName(kGather,Gather,Pre,nullptr) && S::WatchName(kBeam,Beam,Pre,nullptr)
        && S::WatchName(kSoft,Soft,Pre,nullptr);
    const uint64_t now=net::NowMs();
    for (auto it=drives.begin();it!=drives.end();) {
        if (now-it->lastMs<350) { ++it; continue; }
        if (auto* a=it->target.Get()) prop_drive_host::Release(a);
        it=drives.erase(it);
    }
}

void OnIntent(net::Session& s,uint8_t slot,const net::ToolUseIntentPayload& p) {
    const bool host=s.role()==net::Role::Host;
    if (slot>=net::kMaxPeers || (host ? (!slot || !s.IsSlotWorldReady(slot)) : slot!=0)) return;
    if (p.action==net::ToolUse::RobotPower) {
        auto* bot=element::LivePropActor(p.target);
        if (!bot || p.variant>1) return;
        auto cls=R::ClassNameOf(bot);
        if (cls!=L"prop_roomba_C" && cls!=L"prop_roomba_mx_C") return;
        if (host) {
            auto* rp=players::Registry::Get().Puppet(slot);
            ue_wrap::FVector v{},pos{};
            if (!rp || !rp->actor() || !E::TryGetActorLocation(rp->actor(),pos) || !E::TryGetActorLocation(bot,v)) return;
            const float x=v.X-pos.X,y=v.Y-pos.Y,z=v.Z-pos.Z;
            if (!(x*x+y*y+z*z<=600.f*600.f)) return;
        }
        if (Flag(bot,L"Active")==bool(p.variant)) return;
        int32_t off=-1; uint8_t mask=0;
        if (!R::FindBoolProperty(R::ClassOf(bot),L"Active",off,mask) || off<0) return;
        auto& flags=static_cast<uint8_t*>(bot)[off];
        flags^=mask;
        ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(bot),L"use"));
        applyingPower=true;
        const bool ran=f.valid() && ue_wrap::Call(bot,f);
        applyingPower=false;
        if (!ran) { flags^=mask; return; }
        if (host) s.SendReliable(net::ReliableKind::ToolUseIntent,&p,sizeof(p));
        UE_LOGI("[TOOLS] robot eid=%u active=%u",p.target,p.variant);
        return;
    }
    if (!host) return;
    auto& row=seen[slot];
    auto now=net::NowMs();
    const auto generation=s.peerGenerationForSlot(slot);
    if (row.generation==generation && row.last && (now-row.last<100 || int16_t(p.seq-row.seq)<=0)) return;
    auto* rp=players::Registry::Get().Puppet(slot);
    auto* player=rp?rp->actor():nullptr;
    auto* hand=hand_item::MirrorActorForSlot(slot);
    if (!player || !hand || !R::IsLive(hand)) {
        UE_LOGI("[TOOLS] no hand mirror slot=%u",slot);
        return;
    }
    auto cls=R::ClassNameOf(hand);
    bool ok=false;
    if (p.action==net::ToolUse::GarbageGun && cls==L"prop_garbageGun_C" && !p.target && p.variant<9) {
        int off=R::FindPropertyOffset(R::ClassOf(hand),L"Type");
        if (off<0) return;
        int32_t type=p.variant;
        std::memcpy(static_cast<uint8_t*>(hand)+off,&type,sizeof(type));
        ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(hand),L"playerHandUse_LMB"));
        row={now,p.seq,generation};
        ok=f.valid() && f.Set(L"Player",player) && ue_wrap::Call(hand,f);
    } else if (p.action==net::ToolUse::VacuumPile && cls==L"prop_vacuum2_C") {
        auto* a=element::LivePropActor(p.target);
        ue_wrap::FVector pos{},v{};
        if (!a || !P::IsTrashBitsPile(a) || !E::TryGetActorLocation(player,pos) || !E::TryGetActorLocation(a,v)) return;
        const float x=v.X-pos.X,y=v.Y-pos.Y,z=v.Z-pos.Z;
        if (!(x*x+y*y+z*z<=600.f*600.f)) return;
        ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(a),L"vacuumed"));
        row={now,p.seq,generation};
        ok=f.valid() && f.Set(L"Location",pos) && ue_wrap::Call(a,f);
    }
    UE_LOGI("[TOOLS] host slot=%u hand=%ls action=%u seq=%u ran=%d",slot,cls.c_str(),unsigned(p.action),p.seq,ok);
}
void OnDisconnect() {
    session=nullptr;
    drives.clear();
    for (auto& p:seen) p={};
}
} // namespace coop::tool_sync
