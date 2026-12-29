namespace HI=coop::hand_item;
constexpr auto heldPath=L"/Game/objects/prop_erieHold.prop_erieHold_C";
bool EquipErie(void* me,bool off){
    namespace I=ue_wrap::inventory_item;
    void* fn=R::FindDispatchFunctionCached(R::ClassOf(me),off?L"better_holdItem_offhand":L"better_holdItem_mainhand");
    ue_wrap::ParamFrame f(fn);
    const int offset=fn?R::FindParamOffset(fn,L"data"):-1;
    if(!f.valid() || offset<0 || !I::Resolve() || I::Stride()<=0 || offset+I::Stride()>R::FunctionFrameSize(fn))return false;
    I::Item item;
    item.classPath=heldPath;
    item.amount=1;
    item.name=L"erieHold";
    item.xform[3]=item.xform[7]=item.xform[8]=item.xform[9]=1.f;
    return I::Write(static_cast<uint8_t*>(f.data())+offset,item) && ue_wrap::Call(me,f);
}
size_t LiveEries(){
    return Exact(L"eriePlushLive_C").size()+Exact(L"eriePlushLive_good_C").size()+Exact(L"eriePlushLive_evil_C").size();
}
// Test rig only. Gather through the join path, without writing the loaded slot.
bool CaptureHands(const wchar_t* stage){
    if(Setting()!="field" && Setting()!="replay")return true;
    if(!::GetEnvironmentVariableA("VOTVCOOP_CAN_DIR",nullptr,0))return false;
    std::wstring folder=std::wstring(L"B11Hands_")+stage+L"_"+std::to_wstring(::GetCurrentProcessId());
    std::wstring area;
    bool ok=ue_wrap::save_capture::CaptureLiveWorldToFolder(folder,area);
    UE_LOGI("[B11X] hand save=%ls ok=%d",folder.c_str(),ok);
    return ok;
}
void Hands(bool host,void* me,uint64_t dt,bool){
    bool off=x.index>=5;
    auto hand=off?HI::Hand::Off:HI::Hand::Main;
    const uint8_t peer=host?1:0;
    const auto key=std::to_string(x.index)+"#";
    if(!x.phase){
        auto* cls=ue_wrap::asset_load::LoadObjectByPath(heldPath);
        UE_LOGI("[B11X] hands class=%p live=%zu",cls,LiveEries());
        if(!cls)return End(false,"hold class");
        DC::Say(host?"b11 hands H":"b11 hands C");
        x.Step(1);return;
    }
    if(x.phase==1){
        if(!DC::SeenHas(host?"b11 hands C":"b11 hands H") || dt<800)return;
        const bool ran=EquipErie(me,off);
        UE_LOGI("[B11X] equip cycle=%u off=%d call=%d",x.index,off,ran);
        x.Step(2);return;
    }
    void* copy=HI::mirror::Live(hand,peer);
    void* own=Obj(me,off?L"holdingActor_offhand":L"holdingActor_main");
    auto live=LiveEries();
    if(live)x.close=true;
    if(x.phase==2 && dt>1600 && (copy || dt>6200)){
        void* parent=nullptr;
        bool attached=copy && E::GetAttachParentActor(copy,parent) && parent;
        bool ignored=false;
        if(copy) {
            ue_wrap::ParamFrame f(R::FindDispatchFunctionCached(R::ClassOf(copy),L"ignoreSave"));
            ignored=f.valid() && ue_wrap::Call(copy,f) && f.Get<bool>(L"ignoreSave");
        }
        auto count=Exact(L"prop_erieHold_C").size();
        bool ok=attached && ignored && own && R::ClassNameOf(own)==L"prop_erieHold_C" && count==2 && !x.close;
        UE_LOGI("[B11X] hand cycle=%u off=%d own=%p mirror=%p attached=%d ignoreSave=%d count=%zu live=%zu ok=%d",x.index,off,own,copy,attached,ignored,count,live,ok);
        if(host && (x.index==4 || x.index==9))ok=CaptureHands(off?L"off":L"main") && ok;
        if(ok)++x.seen;
        DC::Say((host?"b11 on H":"b11 on C")+key);
        x.Step(3);return;
    }
    if(x.phase==3 && DC::SeenHas((host?"b11 on C":"b11 on H")+key)){
        if(own && R::ClassNameOf(own)==L"prop_erieHold_C")E::DestroyActor(own);
        x.Step(4);return;
    }
    if(x.phase==4 && dt>1200 && ((!own && !copy) || dt>5000)){
        auto count=Exact(L"prop_erieHold_C").size();
        UE_LOGI("[B11X] clear cycle=%u count=%zu live=%zu",x.index,count,live);
        if(!count && !live && !copy && !own && (!host || x.index!=9 || CaptureHands(L"empty")))++x.hits;
        DC::Say((host?"b11 clear H":"b11 clear C")+key);
        x.Step(5);
        return;
    }
    if(x.phase==5 && DC::SeenHas((host?"b11 clear C":"b11 clear H")+key)){
        if(++x.index==10)return End(x.hits==10 && x.seen==10 && !x.close,"hands");
        x.Step(1);
    }
}
