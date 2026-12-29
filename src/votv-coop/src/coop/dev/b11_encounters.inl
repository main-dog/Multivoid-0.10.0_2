// Opt-in encounters in a disposable LAN world. Included inside b11_drill's anonymous namespace.
namespace E = ue_wrap::engine;
namespace V = ue_wrap::vitals;
namespace EL = coop::element;
namespace DC = coop::dev::drill_chat;
namespace CC = ue_wrap::component_calls;
using ue_wrap::FVector;
struct Run {
    uint64_t start=0, since=0, log=0, next=0;
    unsigned phase=0, seen=0, hits=0, id=0, index=0;
    ue_wrap::CachedObjRef npc;
    float hp=-1;
    bool shot=false, close=false;
    void Step(unsigned p){ phase=p; since=net::NowMs(); }
};
Run x;
bool roundDone=false, suiteOk=true;
void End(bool ok,const char* why) {
    UE_LOGI("[B11X] %s %s %s", Mode().c_str(), ok?"PASS":"FAIL",why);
    if(Suite()) {
        if(!roundDone)x.next=0;
        roundDone=true;
        suiteOk=suiteOk && ok;
    }else g_done=true;
}
void* Obj(void* a,const wchar_t* name) {
    if (!a) return nullptr;
    int off=R::FindPropertyOffset(R::ClassOf(a),name);
    void* o=off>=0?*reinterpret_cast<void**>(static_cast<uint8_t*>(a)+off):nullptr;
    return o && R::IsLive(o)?o:nullptr;
}
bool Flag(void* a,const wchar_t* name,bool fallback=false) {
    int off=-1; uint8_t mask=0;
    if(!a || !R::FindBoolProperty(R::ClassOf(a),name,off,mask) || off<0) return fallback;
    return (static_cast<uint8_t*>(a)[off]&mask)!=0;
}
float Dist(FVector a,FVector b){
    float dx=a.X-b.X,dy=a.Y-b.Y,dz=a.Z-b.Z;
    return std::sqrt(dx*dx+dy*dy+dz*dz);
}
bool Rendered(void* mesh) {
    if(!mesh) return false;
    ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(mesh),L"WasRecentlyRendered"));
    return f.valid() && f.Set<float>(L"Tolerance",0.2f) && ue_wrap::Call(mesh,f) && f.Get<bool>(L"ReturnValue");
}
bool Look(void* me,void* a,bool log) {
    void* mesh=Obj(a,L"Mesh");
    if(auto* sk=Obj(a,L"SkeletalMesh"))mesh=sk;
    if(R::ClassNameOf(a)==L"walkingTree_C")mesh=Obj(a,L"StaticMesh");
    if(auto* fx=Obj(a,L"eff_wisp"))mesh=fx;
    FVector at{};
    if(!E::TryGetActorLocation(a,at)) return false;
    FVector cam=E::GetCameraLocation();
    at.Z+=35.f;
    E::SetControlRotation(E::GetController(me),coop::director::LookAt(cam,at));
    const bool hidden=Flag(a,L"bHidden") || Flag(mesh,L"bHiddenInGame") || !Flag(mesh,L"bVisible",true);
    bool recent=Rendered(mesh);
    if(log) UE_LOGI("[B11X] view cls=%ls mesh=%p anim=%p hidden=%d recent=%d onlyOwner=%d ownerNoSee=%d ownerLocal=%d dist=%.0f",
        R::ClassNameOf(a).c_str(),mesh,Obj(mesh,L"AnimScriptInstance"),hidden,recent,Flag(mesh,L"bOnlyOwnerSee"),
        Flag(mesh,L"bOwnerNoSee"),Obj(a,L"Owner")==me,Dist(at,cam));
    return mesh && !hidden && recent;
}
void Noon(){
    int h=0,m=0,d=1;float sun=0;
    if(set_clock::ReadCurrent(h,m,d,sun)) set_clock::SetClock(d,12,0);
}
void* Puppet(){
    auto* p=players::Registry::Get().Puppet(1);
    return p && p->valid()?p->GetActor():nullptr;
}
void* FindMirror(const wchar_t* cls) {
    std::vector<EL::Npc*> actors;
    EL::NpcMirrors().Snapshot(actors);
    for(auto* n:actors) if(void* a=n?n->LiveActor():nullptr; a && R::ClassNameOf(a)==cls) {
        x.id=n->GetId();
        return a;
    }
    return nullptr;
}
void Krampus(bool host,void* me,uint64_t dt,bool log) {
    if(!x.phase){
        if(host) {
            int h=0,m=0,d=1;float sun=0;
            if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,23,30);
        }
        V::Write(V::Field::Health,100.f);
        x.hp=100;
        x.hits=host?player_damage::DeliveredCount():player_hit::AppliedCount();
        x.Step(1);
        if(!host) DC::Say("b11 viewer ready");
        return;
    }
    if(x.phase==1){
        if(host) {
            if(dt<(x.shot?2500:6000) || !DC::SeenHas("b11 viewer ready")) return;
            FVector pt{};
            if(!Puppet() || !E::TryGetActorLocation(Puppet(),pt)) return;
            if(!x.shot) {
                x.shot=true;
                pt.Y-=1700.f;
                UE_LOGI("[B11X] separate host=%d",E::TeleportTo(me,pt,{0,-90,0}));
                x.Step(1);
                return;
            }
            pt.Y-=470.f;
            pt.Z+=30.f;
            void* a=spawn_npc::SpawnAt(L"npc_krampus_C",pt);
            if(!a)return End(false,"spawn");
            x.id=EL::Registry::Get().EidForActor(a);
            x.npc.Set(a);
            UE_LOGI("[B11X] krampus spawn eid=%u target=%u",x.id,hunt_target::TargetOf(a));
            if(Mode()=="stab"){
                pt.Y+=365.f;
                E::TeleportTo(a,pt,{0,90,0});
                CC::CallParamlessNamed(a,L"playeroverlap");
            }
        } else {
            void* a=FindMirror(L"npc_krampus_C");
            if(!a)return;
            x.npc.Set(a);
            UE_LOGI("[B11X] krampus mirror eid=%u",x.id);
        }
        x.Step(2);
    }
    auto* a=x.npc.Get();
    if(!a) return End(false,"lost actor");
    float hp=0;
    if(!V::Read(V::Field::Health,&hp))return End(false,"health read");
    FVector pt{},at{};
    auto* target=host?Puppet():me;
    if(!target || !E::TryGetActorLocation(target,pt) || !E::TryGetActorLocation(a,at))return;
    auto now=net::NowMs();
    dt=now-x.since;
    float d=Dist(pt,at);
    if(log || hp!=x.hp)UE_LOGI("[B11X] krampus host=%d eid=%u target=%u d=%.0f hp=%.2f sent=%u applied=%u stabTarget=%d",
        host,x.id,host?hunt_target::TargetOf(a):255,d,hp,player_damage::DeliveredCount(),player_hit::AppliedCount(),Obj(a,L"stabplayer")==target);
    if(host) {
        Look(me,a,log);
        if(!x.close && dt>500 && !x.seen){
            ++x.seen;
            harness::screenshot::Capture(L"b11-krampus-host");
        }
        if(hp<x.hp)return End(false,"bystander hurt");
        if(DC::SeenHas("b11 hit confirmed"))return End(hunt_target::TargetOf(a)==1 && player_damage::DeliveredCount()==x.hits+1,"hit");
        if(DC::SeenHas("b11 no hit"))return End(false,"client");
        if(dt>5500 && !x.close){
            x.close=true;
            pt.Y-=110.f;
            pt.Z+=10.f;
            const bool moved=E::TeleportTo(a,pt,{0.f,90.f,0.f});
            UE_LOGI("[B11X] approach moved=%d overlap=%d",moved,CC::CallParamlessNamed(a,L"playeroverlap"));
        }
        if(dt>35000)return End(false,"no confirmation");
    } else {
        const bool visible=Look(me,a,log || hp!=x.hp);
        if(visible) ++x.seen;
        if(dt>200 && !x.shot){
            x.shot=true;
            harness::screenshot::Capture(L"b11-krampus-view");
        }
        if(d<220.f && !x.close){
            x.close=true;
            harness::screenshot::Capture(L"b11-krampus-near");
        }
        if(hp<x.hp){
            harness::screenshot::Capture(L"b11-krampus-hit");
            const bool ok=visible && x.seen && hp<x.hp && player_hit::AppliedCount()==x.hits+1 && std::abs(hp-75.f)<0.1f;
            DC::Say(ok?"b11 hit confirmed":"b11 no hit");
            return End(ok,"incoming");
        }
        if(dt>29000){
            DC::Say("b11 no hit");
            return End(false,"no incoming damage");
        }
    }
}
#include "b11_brood.inl"
#include "b11_survey.inl"
#include "b11_ambient.inl"
#include "b11_hands.inl"
#include "b11_gaze.inl"
#include "b11_gamer.inl"
#include "b11_quest.inl"
#include "b11_join.inl"
void Encounters(net::Session& s) {
    const bool host=s.role()==net::Role::Host;
    if(host ? (!s.IsSlotWorldReady(1) || !prop_snapshot::IsBracketClosed(1)) :
        (!net_pump::HasAnnouncedWorldReady() || join_progress::CurrentPhase()!=join_progress::Phase::Idle))return;
    void* me=players::Registry::Get().Local();
    if(!me)return;
    const auto now=net::NowMs();
    if(roundDone) {
        if(!x.next || x.next<now){
            DC::Say(std::string(host?"b11 end H":"b11 end G")+Mode());
            x.next=now+3000;
        }
        if(!DC::SeenHas(std::string(host?"b11 end G":"b11 end H")+Mode()))return;
        roundDone=false;
        if(++suiteIndex==RoundCount()) {
            UE_LOGI("[B11X] %s %s end",Setting().c_str(),suiteOk?"PASS":"FAIL");
            g_done=true;
        }
        x=Run{};
        return;
    }
    if(!x.start)x.start=x.since=now;
    if(now-x.start>(Mode()=="gamer"?410000:225000))return End(false,"timeout");
    bool log=now-x.log>=1000;
    if(log)x.log=now;
    if(Mode()=="quest")Quest(host,me,now-x.since,log);
    else if(Mode()=="gamer")Gamer(host,me,now-x.since,log);
    else if(Mode()=="gaze")Gaze(host,me,now-x.since,log);
    else if(Mode()=="hands")Hands(host,me,now-x.since,log);
    else if(Mode()=="ambient")Ambient(host,me,now-x.since,log);
    else if(Mode()=="survey" || Mode()=="night" || Mode()=="day")Survey(host,me,now-x.since,log);
    else if(Mode()=="brood")Brood(host,me,now-x.since,log);
    else if(Mode()=="krampus" || Mode()=="stab")Krampus(host,me,now-x.since,log);
}
