// Keep both host actors on an open stretch of road while the client loads.
// An Insomniac can retire if its host has slept or is looking away.
void ReportAlpha(void* a){
    if(!a)return;
    static const auto param=ue_wrap::fname_utils::StringToFName(L"alpha");
    float body=-1,eyes=-1;
    if(auto* mat=Obj(a,L"dynmat_body"))E::GetScalarParameterValue(mat,param,body);
    if(auto* mat=Obj(a,L"dynmat_eyes"))E::GetScalarParameterValue(mat,param,eyes);
    UE_LOGI("[B11X] alpha eid=%u body=%.3f eyes=%.3f",EL::Registry::Get().EidForActor(a),body,eyes);
}
void JoinView(net::Session& session) {
    const bool host=session.role()==net::Role::Host;
    void* me=players::Registry::Get().Local();
    if(!me || WI::CurrentWorldKind()!=WI::WorldKind::Gameplay)return;
    const bool ready=host ? session.IsSlotWorldReady(1) && prop_snapshot::IsBracketClosed(1)
        : net_pump::HasAnnouncedWorldReady() && join_progress::CurrentPhase()==join_progress::Phase::Idle;
    constexpr auto kr=L"npc_krampus_C", ins=L"insomniac_C";
    static ue_wrap::CachedObjRef other;
    auto now=net::NowMs();
    V::Write(V::Field::Sleep,5.f);
    if(!x.phase){
        if(host){
            if(session.IsSlotWorldReady(1))return End(false,"already ready");
            int h=0,m=0,d=1;float sun=0;
            if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,23,30);
            E::TeleportTo(me,{-37620,69900,6450},{0,-90,0});
            E::SetControlRotation(E::GetController(me),{0,-90,0});
            x.npc.Set(spawn_npc::SpawnAt(kr,{-37752,68200,6440}));
            other.Set(spawn_npc::SpawnAt(ins,{-37500,68900,6440}));
            UE_LOGI("[B11X] jip before ready kr=%u ins=%u",EL::Registry::Get().EidForActor(x.npc.Get()),EL::Registry::Get().EidForActor(other.Get()));
        }else{
            if(!ready)return;
            E::TeleportTo(me,{-37850,69900,6450},{0,-90,0});
        }
        x.Step(1);
    }
    if(host){
        if(auto* a=x.npc.Get()){
            FVector p{};
            if(E::TryGetActorLocation(a,p) && Dist(p,{-37752,68200,6440})>300.f)
                E::TeleportTo(a,{-37752,68200,6440},{0,90,0});
        }
        if(other.Get())Look(me,other.Get(),false);
    }
    if(!ready)return;
    if(x.phase==1){
        if(host){
            if(!x.npc.Get() || !other.Get())return End(false,"retired before ready");
            // After the replay, accelerate the native fade on the host only.
            // Leave alpha and both clients' material parameters to the game.
            if(Setting()=="jip"){
                auto* insActor=other.Get();
                int off=R::FindPropertyOffset(R::ClassOf(insActor),L"engage");
                if(off<0)return End(false,"no fade duration");
                *reinterpret_cast<float*>(static_cast<uint8_t*>(insActor)+off)=7.f;
            }
            auto& reg=EL::Registry::Get();
            DC::Say("b11 join ids "+std::to_string(reg.EidForActor(x.npc.Get()))+" "+std::to_string(reg.EidForActor(other.Get())));
        }else{
            std::string ids;
            if(!DC::SeenRestOf("b11 join ids ",&ids)){
                if(now>x.since+20000)End(false,"no ids");
                return;
            }
            if(sscanf_s(ids.c_str(),"%u %u",&x.id,&x.index)!=2)return End(false,"bad ids");
            E::TeleportTo(me,{-37900,68950,6450},{0,-90,0});
        }
        x.Step(2);
    }
    const auto dt=now>=x.since?now-x.since:0;
    if(host){
        if(now>=x.log+700){
            x.log=now;
            ReportAlpha(other.Get());
            if(dt>=6000 && !x.shot){
                harness::screenshot::Capture(L"b11-ins-host");
                x.shot=true;
            }
        }
        if(DC::SeenHas("b11 join seen") || dt>19000){
            bool ok=DC::SeenHas("b11 join seen") && x.npc.Get() && other.Get();
            if(x.npc.Get())E::DestroyActor(x.npc.Get());
            if(other.Get())E::DestroyActor(other.Get());
            End(ok,"join");
        }
        return;
    }
    const bool second=dt>=5000;
    bool log=now>=x.log+700;
    if(log)x.log=now;
    auto cls=second?ins:kr;
    // The native spawner can add another Insomniac during a long load.
    const auto eid=second?x.index:x.id;
    auto* mirror=EL::NpcMirrors().Get(eid);
    auto* a=mirror?mirror->LiveActor():nullptr;
    if(second && log)ReportAlpha(a);
    if(a && R::ClassNameOf(a)==cls && Look(me,a,log) && Obj(a,L"Owner")==me){
        if(log){
            auto tag=std::wstring(second?L"b11-late-ins-":L"b11-late-kr-")+std::to_wstring(dt);
            harness::screenshot::Capture(tag.c_str());
        }
        const unsigned bit=second?2:1;
        if(!(x.hits&bit) && dt%5000>1800){
            UE_LOGI("[B11X] jip visible %ls eid=%u",cls,eid);
            harness::screenshot::Capture(second?L"b11-jip-ins":L"b11-jip-kr");
            x.hits|=bit;
        }
    }
    if(dt>9900){
        if(x.hits==3)DC::Say("b11 join seen");
        End(x.hits==3,"join");
    }
}
