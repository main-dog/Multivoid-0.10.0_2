// The host announces the actual element ID. A pre-existing actor of the same
// class cannot satisfy the check, even in a save with a populated forest.
void Survey(bool host,void* me,uint64_t dt,bool log) {
    static const wchar_t* const classes[]={
        L"insomniac_C",L"npc_zombie_C",L"fossilhound_C",L"antibreather_C",L"npc_funguy_C",
        L"npc_orborb_C",L"npc_goreSlither_C",L"tomtenisse_C",L"grayTest_C",L"eg_C",
        L"deer_C",L"walkingTree_C",L"ventCrawler_C",L"tentacleBall_C",L"geomOcta_C",
        L"npc_arirFollower_C",L"npc_ariral_pigBeater_C",L"npc_arirGunStealer_C",
        L"npc_ariral_shooter_C",L"kavotia_C",L"igetis_C",L"firetank_C",L"kerfurOmega_C",
        L"wisp_C",L"wisp_b_C",L"wisp_red_C",L"wisp_bl_C",L"wisp_w_C",L"wisp_g_C",
        L"wisp_o_C",L"wisp_p_C",L"wisp_blu_C",L"killerwisp_C"
    };
    constexpr unsigned fieldIndices[]={0,10,11,12,17,24};
    const bool field=Mode()=="day";
    if(!x.phase) {
        V::Write(V::Field::Sleep,5.f);
        if(host){
            int h=0,m=0,d=1;float sun=0;
            if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,field?12:23,0);
            if(field)E::TeleportTo(me,{-37520,69900,6450},{0,-90,0});
        }else DC::Say("b11 survey ready");
        x.Step(1);
        return;
    }
    if(Mode()=="night") {
        while(x.index<std::size(classes) && x.index!=0 && x.index!=10 && x.index!=16 && x.index!=20 && x.index!=21 && x.index<23)++x.index;
    }
    if(field)while(x.index<std::size(classes) && std::find(std::begin(fieldIndices),std::end(fieldIndices),x.index)==std::end(fieldIndices))++x.index;
    if(x.index>=std::size(classes)){
        UE_LOGI("[B11X] survey matched=%u/%zu",x.hits,field?std::size(fieldIndices):Mode()=="night"?size_t(15):std::size(classes));
        return End(x.hits==(field?std::size(fieldIndices):Mode()=="night"?15:std::size(classes)),"identity");
    }
    if(log)V::Write(V::Field::Health,100.f);
    auto cls=classes[x.index];
    auto key=std::to_string(x.index)+"#";
    if(x.phase==1) {
        x.seen=0;
        x.shot=false;
        if(host) {
            if(!DC::SeenHas("b11 survey ready") || dt<400)return;
            FVector at{};
            if(!Puppet() || !E::TryGetActorLocation(Puppet(),at))return;
            if(x.index==0) V::Write(V::Field::Sleep,5.f);
            if(x.index>0) V::Write(V::Field::Sleep,85.f);
            // Ordinary wisps fade away within 100 m of a camera.
            at.Y-=(x.index>=23 && x.index<32)?13500.f:1250.f;
            at.Z+=30;
            if(field){
                if(x.index==10)at.Y-=5150.f; // camera dissolve inside 50 m
                if(x.index==11)at.Z+=470.f;  // wait for landing and the one-second delay
                if(x.index==24){
                    int h=0,m=0,d=1;float sun=0;
                    if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,23,30);
                }
                E::SetControlRotation(E::GetController(me),coop::director::LookAt(E::GetCameraLocation(),at));
            }
            void* a=spawn_npc::SpawnAt(cls,at);
            x.npc.Set(a);
            x.id=a?EL::Registry::Get().EidForActor(a):0;
            UE_LOGI("[B11X] survey %ls eid=%u spawned=%d",cls,x.id,a!=nullptr);
            DC::Say("b11 npc "+key+" "+std::to_string(x.id));
        }else{
            std::string id;
            if(!DC::SeenRestOf("b11 npc "+key+" ",&id))return;
            x.id=std::strtoul(id.c_str(),nullptr,10);
        }
        x.Step(2);
        return;
    }
    if(host){
        if(field && x.npc.Get()){
            if(Look(me,x.npc.Get(),log))++x.seen;
            if(!x.shot && dt>=3300){
                auto tag=std::wstring(L"b11-field-")+cls;
                harness::screenshot::Capture(tag.c_str());
                x.shot=true;
            }
        }
        std::string ack;
        if(!DC::SeenRestOf("b11 saw "+key+" ",&ack) && dt<(field?12000:6000))return;
        if(field)UE_LOGI("[B11X] field host %ls eid=%u renders=%u",cls,x.id,x.seen);
        if(x.id && ack=="yes")++x.hits;
        if(auto* a=x.npc.Get())E::DestroyActor(a);
    }else{
        std::vector<EL::Npc*> list;
        EL::NpcMirrors().Snapshot(list);
        void* a=nullptr;
        unsigned count=0;
        for(auto* n:list)if(n && x.id && n->GetId()==x.id && n->LiveActor() && R::ClassNameOf(n->LiveActor())==cls){
            a=n->LiveActor();
            ++count;
        }
        if(!a && (x.index==20 || x.index==21)) {
            for(auto* candidate:Exact(cls))if(EL::Registry::Get().EidForActor(candidate)==x.id){
                a=candidate;
                ++count;
            }
        }
        if(a && Look(me,a,log))++x.seen;
        if(dt<(field?4200:1200) && x.id)return;
        if(!a && dt<2350 && x.id)return;
        if(a){
            auto tag=std::wstring(field?L"b11-field-":L"b11-survey-")+cls;
            harness::screenshot::Capture(tag.c_str());
        }
        UE_LOGI("[B11X] survey %ls eid=%u copies=%u renderedSamples=%u",cls,x.id,count,x.seen);
        DC::Say("b11 saw "+key+(count==1?" yes":" no"));
        if(count==1)++x.hits;
    }
    ++x.index;
    x.Step(1);
}
