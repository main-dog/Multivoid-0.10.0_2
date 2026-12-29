// One keyed toy. Let the game choose the food, accelerate only the
// probability of the final morph, and route all three contacts from the guest.
void Quest(bool host,void*,uint64_t dt,bool log){
    static const wchar_t* const kinds[]={L"prop_eriePlush_C",L"prop_notebook_paper_C",L"prop_pencil_C",L"prop_food_C"};
    static ue_wrap::CachedObjRef toy;
    static size_t baseline=0;
    static FVector base{};
    if(!x.phase){
        if(host && (!Puppet() || !E::TryGetActorLocation(Puppet(),base)))return;
        if(host && !DC::SeenHas("b11 plush ready"))return;
        if(host)Noon();
        base.X+=220;
        baseline=Exact(kinds[0]).size();
        UE_LOGI("[B11X] quest baseline=%zu live=%zu",baseline,LiveEries());
        if(host){
            void* t=spawn_npc::SpawnAt(kinds[0],base);
            if(!t)return End(false,"plush");
            toy.Set(t);
        }else DC::Say("b11 plush ready");
        x.Step(1);return;
    }
    auto* t=toy.Get();
    if(host && t && log){
        UE_LOGI("[B11X] quest stage=%u paper=%d pencil=%d live=%zu",x.phase,Flag(t,L"haspaper"),Flag(t,L"haspencil"),LiveEries());
    }
    if(x.phase<=3){
        if(dt>26000)return End(false,"contact timeout");
        std::string key="b11 quest "+std::to_string(x.phase)+" ";
        if(host){
            if(!t)return End(false,"lost plush");
            if(!x.shot && dt>2000){
                FVector pt{};
                if(!E::TryGetActorLocation(t,pt))return;
                pt.Y+=90.f;
                pt.Z+=20.f;
                void* prop=nullptr;
                if(x.phase<3)prop=spawn_npc::SpawnAt(kinds[x.phase],pt);
                else{
                    auto* c=R::ClassOf(t);
                    int off=R::FindPropertyOffset(c,L"food");
                    int full=R::FindPropertyOffset(c,L"fullness");
                    if(off<0 || full<0)return End(false,"food fields");
                    auto food=*reinterpret_cast<R::FName*>(static_cast<uint8_t*>(t)+off);
                    if(R::ToString(food)==L"None")return;
                    *reinterpret_cast<float*>(static_cast<uint8_t*>(t)+full)=1.f;
                    prop=E::BeginDeferredSpawn(OI::ClassByName(kinds[3]),pt,{});
                    if(!prop || !ue_wrap::prop::WritePropName(prop,food) || !E::FinishDeferredSpawn(prop,pt,{}))return End(false,"food spawn");
                    UE_LOGI("[B11X] quest request=%ls food=%ls",R::ToString(food).c_str(),ue_wrap::prop::GetPropNameString(prop).c_str());
                }
                if(!prop)return End(false,"prop spawn");
                x.npc.Set(prop);x.shot=true;
            }
            if(x.shot && !x.close && dt>2900 && x.npc.Get()){
                auto& reg=EL::Registry::Get();
                auto id=reg.EidForActor(x.npc.Get()), tid=reg.EidForActor(t);
                if(id==EL::kInvalidId || tid==EL::kInvalidId)return;
                DC::Say(key+std::to_string(tid)+" "+std::to_string(id));
                UE_LOGI("[B11X] quest stage=%u toy=%u other=%u",x.phase,tid,id);
                x.close=true;
            }
            if(x.close && DC::SeenHas("b11 struck "+std::to_string(x.phase))){
                x.shot=x.close=false;
                x.Step(x.phase+1);
            }
        }else{
            std::string msg;
            if(!DC::SeenRestOf(key,&msg) || dt<1500)return;
            unsigned tid=0,id=0;
            if(sscanf_s(msg.c_str(),"%u %u",&tid,&id)!=2)return;
            void* other=nullptr;
            for(auto* a:Exact(kinds[0]))if(EL::Registry::Get().EidForActor(a)==tid)toy.Set(a);
            for(auto* a:Exact(kinds[x.phase]))if(EL::Registry::Get().EidForActor(a)==id)other=a;
            if(!toy.Get() || !other)return;
            bool sent=erie_drill::QuestContact(toy.Get(),other);
            UE_LOGI("[B11X] quest client stage=%u toy=%u other=%u contact=%d",x.phase,tid,id,sent);
            DC::Say("b11 struck "+std::to_string(x.phase));
            x.Step(x.phase+1);
        }
        return;
    }
    if(!log)return;
    auto live=LiveEries(),plush=Exact(kinds[0]).size(),rise=Exact(L"erieRise_C").size();
    UE_LOGI("[B11X] quest stage=%u plush=%zu live=%zu rise=%zu drag=%zu chop=%zu",x.phase,plush,live,rise,Exact(L"erieDrag_C").size(),Exact(L"erieChop_C").size());
    if(x.phase==4){
        if(dt<9000 || (dt<52000 && (live!=1 || plush!=baseline)))return;
        if(live!=1 || plush!=baseline)return End(false,"first morph");
        if(!host)DC::Say("b11 plush morphed");
        else if(!DC::SeenHas("b11 plush morphed")){
            if(dt>60000)return End(false,"guest morph");
            return;
        }
        ++x.hits;
        if(host){
            int h=0,m=0,d=1;float sun=0;
            if(set_clock::ReadCurrent(h,m,d,sun))set_clock::SetClock(d,0,1);
            base.X+=400;
            auto* hole=spawn_npc::SpawnAt(L"dirthole_C",base);
            auto* p=spawn_npc::SpawnAt(kinds[0],base);
            if(!hole || !p)return End(false,"burial spawn");
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(hole),L"processBuriedItem"));
            bool ran=f.valid() && f.Set<void*>(L"actor",p) && ue_wrap::Call(hole,f);
            bool consumed=ran && f.Get<bool>(L"return");
            UE_LOGI("[B11X] burial ran=%d consume=%d",ran,consumed);
            if(consumed && R::IsLive(p))E::DestroyActor(p);
            base.Y-=400;
            spawn_npc::SpawnAt(L"erieChop_C",base);
            base.Y-=400;
            spawn_npc::SpawnAt(L"erieDrag_C",base);
        }
        x.Step(5);return;
    }
    if(host && rise){
        int h=0,m=0,d=1;float sun=0;
        if(set_clock::ReadCurrent(h,m,d,sun) && h!=0)set_clock::SetClock(d,0,1);
        x.seen=1;
    }
    if(live==4)x.close=true;
    if(dt>105000 || (dt>25000 && plush==baseline+1 && x.close && !rise))
        End(x.hits && x.close && live==4 && plush==baseline+1 && (!host || x.seen) && !rise,"quest and forms");
}
