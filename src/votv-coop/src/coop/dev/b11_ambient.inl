void* StreamPool() {
    auto* gs=R::FindClassDefaultObject(L"GameplayStatics");
    if(!gs)return nullptr;
    ue_wrap::ParamFrame get(R::FindDispatchFunctionCached(R::ClassOf(gs),L"GetStreamingLevel"));
    auto name=ue_wrap::fname_utils::StringToFName(L"untitled_137");
    if(!get.valid() || !get.Set<void*>(L"WorldContextObject",E::GetWorldContext()) ||
       !get.SetRaw(L"PackageName",&name,sizeof name) || !ue_wrap::Call(gs,get))return nullptr;
    auto* level=get.Get<void*>(L"ReturnValue");
    if(level){
        for(auto key:{L"SetShouldBeLoaded",L"SetShouldBeVisible"}){
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(level),key));
            if(f.valid() && f.Set<bool>(key+3,true))ue_wrap::Call(level,f);
        }
    }
    // Test the shipped tile even if the current persistent map does not
    // register it as a streaming level. Keep that case distinct in logs.
    static ue_wrap::CachedObjRef instance;
    static bool requested=false;
    if(!level && !requested) {
        requested=true;
        auto* cdo=R::FindClassDefaultObject(L"LevelStreamingDynamic");
        if(!cdo)return nullptr;
        ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(cdo),L"LoadLevelInstance"));
        wchar_t path[]=L"/Game/maps/untitled_137";
        R::FString asset{path,int(std::size(path)),int(std::size(path))};
        if(f.valid() && f.Set<void*>(L"WorldContextObject",E::GetWorldContext()) &&
           f.SetRaw(L"LevelName",&asset,sizeof asset) && ue_wrap::Call(cdo,f)){
            instance.Set(f.Get<void*>(L"ReturnValue"));
            UE_LOGI("[B11X] pool dynamic tile=%p",instance.Get());
        }
    }
    return level?level:instance.Get();
}
struct Swarm {void** data; int32_t num,max;};
void Ambient(bool host,void* me,uint64_t dt,bool log){
    if(!x.phase) {
        if(host)Noon();
        else DC::Say("b11 swarm ready");
        x.Step(1);return;
    }
    if(!log)return;
    auto masters=Exact(L"cockroachMaster_C");
    if(masters.size()!=1)return End(false,"master");
    void* m=masters.front();
    int off=R::FindPropertyOffset(R::ClassOf(m),L"roaches");
    if(off<0)return End(false,"array");
    auto& a=*reinterpret_cast<Swarm*>(static_cast<uint8_t*>(m)+off);
    if(a.num<0 || a.num>512 || (a.num && !a.data))return End(false,"count");
    const int cap=R::FindPropertyOffset(R::ClassOf(m),L"maxAmount");
    if(cap<0)return End(false,"limit");
    if(x.phase==1){
        *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(m)+cap)=128;
        if(host && !DC::SeenHas("b11 swarm ready"))return;
        if(host)DC::Say("b11 swarm start");
        else if(!DC::SeenHas("b11 swarm start"))return;
        x.Step(2);return;
    }
    if(dt>28000){
        auto* level=StreamPool();
        auto pool=Exact(L"poolwalker_C");
        FVector p{};
        if(pool.size()>1)return End(false,"duplicate poolwalker");
        if(!pool.empty()){
            if(!E::TryGetActorLocation(pool.front(),p))return;
            if(poolwalker_pose::LocalPlacement()==pool.front())x.close=true;
            if(x.seen%3==0){
                auto loc=p;loc.Y+=1050;loc.Z+=60;
                loc.X+=host?150.f:-150.f;
                bool moved=E::TeleportTo(me,loc,{0,-90,0});
                if(!moved)moved=E::SetActorLocation(me,loc);
                FVector eye=E::GetCameraLocation();
                UE_LOGI("[B11X] pool camera moved=%d eye=%.0f,%.0f,%.0f",moved,eye.X,eye.Y,eye.Z);
            }
            Look(me,pool.front(),true);
            UE_LOGI("[B11X] pool rendered actor=%d",Rendered(pool.front()));
            if(x.seen==2 || x.seen==8 || x.seen==13)harness::screenshot::Capture(L"b11-pool");
            ++x.seen;
        }
        UE_LOGI("[B11X] pool level=%p n=%zu position=%.0f,%.0f,%.0f",level,pool.size(),p.X,p.Y,p.Z);
        if(!pool.empty()){
            auto* outer=R::OuterOf(pool.front());
            auto* pkg=outer?R::OuterOf(outer):nullptr;
            UE_LOGI("[B11X] pool package=%ls placement=%d applied=%llu",pkg?R::ToString(R::NameOf(pkg)).c_str():L"?",poolwalker_pose::LocalPlacement()!=nullptr,poolwalker_pose::applied);
        }
        // A naturally retiring actor is valid only if both peers had the
        // same placement and agree on its final presence.
        if(dt>46000){
            auto state=std::to_string(pool.size());
            if(!x.shot){
                x.shot=true;
                x.index=unsigned(pool.size());
                DC::Say(std::string(host?"b11 pool H":"b11 pool G")+state);
            }
            bool same=x.index==pool.size() && DC::SeenHas(std::string(host?"b11 pool G":"b11 pool H")+state);
            if(same || dt>52000)End(same && x.close && x.seen>=2 && x.hits==3 &&
                (host || poolwalker_pose::applied>10),"ambient");
        }
        return;
    }
    *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(m)+cap)=128;
    int want=dt<8000?96:dt<16000?32:110;
    V::Write(V::Field::Food,(host || want==32)?90.f:0.f);
    if(host && want!=a.num){
        x.index=want;
        FVector base{-37752,68000,6420};
        for(int i=a.num;i<want;++i){
            FVector loc{base.X-100.f+20.f*(i%11),base.Y-20.f*(i/11),base.Z-70.f},size{1,1,1};
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(m),L"addRoach"));
            if(!f.valid() || !f.SetRaw(L"Location",&loc,sizeof loc) || !f.SetRaw(L"Size",&size,sizeof size) ||
              !f.Set<bool>(L"bypassCheck",true) || !ue_wrap::Call(m,f))return End(false,"add");
        }
        for(int i=a.num-1;i>=want;--i){
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(m),L"deleteRoach"));
            if(!f.valid() || !f.Set<int32_t>(L"IndexToRemove",i) || !f.Set<bool>(L"crush",false) || !ue_wrap::Call(m,f))return End(false,"delete");
        }
    }
    unsigned burgers=0;
    for(int i=0;i<a.num;++i)if(a.data[i] && R::IsLive(a.data[i])){
        void* mesh=Obj(a.data[i],L"StaticMesh");
        if(mesh && R::ToString(R::NameOf(mesh))==L"burger")++burgers;
    }
    UE_LOGI("[B11X] swarm want=%d n=%d burgers=%u first=%p",want,a.num,burgers,a.num?a.data[0]:nullptr);
    if(dt%8000>=4000 && a.num==want && ((host || want==32)?burgers==0:burgers==unsigned(want)) && x.id!=unsigned(want)){
        x.id=want;++x.hits;
    }
}
