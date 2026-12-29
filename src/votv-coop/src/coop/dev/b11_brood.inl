std::vector<void*> Exact(const wchar_t* cls) {
    std::vector<void*> out;
    void* world=ue_wrap::world_identity::CurrentWorld();
    void* c=OI::ClassByName(cls);
    if(!world || !c)return out;
    OI::ForEachInstance(c,[](void* ctx,void* a,int32_t){
        if(a)static_cast<std::vector<void*>*>(ctx)->push_back(a);
    },&out);
    std::erase_if(out,[&](void* a){return !R::IsLive(a) || R::ClassOf(a)!=c ||
        R::NameStartsWith(R::NameOf(a),L"Default__") || ue_wrap::world_identity::WorldOf(a)!=world;});
    return out;
}
std::string Ids(const std::vector<void*>& actors) {
    std::vector<unsigned> ids;
    for(void* a:actors)ids.push_back(EL::Registry::Get().EidForActor(a));
    std::sort(ids.begin(),ids.end());
    std::string out;
    for(auto id:ids)out+=std::to_string(id)+",";
    return out;
}
void Brood(bool host,void* me,uint64_t dt,bool log){
    constexpr auto egg=L"eggyWolfgang_C", parent=L"parentWolfgang_C", head=L"centipedeHead_C", pup=L"wolfgangJr_C";
    if(!x.phase){
        UE_LOGI("[B11X] before egg=%zu parent=%zu head=%zu jr=%zu pool=%zu",Exact(egg).size(),Exact(parent).size(),Exact(head).size(),Exact(pup).size(),Exact(L"poolwalker_C").size());
        x.index=(unsigned)Exact(parent).size();
        if(!host)DC::Say("b11 hatch ready");
        else Noon();
        x.Step(1);
        return;
    }
    if(x.phase==1 && host){
        if(!DC::SeenHas("b11 hatch ready"))return;
        auto* a=spawn_npc::SpawnAt(egg,{0,0,0});
        int off=a?R::FindPropertyOffset(R::ClassOf(a),L"a"):-1;
        if(off<0)return End(false,"egg timer");
        float delay=1.f;
        std::memcpy(static_cast<uint8_t*>(a)+off,&delay,sizeof delay);
        x.npc.Set(a);
        x.Step(2);
        return;
    }
    if(x.phase==2 && host){
        if(Exact(parent).size()!=x.index+1 || !Exact(egg).empty()){
            if(dt>8000)End(false,"hatch");
            return;
        }
        FVector pt{};
        if(!E::TryGetActorLocation(Puppet(),pt))return;
        pt.Y-=550;
        UE_LOGI("[B11X] hatch egg=0 parent=%zu",Exact(parent).size());
        if(!spawn_npc::SpawnAt(head,pt))return End(false,"head spawn");
        DC::Say("b11 hatched");
        x.Step(3);
        return;
    }
    if(!host && x.phase==1){
        auto* a=FindMirror(head);
        if(!a && !DC::SeenHas("b11 hatched"))return;
        x.Step(3);
        return;
    }
    if(!host && x.phase==3)if(auto* a=FindMirror(head))Look(me,a,log);
    if(x.phase!=3 || !log)return;
    auto heads=Exact(head),kids=Exact(pup);
    auto ids=Ids(kids);
    UE_LOGI("[B11X] brood head=%zu ids=%s pups=%zu ids=%s parent=%zu",heads.size(),Ids(heads).c_str(),kids.size(),ids.c_str(),Exact(parent).size());
    if(heads.size()==1 && kids.size()==8 && !ids.starts_with("0,") && !Ids(heads).starts_with("0,"))++x.seen;
    else x.seen=0;
    if(dt>7000 || x.seen>=4){
        if(!host)harness::screenshot::Capture(L"b11-brood");
        End(x.seen>=4,"brood count");
    }
}
