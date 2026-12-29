namespace AC=ue_wrap::ambient_creature;
void Gaze(bool host,void* me,uint64_t dt,bool log){
    if(!x.phase){
        if(host){
            Noon();
            E::TeleportTo(me,{-37620,69200,6440},{0,-90,0});
        }else {
            E::TeleportTo(me,{-37850,69900,6440},{0,-90,0});
            DC::Say("b11 gaze guest");
        }
        x.Step(1);return;
    }
    if(x.phase==1){
        if(host && !x.shot && dt>4500 && DC::SeenHas("b11 gaze guest")){
            x.shot=true;
            spawn_npc::SpawnAt(L"prop_wMannequin_C",{-37752,67200,6440});
        }
        std::vector<void*> walkers;
        AC::ListWalkers(walkers);
        if(walkers.empty()){
            if(dt>23000)End(false,"spawn");
            return;
        }
        x.npc.Set(walkers.back());
        x.Step(3);return;
    }
    auto* a=x.npc.Get();
    FVector pt{};
    if(!a || !E::TryGetActorLocation(a,pt))return End(false,"walker lost");
    if(x.phase==3){
        if(!host)DC::Say("b11 sees copy");
        else if(!DC::SeenHas("b11 sees copy"))return;
        x.Step(4);return;
    }
    // Alternate real cameras. Assess only the settled part of each window.
    static FVector from{};
    unsigned window=(std::min)(3u,unsigned(dt/4500));
    if(window==3 && !x.close) {
        from=pt;
        x.close=true;
    }
    if(dt>52000)return End(false,"no release");
    const bool watch=window==2 || (host?window==0:window==1);
    auto view=AC::WalkerViewParts(a,AC::WalkerGazeController(a),true);
    auto rot=coop::director::LookAt(E::GetCameraLocation(),view.boundsRead?view.origin:pt);
    if(!watch)rot.Yaw+=180.f;
    E::SetControlRotation(E::GetController(me),rot);
    if(!log)return;
    bool in=view.InView();
    if(dt%4500>1900 && dt%4500<3100 && x.id!=window+1){
        x.id=window+1;
        auto tag=std::wstring(L"b11-gaze-")+std::to_wstring(window);
        harness::screenshot::Capture(tag.c_str());
        UE_LOGI("[B11X] gaze w=%u f=%d render=%d distance=%.0f",window,view.inFrustum,view.rendered,Dist(E::GetCameraLocation(),pt));
    }
    bool looking=AC::ReadWalkerLooking(a);
    uint8_t target=host?walker_target::TargetOf(a):255;
    if(!host)walker_state_client::RowOf(ue_wrap::prop::GetInteractableKeyString(a),target,looking);
    UE_LOGI("[B11X] gaze w=%u target=%d watch=%d view=%d looking=%d pos=%.0f,%.0f,%.0f reads=%u",window,target,watch,in,looking,pt.X,pt.Y,pt.Z,walker_gaze_host::AnsweredReads());
    if(window==3 && !in && !looking && Dist(pt,from)>50.f){
        UE_LOGI("[B11X] gaze released moved=%.0f mask=%u guest=%u",Dist(pt,from),x.hits,x.seen);
        if(host && !DC::SeenHas("b11 moving"))return;
        if(!host)DC::Say("b11 moving");
        if(host)E::DestroyActor(a);
        return End((x.hits&7)==7 && x.seen,"release");
    }
    if(window<3 && dt%4500>1600 && in==watch && looking){
        x.hits|=1u<<window;
        if(window==1 && target==0)++x.seen;
    }
}
