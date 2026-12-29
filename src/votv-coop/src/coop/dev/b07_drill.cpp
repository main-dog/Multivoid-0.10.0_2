// Opt-in game-thread tests on the disposable Control save.
#include "coop/dev/b07_drill.h"
#include "coop/dev/drill_chat.h"
#include "coop/config/config.h"
#include "coop/element/registry.h"
#include "coop/interactables/interactable_sync.h"
#include "coop/net/net_clock.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/props/prop_fresh_spawn.h"
#include "coop/props/prop_hold_claim.h"
#include "coop/props/prop_key_index.h"
#include "coop/props/prop_snapshot.h"
#include "coop/props/remote_prop.h"
#include "coop/props/wire_class.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/session/teleport_client.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/swinger.h"
#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/world_identity.h"
#include "coop/text/utf8_codec.h"
#include "ue_wrap/core/object_family.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/actors/inventory.h"
#include <cmath>
#include "ue_wrap/engine/hit_result.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_component.h"
namespace coop::pack_trash_intent { bool DebugPack(void*, uint32_t); }
#include "coop/props/prop_drive_host.h"
#include <cstdlib>
#include <sstream>
#include <algorithm>
#include <map>
#include <set>

namespace coop::dev::b07_drill {
namespace {
namespace R = ue_wrap::reflection;
namespace E = ue_wrap::engine;
namespace P = ue_wrap::prop;
namespace O = ue_wrap::object_index;
namespace W = ue_wrap::world_identity;
using Ref = ue_wrap::CachedObjRef;
using V = ue_wrap::FVector;
using Reg = coop::element::Registry;
void* Local() { return players::Registry::Get().Local(); }
std::vector<void*> All(const wchar_t* cls) {
    std::vector<void*> out;
    if (void* type = O::ClassByName(cls))
        O::ForEachInstance(type, [](void* ctx, void* obj, int32_t) {
            if (R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__") &&
                W::WorldOf(obj) == W::CurrentWorld())
                static_cast<std::vector<void*>*>(ctx)->push_back(obj);
        }, &out);
    return out;
}
void* Load(const wchar_t* name) {
    std::wstring path = std::wstring(L"/Game/objects/") + name + L"." + name + L"_C";
    return ue_wrap::asset_load::LoadObjectByPath(path.c_str());
}
void Survey() {
    for (auto* leaf : {L"prop_roomba",L"prop_roomba_mx",L"prop_vacuum",L"prop_physgun",L"prop_garbageGun",
                       L"prop_rake",L"prop_shovel",L"actorChipPile_leaves",L"actorChipPile_erie",
                       L"actorChipPile_wetConcrete",L"nail",L"nail_ax",L"prop_garbageClump",L"prop_garbageBag"})
        UE_LOGI("[B07] load %ls %p", leaf, Load(leaf));
    std::map<void*,std::wstring> info;
    for (int i = 0, n = R::NumObjects(); i < n; ++i) {
        void* obj = R::ObjectAt(i);
        if (!obj || !R::IsLive(obj) || R::ClassNameOf(obj) != L"BlueprintGeneratedClass") continue;
        auto name = R::ToString(R::NameOf(obj));
        auto lower = name;
        std::transform(lower.begin(),lower.end(),lower.begin(),::towlower);
        for (auto* term : {L"vacuum",L"physgun",L"gravitygun",L"garbage",L"roomba",L"actorchippile",L"nail",L"trashbits",L"prop_rake",L"prop_shovel",L"fence"}) {
            if (lower.find(term) == std::wstring::npos) continue;
            for (const auto& f : R::EnumerateStructFields(obj))
                info[obj] += f.name + L"(" + std::to_wstring(f.size) + L") ";
            UE_LOGI("[B07] class %ls parent=%ls fields=%ls",name.c_str(),R::ToString(R::NameOf(R::SuperStructOf(obj))).c_str(),info[obj].c_str());
            info[obj].clear();
            break;
        }
    }
    for (int i = 0, n = R::NumObjects(); i < n; ++i) {
        void* o = R::ObjectAt(i);
        if (!o || !R::IsLive(o)) continue;
        auto it = info.find(R::OuterOf(o));
        if (it != info.end() && R::ClassNameOf(o) == L"Function") it->second += R::ToString(R::NameOf(o)) + L" ";
    }
    for (auto& [cls, f] : info) UE_LOGI("[B07] funcs %ls %ls", R::ToString(R::NameOf(cls)).c_str(), f.c_str());
}
void Census() {
    for (auto cls : {L"trashBitsPile_C", L"actorChipPile_C", L"prop_garbageClump_C", L"prop_C", L"prop_swinger_C"}) {
        int bound=0, keyed=0, stable=0;
        const auto all = All(cls);
        for (void* a : all) {
            auto id = Reg::Get().EidForActor(a);
            if (id && id != element::kInvalidId) ++bound;
            auto key = P::GetInteractableKeyString(a);
            if (key.empty() || key == L"None") continue;
            ++keyed;
            if (prop_key_index::Find(key) == a) ++stable;
        }
        UE_LOGI("[B07] census %ls live=%zu bound=%d keys=%d exact=%d",cls,all.size(),bound,keyed,stable);
    }
}
bool Fresh() {
    net::PropSpawnPayload p{};
    const std::wstring cls = L"trashBitsPile_C", key = L"b07_test_dispenser";
    wire_class::FillFromClass(p.className,cls,O::ClassByName(cls.c_str()));
    for (auto c : key) p.key.data[p.key.len++] = char(c);
    p.locX=-1770; p.locY=660; p.locZ=6280;
    p.scaleX=p.scaleY=p.scaleZ=1;
    void* a = prop_fresh_spawn::Materialize(p,0,cls,key,L"",true);
    const bool ok = a && P::GetInteractableKeyString(a) == key;
    UE_LOGI("[B07] dispenser fresh=%d key=%ls",ok,a ? P::GetInteractableKeyString(a).c_str() : L"-");
    if (a) {
        prop_key_index::Find(key);
        remote_prop::ConsumeLocalActor(a);
        auto* next=prop_fresh_spawn::Materialize(p,0,cls,key,L"",true);
        if (next) {
            net::PropDestroyPayload stale{};
            stale.key=p.key;
            const bool indexed=prop_key_index::Find(key)==next;
            remote_prop::DestroyJudged(stale,0);
            UE_LOGI("[B07] reused indexed=%d ambiguous=%d survived=%d",indexed,
                    prop_key_index::ReusedKey(key),R::IsLive(next) && prop_key_index::Find(key)==next);
            if (R::IsLive(next)) remote_prop::ConsumeLocalActor(next);
        }
    }
    return ok;
}
void CheckOldId() {
    for (void* a : All(L"prop_C")) {
        const auto key = P::GetInteractableKeyString(a);
        const auto eid = Reg::Get().EidForActor(a);
        if (key.empty() || key == L"None" || key.size()>31 || !Reg::IsAllowedHostAllocatedEid(eid) ||
            prop_key_index::Find(key) != a) continue;
        net::PropDestroyPayload p{};
        p.elementId = element::kHostRangeSize - 1;
        if (element::LivePropActor(p.elementId)) return;
        for (auto c : key) p.key.data[p.key.len++] = char(c);
        remote_prop::DestroyJudged(p,0);
        UE_LOGI("[B07] stale key=%ls old=%u actual=%u survived=%d",key.c_str(),p.elementId,eid,
                R::IsLive(a) && prop_key_index::Find(key)==a && element::LivePropActor(eid)==a);
        return;
    }
}
std::set<std::wstring> Keys();
void Probe(net::Session& s, bool host, uint64_t age) {
    static int phase=0, a=0, b=0;
    static Ref target;
    if (phase==0 && age>4000) {
        Census();
        if (host) Survey();
        if (!host) {
            CheckOldId();
            Fresh();
            for (void* o : All(L"trashBitsPile_C")) {
                if (!P::ReadTrashPileAmounts(o,a,b) || a<0 || a>9900) continue;
                target.Set(o);
                P::WriteTrashPileAmounts(o,a+1,b);
                UE_LOGI("[B07] simulate missed update key=%ls before=%d/%d local=%d/%d",P::GetInteractableKeyString(o).c_str(),a,b,a+1,b);
                break;
            }
        }
        phase=1;
    }
    if (phase==1 && age>22000) {
        phase=2;
        int x=-1,y=-1;
        if (auto* o=target.Get()) {
            P::ReadTrashPileAmounts(o,x,y);
            uint64_t h=1469598103934665603ull;
            for (auto c:P::GetInteractableKeyString(o)) { h^=uint64_t(c); h*=1099511628211ull; }
            net::PileResyncRequestPayload p{};
            p.bucket=h%16; p.request=1;
            const bool sent=s.SendReliable(net::ReliableKind::PileResyncRequest,&p,sizeof(p));
            UE_LOGI("[B07] repeated request sent=%d bucket=%u restoredBefore=%d keys=%zu",sent,p.bucket,x==a && y==b,Keys().size());
        }
    }
    if (phase==2 && age>30000) {
        UE_LOGI("[B07] after repeat keys=%zu",Keys().size());
        Census();
        int x=-1,y=-1;
        if (target.Get()) P::ReadTrashPileAmounts(target.Get(),x,y);
        UE_LOGI("[B07] %s DONE restored=%d A=%d B=%d",host?"host":"client",host || (x==a && y==b),x,y);
        phase=3;
    }
}

// Force the grab edge on each pawn in the same round trip. The regular
// local_streams sender, remote drive and refusal paths decide ownership.
void Holds(bool host, uint64_t age) {
    static Ref pick[4],nail;
    static std::wstring keys[4];
    static int phase=0, i=0;
    static uint64_t since=0;
    if (age<3000 || phase==99) return;
    const std::string tag = "b7h"+std::to_string(i);
    if (!phase) {
        if (host) {
            ue_wrap::swinger::EnsureResolved();
            O::ForEachInstanceIncludingDerived(O::ClassByName(L"prop_swinger_C"), [](void*,void* d,int32_t){
                bool lock=false;
                if (!R::IsLive(d) || W::WorldOf(d)!=W::CurrentWorld() || !P::GetStaticMesh(d) ||
                    !ue_wrap::swinger::TryReadLockable(d,lock) || !prop_hold_claim::IsArbitrated(d)) return;
                int j=lock?2:1;
                auto k=interactable_sync::ContainerKey(d);
                if (pick[j].Get() || interactable_sync::ContainerActor(k)!=d) return;
                pick[j].Set(d);
                keys[j]=k;
            },nullptr);
            auto rows = All(L"prop_ironOre_C");
            for (void* o : rows) {
                if (!prop_hold_claim::IsArbitrated(o) || !P::GetStaticMesh(o)) continue;
                auto k=P::GetInteractableKeyString(o);
                if (prop_key_index::Find(k)!=o) continue;
                keys[0]=k;
                pick[0].Set(o);
                break;
            }
            if (!pick[0].Get()) {
                for (void* o : All(L"prop_C")) {
                    if (!prop_hold_claim::IsArbitrated(o) || !P::GetStaticMesh(o) || P::IsStatic(o) || P::IsFrozen(o)) continue;
                    auto k=P::GetInteractableKeyString(o);
                    if (prop_key_index::Find(k)!=o) continue;
                    keys[0]=k;
                    pick[0].Set(o);
                    break;
                }
            }
        }
        if (host) {
            pick[3].Set(pick[0].Get());
            keys[3]=keys[0];
        }
        phase=1;
    }
    auto next = [&](int stage) { phase=stage; since=age; };
    if (phase==1) {
        if (host) {
            drill_chat::Say(tag+" key "+text::ToUtf8(keys[i]));
            UE_LOGI("[B07-H] pick %d %ls key=%ls",i,pick[i].Get()?R::ClassNameOf(pick[i].Get()).c_str():L"-",keys[i].c_str());
            next(2);
        } else {
            std::string key;
            if (!drill_chat::SeenRestOf(tag+" key ",&key) || !text::FromUtf8Strict(key.data(),key.size(),&keys[i])) return;
            pick[i].Set(i==1 || i==2 ?interactable_sync::ContainerActor(keys[i]):prop_key_index::Find(keys[i]));
            UE_LOGI("[B07-H] guest pick %d %ls key=%ls",i,pick[i].Get()?R::ClassNameOf(pick[i].Get()).c_str():L"-",keys[i].c_str());
            drill_chat::Say(tag+" ready");
            next(2);
        }
    }
    void* o=pick[i].Get();
    if (!o) return;
    V at{};
    if (!E::TryGetActorLocation(o,at)) return;
    if (phase==2 && host && drill_chat::SeenHas(tag+" ready")) {
        if (i==3) {
            // Model a live nail by writing the saved endpoint and state on an
            // actual nail instance. The other peer has no nail.
            void* cls=Load(L"nail");
            void* a=cls?E::SpawnActor(cls,{at.X,at.Y,at.Z+100}):nullptr;
            nail.Set(a);
            const int off=cls?R::FindPropertyOffset(cls,L"actor_A"):-1;
            if (a && off>=0) {
                *reinterpret_cast<void**>(static_cast<uint8_t*>(a)+off)=o;
                for (auto name : {L"nailed",L"broken"}) {
                    int32_t k=-1; uint8_t mask=0;
                    if (R::FindBoolProperty(cls,name,k,mask) && k>=0) {
                        auto& byte=static_cast<uint8_t*>(a)[k];
                        if (*name==L'n') byte|=mask; else byte&=~mask;
                    }
                }
            }
            UE_LOGI("[B07-H] nail endpoint pinned=%d",prop_hold_claim::IsNailed(o));
        }
        drill_chat::Say(tag+" start");
        next(3);
    }
    if ((!host && phase==2 && drill_chat::SeenHas(tag+" start")) || (host && phase==3 && age-since>175)) {
        bool ok=(host && i==3) || E::WriteMainPlayerGrabbingPair(Local(),o,P::GetStaticMesh(o));
        UE_LOGI("[B07-H] race %d written=%d arbitrated=%d",i,ok,prop_hold_claim::IsArbitrated(o));
        next(4);
    }
    if (phase==4 && age-since>1300) {
        bool mine=E::IsMainPlayerGrabbing(Local(),o);
        UE_LOGI("[B07-H] result %d mine=%d driving=%d",i,mine,remote_prop::DrivingSlotOf(o));
        if (host) {
            net::PropReleasePayload p{};
            for (auto c: keys[i]) if (p.key.len<31) p.key.data[p.key.len++]=char(c);
            p.holdGen=static_cast<uint16_t>(65531+i);  // previous, never close a future guest generation
            p.hasPose=1;
            p.locX=at.X+100; p.locY=at.Y; p.locZ=at.Z;
            remote_prop::OnRelease(1,p,Local());
            V after{};
            E::TryGetActorLocation(o,after);
            UE_LOGI("[B07-H] late %d still=%d dx=%.2f pinned=%d",i,E::IsMainPlayerGrabbing(Local(),o),after.X-at.X,prop_hold_claim::IsNailed(o));
        }
        next(5);
    }
    if (phase==5 && age-since>900) {
        E::WriteMainPlayerGrabbingPair(Local(),nullptr,nullptr);
        next(6);
    }
    if (phase==6 && age-since>3000) {
        if (++i==4) { UE_LOGI("[B07-H] DONE"); next(99); }
        else next(1);
    }
}


// Isolated 9x9 pile patch, away from the existing save actors.
constexpr float X=-1720, Y=720, Z=7000;
V Grid(int i) { return {X + (i%9-4)*95, Y + (i/9-4)*95, Z}; }
float Distance(V a,V b) { const auto x=a.X-b.X,y=a.Y-b.Y,z=a.Z-b.Z; return std::sqrt(x*x+y*y+z*z); }
void* PileAt(int i) {
    struct Pick { V at; void* a=nullptr; float d=18; } p{Grid(i)};
    O::ForEachInstanceIncludingDerived(O::ClassByName(L"actorChipPile_C"), [](void* data,void* o,int32_t){
        auto& t=*static_cast<Pick*>(data);
        V v{};
        if (!R::IsLive(o) || W::WorldOf(o)!=W::CurrentWorld() || !E::TryGetActorLocation(o,v)) return;
        auto d=Distance(v,t.at);
        if (d<t.d) { t.d=d; t.a=o; }
    }, &p);
    return p.a;
}
void PatchCensus(const char* stage) {
    int n=0, bound=0;
    std::set<unsigned> ids;
    for (int i=0;i<81;++i) {
        auto a=PileAt(i);
        if (!a) { UE_LOGI("[B07-P] missing %d",i); continue; }
        ++n;
        unsigned id=Reg::Get().EidForActor(a);
        if (Reg::IsAllowedHostAllocatedEid(id)) { ++bound; ids.insert(id); }
    }
    UE_LOGI("[B07-P] %s live=%d bound=%d unique=%zu bags=%zu clumps=%zu",stage,n,bound,ids.size(),All(L"prop_garbageBag_C").size(),All(L"prop_garbageClump_C").size());
}
void Seed(uint64_t age) {
    static int phase=0;
    if (phase==0 && age>8500) {
        ++phase;
        for (auto* leaf : {L"prop_physgun",L"prop_physgun_soft",L"prop_garbageGun",L"prop_vacuum2",
               L"prop_roomba",L"nail",L"prop_garbageClump",L"prop_shovel",L"prop_rake",L"trashBitsPile",
               L"prop_garbageBag",L"actorChipPile"}) {
            auto cls=Load(leaf);
            if (!cls) continue;
            for (auto* name : {L"playerHandUse_LMB",L"vacuumed",L"shovelHit",L"dig",L"grab",L"Release",
                    L"turnIntoScrap",L"gather",L"suck",L"Activate",L"nailNail",L"assign",L"attach"}) {
                void* fn=R::FindFunction(cls,name);
                if (!fn) continue;
                std::wstring fields;
                for (auto& f:R::EnumerateStructFields(fn)) fields+=f.name+L"("+std::to_wstring(f.size)+L") ";
                UE_LOGI("[B07-P] sig %ls.%ls %ls",leaf,name,fields.c_str());
            }
        }
        const auto t=net::NowMs();
        int n=0;
        auto base=O::ClassByName(L"actorChipPile_C");
        for (int i=0;i<81;++i) {
            void* cls=base;
            if (i==1) cls=Load(L"actorChipPile_leaves");
            if (i==2) cls=Load(L"actorChipPile_erie");
            if (i==3) cls=Load(L"actorChipPile_wetConcrete");
            if (config::ReadEnv("VOTVCOOP_B07_DRILL")=="plain") cls=base;
            void* a=E::SpawnActor(cls ? cls : base,Grid(i));
            if (!a) continue;
            ++n;
            if (i<4) UE_LOGI("[B07-P] i=%d cls=%ls type=%d",i,R::ClassNameOf(a).c_str(),P::GetChipType(a));
        }
        UE_LOGI("[B07-P] spawned=%d elapsed=%llu ms",n,net::NowMs()-t);
    }
    if (phase==1 && age>18000) {
        ++phase;
        PatchCensus("seed");
        void* save=ue_wrap::inventory::ResolveSaveSlot();
        void* fn=save ? R::FindDispatchFunctionCached(R::ClassOf(save),L"save") : nullptr;
        ue_wrap::ParamFrame frame(fn);
        bool ok=fn && frame.valid() && ue_wrap::Call(save,frame);
        UE_LOGI("[B07-P] save called=%d",ok);
    }
    if (phase==2 && age>26000) { ++phase; PatchCensus("saved"); UE_LOGI("[B07-P] DONE"); }
}


std::set<std::wstring> Keys() {
    std::set<std::wstring> keys;
    std::vector<Reg::ActorIdPair> rows;
    Reg::Get().SnapshotActorsByType(element::ElementType::Prop,rows);
    for (auto& r:rows) {
        if (!R::IsLiveByIndex(r.actor,r.internalIdx) || !P::IsDescendantOfProp(r.actor)) continue;
        auto key=P::GetInteractableKeyString(r.actor);
        if (!key.empty() && key!=L"None") keys.insert(R::ClassNameOf(r.actor)+L"/"+key);
    }
    return keys;
}
void PatchTest(net::Session& s,bool host,uint64_t age) {
    static int i=-1;
    static uint64_t start=0;
    static Ref tools[2];
    static std::set<std::wstring> before;
    static net::ChipScrapAskPayload repeat{};
    if (age<3500 || i==12) return;
    if (i<0) {
        PatchCensus("join");
        Load(L"actorChipPile_erie");
        if (!host) teleport_client::ApplyLocally({X-200,Y-540,Z+130,0,0,0});
        if (!host) {
            tools[0].Set(E::SpawnActor(Load(L"prop_shovel"), Grid(60)));
            tools[1].Set(E::SpawnActor(Load(L"prop_rake"), Grid(61)));
            drill_chat::Say("b7 dig ready");
        }
        before=Keys();
        ++i;
    }
    if (!start) {
        if (host) {
            if (!drill_chat::SeenHas("b7 dig ready")) return;
            drill_chat::Say("b7 dig go");
        } else if (!drill_chat::SeenHas("b7 dig go")) return;
        start=age;
    }
    const auto elapsed=age-start;
    if (elapsed < (i==0?5000:3200)) {
        static bool erie=false;
        if (host && !erie && i==2 && elapsed>=800 && !PileAt(2)) {
            erie=true;
            if (auto* cls=Load(L"actorChipPile_erie")) {
                auto* a=E::SpawnActor(cls,Grid(2));
                if (a) prop_snapshot::ExpressIncrementalSpawn(a);
                UE_LOGI("[B07-P] fresh Erie=%d eid=%u",a!=nullptr,a?Reg::Get().EidForActor(a):0u);
            }
        }
        if (!host && i<=10) {
            auto v=Grid(i==4?0:(i<4?i:4));
            E::SetActorLocation(Local(),{v.X,v.Y-170,v.Z+120});
            E::SetActorRootPhysicsVelocity(Local(),{},{});
        }
        return;
    }
    start=age;
    auto now=Keys();
    for (auto& k:now) if (!before.contains(k)) UE_LOGI("[B07-P] new after=%d %ls",i-1,k.c_str());
    before=std::move(now);
    if (i<4) {
        void* a=PileAt(i);
        auto id=a?Reg::Get().EidForActor(a):0;
        UE_LOGI("[B07-P] dig i=%d cls=%ls eid=%u",i,a?R::ClassNameOf(a).c_str():L"-",id);
        if (!host && a) {
            void* tool=tools[i%2].Get();
            auto* fn=tool?R::FindDispatchFunctionCached(R::ClassOf(tool),L"shovelHit"):nullptr;
            ue_wrap::ParamFrame f(fn);
            bool ran=fn && f.valid() && ue_wrap::hit_result::Write(f,L"Hit",a,E::RootComponentOf(a),Grid(i)) &&
                     ue_wrap::Call(tool,f);
            if (i==0) {
                const auto v=Grid(i);
                repeat.elementId=id; repeat.x=v.X; repeat.y=v.Y; repeat.z=v.Z;
            }
            UE_LOGI("[B07-P] %ls shovelHit=%d",tool?R::ClassNameOf(tool).c_str():L"-",ran);
        }
    } else if (i==4) {
        PatchCensus("dug");
        if (!host && repeat.elementId) s.SendReliable(net::ReliableKind::ChipScrapAsk,&repeat,sizeof(repeat));
    } else if (i<=10) {
        auto a=PileAt(i-1);
        if (host && a) {
            bool ok=pack_trash_intent::DebugPack(a,Reg::Get().EidForActor(a));
            UE_LOGI("[B07-P] pack i=%d ok=%d",i-1,ok);
        }
    } else {
        if (!host) {
            E::SetActorLocation(Local(),{X-200,Y-540,6320});
            E::SetActorRootPhysicsVelocity(Local(),{},{});
        }
        PatchCensus("end");
        for (int j=0;j<10;++j) UE_LOGI("[B07-P] old %d live=%d",j,PileAt(j)!=nullptr);
        UE_LOGI("[B07-P] DONE");
    }
    ++i;
}


void Motion(bool host,uint64_t age) {
    static int stage=0, frames=0;
    static uint64_t since=0;
    static Ref target,clump;
    static unsigned clumpId=0;
    static void* type=nullptr;
    static size_t peak=0;
    if (stage==99 || age<4000) return;
    ++frames;
    peak=std::max(peak,prop_drive_host::CoastingCount());
    auto next=[&]() {
        UE_LOGI("[B07-M] stage=%d frames=%d dt=%.2f peak=%zu active=%zu",stage,frames,
            double(age-since)/frames,peak,prop_drive_host::CoastingCount());
        since=age; frames=0; peak=0; ++stage;
    };
    auto dt=age-since;
    if (!stage) {
        type=Load(L"prop_ironOre");
        if (!type) type=Load(L"prop_rock");
        if (!type) type=Load(L"prop_garbageBag");
        if (host && type) {
            target.Set(E::SpawnActor(type,Grid(40)));
            int seen=0;
            for (auto* a:All(L"logFence_C")) {
                V origin{},extent{};
                if (!E::GetActorBounds(a,true,origin,extent) || extent.Z<10) continue;
                UE_LOGI("[B07-M] fence xyz=%.1f %.1f %.1f ext=%.1f %.1f %.1f",origin.X,origin.Y,origin.Z,
                        extent.X,extent.Y,extent.Z);
                if (++seen==3) break;
            }
        }
        UE_LOGI("[B07-M] type=%ls",type?R::ToString(R::NameOf(type)).c_str():L"-");
        next();
    }
    if (stage==1 && age-since>3500) {
        if (host) {
            auto id=Reg::Get().EidForActor(target.Get());
            drill_chat::Say("b7 motion "+std::to_string(id));
        } else {
            std::string id;
            if (!drill_chat::SeenRestOf("b7 motion ",&id)) return;
            target.Set(element::LivePropActor(std::strtoul(id.c_str(),nullptr,10)));
            drill_chat::Say("b7 motion ready");
        }
        next();
        return;
    }
    void* o=target.Get();
    if (stage<2) return;
    auto report=[&]() {
        V v{};
        if (o && E::TryGetActorLocation(o,v))
            UE_LOGI("[B07-M] sample=%d eid=%u xyz=%.2f %.2f %.2f collision=%d sim=%d mine=%d",stage,
                    Reg::Get().EidForActor(o),v.X,v.Y,v.Z,E::GetActorRootCollisionEnabled(o),
                    E::IsActorRootSimulatingPhysics(o),E::IsMainPlayerGrabbing(Local(),o));
        else UE_LOGW("[B07-M] no target");
    };
    if (stage==2 && (host?drill_chat::SeenHas("b7 motion ready"):dt>300)) {
        report();
        if (host && o) {
            bool pushed=E::SetActorRootPhysicsVelocity(o,{450,0,450},{});
            prop_drive_host::Coast(o,"push");
            UE_LOGI("[B07-M] push=%d",pushed);
        }
        next();
    } else if (stage==3 && dt>320) {
        report();
        if (host && o) E::WriteMainPlayerGrabbingPair(Local(),o,P::GetStaticMesh(o));
        next();
    } else if (stage==4 && dt>1300) {
        report();
        if (host && o) {
            E::WriteMainPlayerGrabbingPair(Local(),nullptr,nullptr);
            E::SetActorRootPhysicsVelocity(o,{-650,100,500},{});
        }
        next();
    } else if (stage==5 && dt>7200) {
        report();
        if (!host && o) E::WriteMainPlayerGrabbingPair(Local(),o,P::GetStaticMesh(o));
        next();
    } else if (stage==6 && dt>1600) {
        report();
        if (!host) E::WriteMainPlayerGrabbingPair(Local(),nullptr,nullptr);
        next();
    } else if (stage==7 && dt>4000) {
        report();
        if (host && type) {
            auto start=net::NowMs();
            int n=0;
            for (int i=0;i<48;++i) if (E::SpawnActor(type,Grid(i))) ++n;
            UE_LOGI("[B07-M] batch=%d elapsed=%llu",n,net::NowMs()-start);
        }
        next();
    } else if (stage==8 && dt>11000) {
        report();
        if (type) for (auto* a:All(R::ToString(R::NameOf(type)).c_str())) {
            V at{};
            if (E::TryGetActorLocation(a,at))
                UE_LOGI("[B07-M] body=%u xyz=%.2f %.2f %.2f collision=%d",Reg::Get().EidForActor(a),
                    at.X,at.Y,at.Z,E::GetActorRootCollisionEnabled(a));
        }
        next();
        if (host && o) {
            E::SetActorLocation(o,{875,-2160,6220});
            E::SetActorRootPhysicsVelocity(o,{0,-800,5},{});
            prop_drive_host::Coast(o,"fence");
        }
    } else if (stage==9 && dt>330) {
        report();
        next();
    } else if (stage==10 && dt>6500) {
        report();
        if (!host && o) E::WriteMainPlayerGrabbingPair(Local(),o,P::GetStaticMesh(o));
        next();
    } else if (stage==11 && dt>1400) {
        report();
        if (!host) E::WriteMainPlayerGrabbingPair(Local(),nullptr,nullptr);
        next();
    } else if (stage==12 && dt>3500) {
        report();
        if (host) {
            auto* cls=Load(L"prop_garbageClump");
            void* a=cls?E::SpawnActor(cls,Grid(71)):nullptr;
            if (a) {
                E::SetActorRootNotifyRigidBodyCollision(a,false);
                P::SetChipType(a,1);
                clump.Set(a);
                prop_snapshot::ExpressIncrementalSpawn(a);
            }
        }
        next();
    } else if (stage==13 && dt>2500) {
        if (host) {
            auto* a=clump.Get();
            if (a) {
                clumpId=Reg::Get().EidForActor(a);
                if (!Reg::IsAllowedHostAllocatedEid(clumpId)) {
                    prop_snapshot::ExpressIncrementalSpawn(a);
                    clumpId=Reg::Get().EidForActor(a);
                }
            }
            drill_chat::Say("b7 clump "+std::to_string(clumpId));
        } else {
            std::string id;
            if (!drill_chat::SeenRestOf("b7 clump ",&id)) return;
            clumpId=std::strtoul(id.c_str(),nullptr,10);
        }
        next();
    } else if (stage==14 && dt>2700) {
        auto* a=element::LivePropActor(clumpId);
        UE_LOGI("[B07-M] clump id=%u live=%d type=%d count=%zu bags=%zu",clumpId,a && P::IsGarbageClump(a),
                a?int(P::GetChipType(a)):-1,All(L"prop_garbageClump_C").size(),All(L"prop_garbageBag_C").size());
        if (!host) drill_chat::Say("b7 clump seen");
        next();
    } else if (stage==15 && dt>800) {
        if (host) {
            if (!drill_chat::SeenHas("b7 clump seen")) return;
            UE_LOGI("[B07-M] clump packed=%d",pack_trash_intent::DebugPack(clump.Get(),clumpId));
        }
        next();
    } else if (stage==16 && dt>4000) {
        UE_LOGI("[B07-M] clump after id=%u live=%d count=%zu bags=%zu",clumpId,element::LivePropActor(clumpId)!=nullptr,
                All(L"prop_garbageClump_C").size(),All(L"prop_garbageBag_C").size());
        UE_LOGI("[B07-M] DONE");
        stage=99;
    }
}


bool SetTestFlag(void* a,const wchar_t* name,bool value) {
    int32_t off=-1; uint8_t mask=0;
    if (!a || !R::FindBoolProperty(R::ClassOf(a),name,off,mask) || off<0) return false;
    auto& b=static_cast<uint8_t*>(a)[off];
    if (value) b|=mask; else b&=~mask;
    return true;
}
bool Verb(void* a,const wchar_t* name) {
    if (!a) return false;
    ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(a),name));
    return f.valid() && ue_wrap::Call(a,f);
}
void Tools(bool host,uint64_t age) {
    static int phase=0;
    static uint64_t since=0;
    static Ref hand,target,pile,bots[2],saved,loose;
    static V pos{};
    static std::set<std::wstring> keys;
    if (age<5500 || phase==99) return;
    auto next=[&](){ ++phase; since=age; };
    auto equip=[&](const wchar_t* leaf){
        void* type=Load(leaf);
        void* a=type?E::SpawnActor(type,{pos.X,pos.Y,pos.Z+80}):nullptr;
        hand.Set(a);
        UE_LOGI("[B07-T] equip=%ls ok=%d",leaf,a && E::WriteMainPlayerMainHandActor(Local(),a));
    };
    auto report=[&](){
        for (auto* a:{target.Get(),bots[0].Get(),bots[1].Get()}) {
            V v{};
            if (a && E::TryGetActorLocation(a,v)) UE_LOGI("[B07-T] phase=%d %ls eid=%u xyz=%.1f %.1f %.1f",phase,
                R::ClassNameOf(a).c_str(),Reg::Get().EidForActor(a),v.X,v.Y,v.Z);
        }
        UE_LOGI("[B07-T] phase=%d loose=%u",phase,loose.Get()?Reg::Get().EidForActor(loose.Get()):0);
        int x=-1,y=-1;
        if (pile.Get()) P::ReadTrashPileAmounts(pile.Get(),x,y);
        UE_LOGI("[B07-T] phase=%d pile=%d/%d clumps=%zu chips=%zu",phase,x,y,
            All(L"prop_garbageClump_C").size(),All(L"actorChipPile_C").size());
        auto now=Keys();
        for (auto& k:now) if (!keys.contains(k)) UE_LOGI("[B07-T] phase=%d new=%ls",phase,k.c_str());
        keys=std::move(now);
    };
    if (!phase) {
        if (host) {
            float best=1e9f;
            for (void* a:All(L"trashBitsPile_C")) {
                int x,y; V v{};
                if (!P::ReadTrashPileAmounts(a,x,y) || x+y<2 || !E::TryGetActorLocation(a,v)) continue;
                auto d=Distance(v,Grid(40));
                if (d<best) { best=d; pos=v; pile.Set(a); }
            }
            auto spawn=[&](const wchar_t* leaf,float x,float y) {
                auto* cls=Load(leaf);
                return cls?E::SpawnActor(cls,{pos.X+x,pos.Y+y,pos.Z+100}):nullptr;
            };
            bots[0].Set(spawn(L"prop_roomba",300,250));
            bots[1].Set(spawn(L"prop_roomba_mx",300,-250));
            target.Set(spawn(L"prop_ironOre",150,0));
            loose.Set(spawn(L"prop_ironOre",-300,100));
        } else {
            E::MainPlayerGrabState g{};
            if (E::ReadMainPlayerGrabState(Local(),g)) saved.Set(g.mainHand);
            drill_chat::Say("b7 tool ready");
        }
        next();
        return;
    }
    auto dt=age-since;
    if (phase==1) {
        if (host) {
            if (dt<5500 || !drill_chat::SeenHas("b7 tool ready")) return;
            std::string ids;
            for (auto* a:{pile.Get(),target.Get(),bots[0].Get(),bots[1].Get(),loose.Get()})
                ids+=" "+std::to_string(a?Reg::Get().EidForActor(a):0);
            drill_chat::Say("b7 tool ids"+ids);
        } else {
            std::string ids;
            if (!drill_chat::SeenRestOf("b7 tool ids ",&ids)) return;
            std::istringstream in(ids);
            for (auto* r:{&pile,&target,&bots[0],&bots[1],&loose}) {
                unsigned id=0; in>>id; r->Set(element::LivePropActor(id));
            }
            if (pile.Get()) E::TryGetActorLocation(pile.Get(),pos);
            teleport_client::ApplyLocally({pos.X-130,pos.Y,pos.Z+100,0,0,0});
            equip(L"prop_garbageGun");
        }
        keys=Keys(); report();
        next(); return;
    }
    if (!host && phase<8) E::SetActorLocation(Local(),{pos.X-130,pos.Y,pos.Z+100});
    if (phase==2 && dt>4200) {
        if (!host && hand.Get()) {
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(hand.Get()),L"playerHandUse_LMB"));
            UE_LOGI("[B07-T] shoot=%d",f.valid() && f.Set(L"Player",Local()) && ue_wrap::Call(hand.Get(),f));
        }
        if (!host) for (auto& r:bots) {
            if (SetTestFlag(r.Get(),L"Active",true)) Verb(r.Get(),L"use");
        }
        next();
    } else if (phase==3 && dt>4400) {
        report();
        if (!host) equip(L"prop_vacuum2");
        next();
    } else if (phase==4 && dt>3800) {
        if (!host && pile.Get()) {
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(pile.Get()),L"vacuumed"));
            UE_LOGI("[B07-T] vacuum=%d",f.valid() && f.Set(L"Location",V{}) && ue_wrap::Call(pile.Get(),f));
        }
        next();
    } else if (phase==5 && !host && dt>1200 && dt<3300 && hand.Get() && loose.Get()) {
        void* vacuum=hand.Get();
        int off=R::FindPropertyOffset(R::ClassOf(vacuum),L"suckin_inv");
        V inlet{};
        if (off>=0 && E::TryGetComponentLocation(*reinterpret_cast<void**>(static_cast<uint8_t*>(vacuum)+off),inlet)) {
            static bool placed=false, gathered=false;
            if (!placed) {
                placed=true;
                UE_LOGI("[B07-T] inlet=%.1f %.1f %.1f",inlet.X,inlet.Y,inlet.Z);
            }
            if (dt<2300) {
                E::SetActorLocation(loose.Get(),inlet);
                ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(vacuum),L"suck"));
                if (f.valid() && f.Set(L"NewLocation",inlet)) ue_wrap::Call(vacuum,f);
            } else if (!gathered) {
                gathered=true;
                E::SetActorLocation(loose.Get(),inlet);
                UE_LOGI("[B07-T] gather=%d",Verb(vacuum,L"gather"));
            }
        }
    } else if (phase==5 && dt>4800) {
        report();
        if (host) for (auto& r:bots) {
            if (SetTestFlag(r.Get(),L"Active",false)) Verb(r.Get(),L"use");
        }
        if (!host) equip(L"prop_physgun");
        next();
    } else if (phase==6 && dt>3400) {
        if (!host && hand.Get() && target.Get()) {
            void* gun=hand.Get();
            int off=R::FindPropertyOffset(R::ClassOf(gun),L"Component");
            auto* comp=P::GetStaticMesh(target.Get());
            if (off>=0 && comp) {
                *reinterpret_cast<void**>(static_cast<uint8_t*>(gun)+off)=comp;
                SetTestFlag(gun,L"hold",true);
                E::SetActorLocation(target.Get(),{pos.X+40,pos.Y,pos.Z+180});
                UE_LOGI("[B07-T] beam hit eid=%u",Reg::Get().EidForActor(target.Get()));
            }
        }
        next();
    } else if (phase==7 && dt>2500) {
        report();
        if (!host) {
            SetTestFlag(hand.Get(),L"hold",false);
            E::WriteMainPlayerMainHandActor(Local(),saved.Get());
        }
        next();
    } else if (phase==8 && dt>6500) {
        report();
        auto* cls=O::ClassByName(L"comp_gravitygun_C");
        if (cls) O::ForEachInstance(cls,[](void* context,void* component,int32_t) {
            bool client=context!=nullptr;
            if (!R::IsLive(component)) return;
            auto* owner=R::OuterOf(component);
            if (players::Registry::Get().IsPuppetBody(owner)) {
                ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(component),L"ReceiveTick"));
                UE_LOGI("[B07-T] gravity puppet tick=%d",f.valid() && f.Set(L"DeltaSeconds",0.016f) && ue_wrap::Call(component,f));
            }
            if (owner!=Local() || !target.Get() || !client) return;
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(component),L"hold"));
            bool ran=f.valid() && f.Set(L"obj",target.Get()) && ue_wrap::Call(component,f);
            UE_LOGI("[B07-T] gravity hold=%d",ran);
        },host?nullptr:Local());
        next();
    } else if (phase==9 && dt>2100) {
        report();
        auto* cls=O::ClassByName(L"comp_gravitygun_C");
        if (cls) O::ForEachInstance(cls,[](void*,void* component,int32_t) {
            if (!R::IsLive(component) || R::OuterOf(component)!=Local()) return;
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(component),L"hold"));
            if (f.valid()) ue_wrap::Call(component,f);
        },nullptr);
        next();
    } else if (phase==10 && dt>5000) {
        report();
        UE_LOGI("[B07-T] DONE");
        phase=99;
    }
}

} // namespace
void Tick(net::Session& s) {
    static const auto mode = config::ReadEnv("VOTVCOOP_B07_DRILL");
    if (mode.empty() || !s.running() || !Local()) return;
    if ((mode=="seed" || mode=="plain") && s.role()==net::Role::Host) {
        static auto boot=net::NowMs();
        return Seed(net::NowMs()-boot);
    }
    if (!s.connected()) return;
    const bool host = s.role()==net::Role::Host;
    if (host ? (!s.IsSlotWorldReady(1) || !prop_snapshot::IsBracketClosed(1))
             : (!net_pump::HasAnnouncedWorldReady() || join_progress::CurrentPhase()!=join_progress::Phase::Idle)) return;
    static const auto start = net::NowMs();
    const auto age = net::NowMs()-start;
    if (mode=="suite") {
        Probe(s,host,age);
        if (age>33000) Holds(host,age-33000);
        if (age>73000) Motion(host,age-73000);
    }
    if (mode=="probe") Probe(s,host,age);
    if (mode=="holds") Holds(host,age);
    if (mode=="tools") Tools(host,age);
    if (mode=="motion") Motion(host,age);
    if (mode=="patch") PatchTest(s,host,age);
    if (mode=="mixed") {
        PatchTest(s,host,age);
        if (age>64000) Tools(host,age-64000);
    }
}
} // namespace coop::dev::b07_drill
