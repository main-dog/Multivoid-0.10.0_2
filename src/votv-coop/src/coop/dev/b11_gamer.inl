namespace WI=ue_wrap::world_identity;
namespace AT=coop::area_travel_sync;
bool ReadGamerColor(void* npc,FVector& rgb,int& slot) {
    auto* mesh=Obj(npc,L"Mesh");
    if(!mesh)return false;
    static auto color=ue_wrap::fname_utils::StringToFName(L"color");
    for(int i=0;i<12;++i){
        ue_wrap::ParamFrame m(R::FindDispatchFunctionCached(R::ClassOf(mesh),L"GetMaterial"));
        if(!m.valid() || !m.Set<int>(L"ElementIndex",i) || !ue_wrap::Call(mesh,m))continue;
        void* mat=m.Get<void*>(L"ReturnValue");
        if(!mat)break;
        ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(mat),L"K2_GetVectorParameterValue"));
        if(!f.valid() || !f.SetRaw(L"ParameterName",&color,sizeof color) || !ue_wrap::Call(mat,f))continue;
        auto v=f.Get<ue_wrap::FLinearColor>(L"ReturnValue");
        if(v.R+v.G+v.B>0.01f){rgb={v.R,v.G,v.B};slot=i;return true;}
    }
    return false;
}
void Gamer(bool host,void* me,uint64_t dt,bool log){
    if(AT::HostTravelInFlight() || AT::ClientTravelInFlight() || WI::CurrentWorldKind()!=WI::WorldKind::Gameplay)return;
    constexpr auto cls=L"kerfurOmega_col_gamer_C";
    static FVector previous{};
    if(x.phase==3){
        if(!WI::IsInCavesWorld())return;
        UE_LOGI("[B11X] gamer caves gen=%u",WI::Generation());
        if(!host)DC::Say("b11 gamer caves");
        x.Step(4);return;
    }
    if(x.phase==4){
        if(dt<4500 || (host && !DC::SeenHas("b11 gamer caves")))return;
        x.Step(5);
        if(host)AT::DevTriggerTravel(L"untitled_1");
        return;
    }
    if(x.phase==5){
        if(WI::IsInCavesWorld())return;
        x.index=1;
        x.Step(0);return;
    }
    std::string key=std::to_string(x.index);
    if(!x.phase){
        if(dt<5500)return;
        auto* c=ue_wrap::asset_load::LoadObjectByPath(L"/Game/objects/kerfurOmega_col_gamer.kerfurOmega_col_gamer_C");
        UE_LOGI("[B11X] gamer pass=%u gen=%u class=%p existing=%zu",x.index,WI::Generation(),c,Exact(cls).size());
        if(!c)return End(false,"gamer class");
        if(!host)DC::Say("b11 gamer ready "+key);
        else Noon();
        x.Step(1);return;
    }
    if(x.phase==1){
        if(host && !DC::SeenHas("b11 gamer ready "+key))return;
        FVector loc{};
        if(host && (!Puppet() || !E::TryGetActorLocation(Puppet(),loc)))return;
        if(!x.index)loc={-37752.f,69480.f,6420.f};
        else if(host){
            // The game's travel guard can return a player to the base.
            // Stage this new NPC beside the actual returning player.
            // On the rig's bedroom return point +X is the wall behind
            // the bed. Put the NPC in the room in front of the bed.
            loc.X-=180.f;
            loc.Z+=30.f;
            UE_LOGI("[B11X] gamer return at %.0f %.0f %.0f",loc.X,loc.Y,loc.Z);
        }
        void* a=host?spawn_npc::SpawnAt(cls,loc):FindMirror(cls);
        if(!a){
            if(dt>17000)End(false,"gamer absent");
            return;
        }
        x.npc.Set(a);
        x.id=EL::Registry::Get().EidForActor(a);
        x.seen=0;x.shot=false;
        x.Step(2);return;
    }
    auto* a=x.npc.Get();
    if(!a)return End(false,"lost gamer");
    bool visible=false;
    if(!host){
        FVector point{};
        visible=E::TryGetActorLocation(a,point) && Look(me,a,log) && Dist(point,E::GetCameraLocation())<1000.f;
    }
    auto now=net::NowMs();
    if(now>x.next && dt<5800) {
        x.next=now+310;
        FVector rgb{};int material=-1;
        bool read=ReadGamerColor(a,rgb,material);
        if(read && Dist(previous,rgb)>0.2f)++x.seen;
        previous=rgb;
        UE_LOGI("[B11X] gamer pass=%u eid=%u n=%zu material=%d rgb=%.2f,%.2f,%.2f changes=%u",x.index,x.id,Exact(cls).size(),material,rgb.X,rgb.Y,rgb.Z,x.seen);
        if(visible && dt>1800 && dt<4200){
            x.shot=true;
            UE_LOGI("[B11X] gamer camera pass=%u eid=%u visible=1",x.index,x.id);
            auto tag=std::wstring(L"b11-gamer-")+std::to_wstring(x.index)+L"-"+std::to_wstring(dt);
            harness::screenshot::Capture(tag.c_str());
        }
    }
    if(dt<6000)return;
    if(host && !DC::SeenHas("b11 gamer done "+key) && dt<18000)return;
    if((host || x.shot) && x.seen>=4 && Exact(cls).size()==1)++x.hits;
    if(!host)DC::Say("b11 gamer done "+key);
    if(x.index==1)return End(x.hits==2,"color");
    if(host)E::DestroyActor(a);
    x.Step(3);
    if(host)AT::DevTriggerTravel(L"sl_caves");
}
