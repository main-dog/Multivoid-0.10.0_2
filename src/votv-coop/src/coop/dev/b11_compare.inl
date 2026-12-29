// Opt-in comparison of the unnetworked game with the same LAN setup.
// Only the source drives staged placements. Never write guest NPC presentation.
void DescribeScene(void* a){
    auto* mesh=Obj(a,L"Mesh");
    auto* asset=Obj(mesh,L"SkeletalMesh");
    FVector p{},mid{},ext{};
    E::TryGetActorLocation(a,p);
    E::GetActorBounds(a,false,mid,ext);
    auto eye=E::GetCameraLocation();
    UE_LOGI("[B11V] %ls asset=%ls actorRender=%d pos=%.0f,%.0f,%.0f eye=%.0f,%.0f,%.0f extent=%.0f,%.0f,%.0f",
        R::ClassNameOf(a).c_str(),asset?R::ToString(R::NameOf(asset)).c_str():L"none",Rendered(a),
        p.X,p.Y,p.Z,eye.X,eye.Y,eye.Z,ext.X,ext.Y,ext.Z);
}
void DescribeMaterial(void* mesh){
    if(!mesh)return;
    ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(mesh),L"GetMaterial"));
    if(!f.valid() || !f.Set<int32_t>(L"ElementIndex",0) || !ue_wrap::Call(mesh,f))return;
    void* m=f.Get<void*>(L"ReturnValue");
    if(!m || !R::IsLive(m))return;
    auto* parent=Obj(m,L"Parent");
    UE_LOGI("[B11V] mesh=%ls material=%ls parent=%ls recent=%d",
        R::ToString(R::NameOf(mesh)).c_str(),R::ToString(R::NameOf(m)).c_str(),
        parent?R::ToString(R::NameOf(parent)).c_str():L"none",Rendered(mesh));
}
void PoolComponents(void* a){
    for(auto kind:{L"SkeletalMeshComponent",L"StaticMeshComponent",L"ParticleSystemComponent",L"DecalComponent",L"AudioComponent"}){
        auto* cls=OI::ClassByName(kind);
        if(!cls)continue;
        OI::ForEachInstance(cls,[](void* actor,void* p,int32_t){
            if(R::OuterOf(p)!=actor)return;
            auto* asset=Obj(p,L"SkeletalMesh");
            if(R::ClassNameOf(p)==L"StaticMeshComponent")DescribeMaterial(p);
            if(!asset)asset=Obj(p,L"StaticMesh");
            if(!asset)asset=Obj(p,L"Template");
            UE_LOGI("[B11V] pool component=%ls name=%ls asset=%ls visible=%d hidden=%d",
                R::ClassNameOf(p).c_str(),R::ToString(R::NameOf(p)).c_str(),
                asset?R::ToString(R::NameOf(asset)).c_str():L"none",Flag(p,L"bVisible",true),Flag(p,L"bHiddenInGame"));
        },a);
    }
}
void Compare(bool solo,bool source){
    static ue_wrap::CachedObjRef camera;
    const bool pool=x.index==2;
    static const wchar_t* kinds[]={L"npc_krampus_C",L"insomniac_C",L"poolwalker_C"};
    void* me=players::Registry::Get().Local();
    if(!me && solo && !pool){
        for(auto* p:Exact(L"mainPlayer_C"))if(E::GetController(p)){me=p;break;}
    }
    if(!pool && (!me || !E::GetController(me)))return;
    auto now=net::NowMs();
    if(!x.start){
        x.start=now;
        UE_LOGI("[B11V] start solo=%d source=%d",solo,source);
        x.Step(1);
        return;
    }
    auto dt=now-x.since;
    if(now-x.start>110000)return End(false,"scene timeout");
    bool log=now>x.log+800;
    if(log)x.log=now;
    if(x.phase==1){
        if(dt<6500)return;
        if(source){int h=0,m=0,d=1;float sun=0;if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,23,30);}
        E::TeleportTo(me,{source&&!solo?-37582.f:-37752.f,69900,6450},{0,-90,0});
        E::SetControlRotation(E::GetController(me),{0,-90,0});

        x.Step(2);return;
    }
    const auto cls=kinds[x.index];
    const auto key=std::to_string(x.index);
    if(!pool){
        V::Write(V::Field::Health,100);
        V::Write(V::Field::Sleep,x.index==1?10.f:80.f);
    }
    FVector eye{};
    FVector base{-37752,69430,6420};
    if(x.phase==2){
        if(!source && !x.index && !x.shot && dt>=2400){
            DC::Say("b11 visual ready");
            x.shot=true;
        }
        if(dt<(x.index?3000u:2500u) || (source && !solo && !DC::SeenHas("b11 visual ready")))return;
        if(source && x.index){
            int h=0,m=0,d=1;float sun=0;
            if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,12,30);
        }
        if(pool)StreamPool();
        else if(source){
            // The reference has no npc_sync hooks or DevSpawnRefs.
            auto* a=solo?E::SpawnActor(R::FindClass(cls),base):spawn_npc::SpawnAt(cls,base);
            if(!a)return End(false,"spawn");
            x.npc.Set(a);
            if(x.index==1){
                int off=R::FindPropertyOffset(R::ClassOf(a),L"engage");
                if(off>=0)*reinterpret_cast<float*>(static_cast<uint8_t*>(a)+off)=5.f;
            }
            if(!solo)DC::Say("b11 visual eid "+key+" "+std::to_string(EL::Registry::Get().EidForActor(a)));
        }
        x.Step(3);return;
    }
    if(x.phase==3){
        if(pool){
            // The streamed level takes the view from the pawn at begin play.
            // Don't start the clock while we're still looking down the road.
            if(solo && E::IsGamePaused()){
                UE_LOGI("[B11V] reference tile paused, resume=%d",E::SetGamePaused(false));
            }
            if(dt<1500 || (dt<25000 && E::GetCameraLocation().Z>3000))return;
            x.npc.Set(poolwalker_pose::LocalPlacement());
        }
        else if(!source){
            std::string id;
            if(!DC::SeenRestOf("b11 visual eid "+key+" ",&id))return;
            auto* n=EL::NpcMirrors().Get(std::strtoul(id.c_str(),nullptr,10));
            if(n)x.npc.Set(n->LiveActor());
        }
        if(!x.npc.Get()){
            if(dt>18000)return End(false,"actor missing");
            return;
        }
        if(pool){
            DescribeScene(x.npc.Get());
            PoolComponents(x.npc.Get());
            // The streamed tile can unpossess the original pawn. Use the
            // active local controller and a separate camera for this scene.
            if(!E::TryGetActorLocation(x.npc.Get(),eye))return End(false,"placement");
            eye.X+=1400;
            eye.Z+=220;
            camera.Set(E::SpawnActor(R::FindClass(L"CameraActor"),eye));
            if(!camera.Get())return End(false,"camera spawn");
        }
        x.seen=0;
        x.Step(4);return;
    }
    auto* a=x.npc.Get();
    if(!a){
        if(x.index!=1 || x.seen<6)return End(false,"retired");
        UE_LOGI("[B11V] Insomniac retired after %u captures",x.seen);
        if(!source)DC::Say("b11 visual done "+key);
        x.npc.Reset();
        ++x.index;x.Step(2);return;
    }
    if(source && !pool){
        if(!x.index && dt>3000)base.Y+=265;
        if(x.index==1 && dt>7100)base.Y-=900;
        E::SetActorLocation(a,base);
        E::SetActorRotation(a,{0,90,0});
    }
    if(pool){
        auto* pc=ue_wrap::ambient_creature::WalkerGazeController(a);
        auto* cam=camera.Get();
        FVector target{};
        if(!pc || !cam || !E::TryGetActorLocation(a,target))return End(false,"pool view");
        // In the pool both peers follow the live character. Never teleport
        // it away from its level or change the native retirement conditions.
        eye=target;
        // Up close the native actor retired before even the first
        // exposure in both solo and LAN. Observe from farther back.
        eye.X+=dt<2050?1400.f:1000.f;
        eye.Z+=220;
        E::SetActorLocation(cam,eye);
        target.Z+=35;
        E::SetActorRotation(cam,coop::director::LookAt(eye,target));
        if(!E::SetViewTargetWithBlend(pc,cam,0.f))return End(false,"view target");
        if(!x.seen && Dist(E::GetCameraLocation(),eye)>45){
            if(log)DescribeScene(a);
            x.Step(4);
            return;
        }
    }else Look(me,a,log);
    if(log && x.index==1)ReportAlpha(a);
    if(log)DescribeScene(a);
    static constexpr unsigned poolTimes[]={800,1550,2850,3550};
    if(x.seen<(x.index==1?6u:4u) && dt>=(pool?poolTimes[x.seen]:1200+x.seen*1650)){
        if(!pool)DescribeMaterial(Obj(a,L"Mesh"));
        if(pool){
            if(Dist(E::GetCameraLocation(),eye)>45 || (x.seen<2)!=(dt<2050)){
                DescribeScene(a);
                return End(false,"pool framing");
            }
            PoolComponents(a);
            auto rot=E::GetCameraRotation();
            UE_LOGI("[B11V] camera pitch=%.1f yaw=%.1f",rot.Pitch,rot.Yaw);
        }
        DescribeScene(a);
        auto tag=std::wstring(L"b11-")+(solo?L"solo-":L"pair-")+cls+L"-"+std::to_wstring(x.seen++);
        harness::screenshot::Capture(tag.c_str());
    }
    if(dt<(pool?4050u:x.index==1?10500u:7100u))return;
    if(x.seen<(x.index==1?6u:4u))return End(false,"missed capture");
    if(!solo && source && !DC::SeenHas("b11 visual done "+key)){
        if(dt<14000)return;
        return End(false,"guest did not finish");
    }
    if(!source)DC::Say("b11 visual done "+key);
    if(pool){
        UE_LOGI("[B11V] pool applied=%llu",poolwalker_pose::applied);
        if(!source && poolwalker_pose::applied<10)return End(false,"no pool pose");
        return End(true,"captures");
    }
    if(source)E::DestroyActor(a);
    x.npc.Reset();
    ++x.index;x.Step(2);
}
