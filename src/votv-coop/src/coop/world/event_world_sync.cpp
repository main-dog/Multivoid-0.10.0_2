// coop/world/event_world_sync.cpp -- see coop/world/event_world_sync.h. What each graph does, from the 0.10.0 bytecode:
//   newsky_C.tp: setEvent; earthTP_in; 20 s; light_blackhole and skyVisibility on; 6 s; a mail; 60 s; earthTP_out; 20 s; unless
//     the permanent-black-hole rule holds, both hidden, setEvent(false), two more mails. Each delay is one latent action.
//   arirShipAppear_C.appear(dir): setEvent, `visible`, the radar point, the fade timeline; its tick hides it 1 s after the
//     local camera sees it or the sun is up.
//   lakeglow_C.setActive: mist, loop, splash, light and beam follow `isActive` (written by ticker_lakeMonsterT).
//   radiotowerPoof_C: hides the level's radio tower once the local camera has not seen it, then shows it and dies likewise.
//   analogDScreenTest_C: redPhoneEventTimer rolls 2.5 % and startRinging rings every 3.5 s until the local camera comes
//     within 350 of the panel (tryRinging).
//   lockerCorpse_C: begin play traces a blood decal and sprays 25 rounds of gibs.
//   locker_C.open: with `head` set mints a lockerguy_C; ticker_lockerHead sets `head` (8 %) and mints a lockerCorpse_C (1 %).
//   event_fleshRain_C: after 5 s mints a prop_garbageClump_C every 0.2 s around player 0's camera.
//   midasUfoTest_C: setActive(true) (ufo_midas, through its trigger's runTrigger) shows it and zeroes `a`; its tick advances `a`
//     along the spline and ends in setActive(false) at 1.

#include "coop/world/event_world_sync.h"

#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/players_registry.h"
#include "coop/session/net_pump.h"
#include "coop/session/world_load_episode.h"
#include "coop/world/spawn_authority.h"
#include "coop/world/weather_blackfog.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/core/ufunction_hook.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/skysphere.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::event_world_sync {
namespace {

namespace E = ue_wrap::engine;
namespace P = ue_wrap::profile;
namespace R = ue_wrap::reflection;
namespace SG = ue_wrap::script_gate;
namespace UH = ue_wrap::ufunction_hook;
namespace SKY = ue_wrap::skysphere;
using Clock = std::chrono::steady_clock;

UE_FACT_FN(kRowLakeSetActive, "event_world_sync", L"lakeglow_C", L"setActive", Declared);
UE_FACT_FN(kRowShipAppear, "event_world_sync", L"arirShipAppear_C", L"appear", Declared);
UE_FACT_FN(kRowRadioShip, "event_world_sync", L"arirShip_tower_C", L"appear", Declared);
UE_FACT_FN(kRowLiftCloak, "event_world_sync", L"trigger_agrav_C", L"cloak", Declared);
constexpr int kTagLiftCloak = 0x45575342;
int g_liftDirection = -1;
constexpr int kTagRadioShip = 0x45575341;
bool g_applyingRadioShip = false;
UE_FACT_FN(kRowPoofBeginPlay, "event_world_sync", L"radiotowerPoof_C", L"ReceiveBeginPlay", Declared);
UE_FACT_FN(kRowRainBeginPlay, "event_world_sync", L"event_fleshRain_C", L"ReceiveBeginPlay", Declared);
UE_FACT_FN(kRowStartRinging, "event_world_sync", L"analogDScreenTest_C", L"startRinging", Declared);
UE_FACT_FN(kRowCorpseBeginPlay, "event_world_sync", L"lockerCorpse_C", L"ReceiveBeginPlay", Declared);
UE_FACT_FN(kRowMidasSetActive, "event_world_sync", L"midasUfoTest_C", L"setActive", Declared);
UE_FACT_FN(kRowLockerTicker, "event_world_sync", L"mainGamemode_C", L"ticker_lockerHead", Declared);
UE_FACT_FN(kRowFridge, "event_world_sync", L"fridgeGlow_C", L"startKnocking", Declared);
UE_FACT_FN(kRowQuiet, "event_world_sync", L"fridgeGlow_C", L"knockObscurity", Declared);
constexpr int kTagFridge = 0x45575338, kTagQuiet = 0x45575339;
bool g_applyingKnock = false;
UE_FACT_FN(kRowPlaySound2D, "event_world_sync", L"GameplayStatics", L"PlaySound2D", Declared);
UE_FACT_FN(kRowBeginDeferred, "event_world_sync", L"GameplayStatics", L"BeginDeferredActorSpawnFromClass", Declared);
constexpr int kTagLake = 0x45575330, kTagShip = 0x45575331, kTagPoof = 0x45575332, kTagRain = 0x45575333,
              kTagRing = 0x45575334, kTagLocker = 0x45575335, kTagCorpse = 0x45575336, kTagMidas = 0x45575337;  // 'EWS0'...

constexpr const wchar_t* kSoundIn = L"/Game/audio/effects/earthTP_in.earthTP_in";
constexpr const wchar_t* kSoundOut = L"/Game/audio/effects/earthTP_out.earthTP_out";
constexpr const wchar_t* kPoofPath = L"/Game/objects/misc/radiotowerPoof.radiotowerPoof_C";
constexpr const wchar_t* kCorpsePath = L"/Game/objects/misc/lockerCorpse.lockerCorpse_C";
constexpr const wchar_t* kRainPath = L"/Game/objects/event_fleshRain.event_fleshRain_C";
constexpr long long kHoldMs = 30000;     // how long a cue waits for its target
constexpr long long kMeatRainHoldMs = 60000; // meat rain waits until post-snapshot load tail quiesces
constexpr float kLockerReach = 250.f;    // how far a client's locker may stand from the host's and still be it

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_watched = false;
std::atomic<unsigned> g_sent{0};

// HOST: the last state sent of the two lasting flags, so each edge is sent once; the lockers announced.
bool g_lakeSent = false, g_shipSent = false;
std::vector<std::pair<void*, int32_t>> g_headSent;
bool g_soundHooked = false, g_soundArmed = false;
void* g_soundFn = nullptr;
int32_t g_offSound = -1;

// CLIENT: cues waiting for their target, the meat-rain refusal, and the spawn of our own that it must let through.
struct Pending { uint32_t id; float x, y, z; Clock::time_point since; };
std::vector<Pending> g_pending;
bool g_rainHooked = false, g_rainArmed = false, g_ownSpawn = false, g_rainNameReady = false;
void* g_rainFn = nullptr;
int32_t g_offActorClass = -1;
R::FName g_rainName{};
uint64_t g_rainRefused = 0;

coop::net::Session* Host() {
    auto* s = g_session.load(std::memory_order_acquire);
    return (s && s->role() == coop::net::Role::Host) ? s : nullptr;
}

bool ReadFlag(void* obj, const wchar_t* name) {
    int32_t off = -1;
    uint8_t mask = 0;
    return obj && R::FindBoolProperty(R::ClassOf(obj), name, off, mask) && off >= 0 &&
           (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
}

bool WriteFlag(void* obj, const wchar_t* name, bool on) {
    int32_t off = -1;
    uint8_t mask = 0;
    if (!obj || !R::FindBoolProperty(R::ClassOf(obj), name, off, mask) || off < 0) return false;
    uint8_t* b = static_cast<uint8_t*>(obj) + off;
    *b = on ? static_cast<uint8_t>(*b | mask) : static_cast<uint8_t>(*b & ~mask);
    return true;
}

// The first live instance of `cls` (an exact class name) that is no class default object, or null.
void* LiveInstance(const wchar_t* cls) {
    for (void* obj : R::FindObjectsByClass(cls))
        if (obj && R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__")) return obj;
    return nullptr;
}

bool CallVerb(void* obj, const wchar_t* fnName, const wchar_t* boolArg = nullptr, bool value = false) {
    void* fn = obj ? R::FindDispatchFunctionCached(R::ClassOf(obj), fnName) : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid() || (boolArg && !f.Set<bool>(boolArg, value))) return false;
    return ue_wrap::Call(obj, f);
}

// ---- HOST ----------------------------------------------------------------------------------------------------------

bool SendCue(coop::net::Session* s, uint32_t id, float x, float y, float z, int onlySlot = -1) {
    if (!s->connected()) return false;
    coop::net::EventCuePayload p{};
    p.cueId = id;
    p.x = x;
    p.y = y;
    p.z = z;
    const bool ok = onlySlot >= 0 ? s->SendReliableToSlot(onlySlot, coop::net::ReliableKind::EventCue, &p, sizeof(p))
                                  : s->SendReliable(coop::net::ReliableKind::EventCue, &p, sizeof(p));
    g_sent.fetch_add(1, std::memory_order_relaxed);
    return ok;
}

// A float member of `obj`, or `fallback`; and a write of one.
float ReadFloat(void* obj, const wchar_t* name, float fallback) {
    const int32_t off = obj ? R::FindPropertyOffset(R::ClassOf(obj), name) : -1;
    float v = fallback;
    if (off >= 0) std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return v;
}

bool WriteFloat(void* obj, const wchar_t* name, float v) {
    const int32_t off = obj ? R::FindPropertyOffset(R::ClassOf(obj), name) : -1;
    if (off < 0) return false;
    std::memcpy(static_cast<uint8_t*>(obj) + off, &v, sizeof(v));
    return true;
}

// The actor's place, or the origin.
ue_wrap::FVector PlaceOf(void* actor) {
    ue_wrap::FVector at{};
    if (actor) E::TryGetActorLocation(actor, at);
    return at;
}

void OnLakePost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object || !R::IsLive(call.object)) return;
    const bool on = ReadFlag(call.object, L"isActive");
    if (on == g_lakeSent) return;
    g_lakeSent = on;
    const bool sent = SendCue(s, on ? kCueLakeOn : kCueLakeOff, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: the lake glow is %s on the host -- cue %s", on ? "lit" : "out", sent ? "sent" : "recorded only, no peer");
}

SG::Verdict BeforeRadioShip(const SG::Call&) {
    auto* s = g_session.load();
    if (!g_applyingRadioShip && s && s->running() && s->role() == coop::net::Role::Client) {
        UE_LOGI("event_world: radio ship local roll refused");
        return SG::Verdict::Cancel;
    }
    return SG::Verdict::Run;
}

void SendRadioShip(coop::net::Session* s, void* ship, int slot = -1) {
    if (!ship || !R::IsLive(ship)) return;
    const bool visible = ReadFlag(ship,L"Visible"), used = ReadFlag(ship,L"used");
    const bool sent = SendCue(s,kCueRadioShip,visible ? 1.f : 0.f,used ? 1.f : 0.f,0.f,slot);
    UE_LOGI("event_world: radio ship visible=%d used=%d slot=%d sent=%d",visible,used,slot,sent);
}

void AfterRadioShip(const SG::Call& call) {
    if (auto* s = Host()) SendRadioShip(s,call.object);
}

// The level trigger owns both ship lights and the hover cue. runTrigger
// would pick and accelerate another set of props on the guest.
void* ShipComponent(void* ship, const wchar_t* field, const wchar_t* expected) {
    int32_t off = -1;
    std::wstring type;
    if (!ship || !R::PropertyOffsetAndClass(R::ClassOf(ship),field,off,type) ||
        type != L"ObjectProperty" || off < 0) return nullptr;
    void* component = nullptr;
    std::memcpy(&component,static_cast<const uint8_t*>(ship)+off,sizeof(component));
    if (!component || !R::IsLive(component) || R::ClassNameOf(component) != expected) return nullptr;
    return component;
}

ue_wrap::CachedObjRef g_liftLight, g_liftAudio;
void EndLiftEffects() {
    if (auto* light = g_liftLight.Get()) CallVerb(light,L"SetVisibility",L"bNewVisibility",false);
    if (auto* audio = g_liftAudio.Get()) CallVerb(audio,L"Stop");
    g_liftLight.Reset();
    g_liftAudio.Reset();
}

void ApplyLiftEffects(void* ship, bool show) {
    if (!show) {
        EndLiftEffects();
        return;
    }
    // cloak drives PointLight1. The steady light and the loop are separate
    // from that timeline. Only restore components that we enabled ourselves.
    auto* light = ShipComponent(ship,L"PointLight",L"PointLightComponent");
    if (light && !ReadFlag(light,L"bVisible") && CallVerb(light,L"SetVisibility",L"bNewVisibility",true))
        g_liftLight.Set(light);
    auto* audio = ShipComponent(ship,L"arirHover_Cue",L"AudioComponent");
    if (audio && !E::IsAudioComponentPlaying(audio) && E::PlayAudioComponent(audio))
        g_liftAudio.Set(audio);
    UE_LOGI("event_world: lift effects light=%d audio=%d",ReadFlag(light,L"bVisible"),
            audio && E::IsAudioComponentPlaying(audio));
}

void AfterLiftCloak(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.locals) return;
    const auto off = R::FindParamOffset(call.function,L"Forward");
    if (off < 0) return;
    const int forward = call.locals[off] != 0;
    if (g_liftDirection == forward) return;
    g_liftDirection = forward;
    const bool sent = SendCue(s,kCueLiftCloak,static_cast<float>(forward),0.f,0.f);
    UE_LOGI("event_world: lift cloak forward=%d sent=%d",forward,sent);
}

void OnShipPost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object || !R::IsLive(call.object)) return;
    const bool on = ReadFlag(call.object, L"visible");
    if (on == g_shipSent) return;
    g_shipSent = on;
    const ue_wrap::FVector at = PlaceOf(call.object);
    const bool sent = SendCue(s, on ? kCueShipOn : kCueShipOff, at.X, at.Y, at.Z);
    UE_LOGI("event_world: the Day-13 ship tower is %s on the host -- cue %s", on ? "shown" : "hidden",
            sent ? "sent" : "recorded only, no peer");
}

void OnPoofPost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object) return;
    const bool sent = SendCue(s, kCuePoof, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: a radio-tower vanish began on the host -- cue %s", sent ? "sent" : "recorded only, no peer");
}

void OnRainPost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object) return;
    const bool sent = SendCue(s, kCueMeatRain, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: a meat rain began on the host -- cue %s", sent ? "sent" : "recorded only, no peer");
}

void OnCorpsePost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object) return;
    const ue_wrap::FVector at = PlaceOf(call.object);
    const bool sent = SendCue(s, kCueLockerCorpse, at.X, at.Y, at.Z);
    UE_LOGI("event_world: a locker's corpse began at (%.0f, %.0f, %.0f) on the host -- cue %s", at.X, at.Y, at.Z, sent ? "sent" : "recorded only, no peer");
}

// The Midas UFO was switched on or off: only an on is sent (the flyer's own tick ends it, here and on a client).
void OnMidasPost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object || !R::IsLive(call.object) || !ReadFlag(call.object, L"active")) return;
    const float progress = ReadFloat(call.object, L"a", 0.f);
    const bool sent = SendCue(s, kCueMidasUfo, progress, 0.f, 0.f);
    UE_LOGI("event_world: the Midas UFO took off on the host (progress %.3f) -- cue %s", progress, sent ? "sent" : "recorded only, no peer");
}

void OnRingPost(const SG::Call& call) {
    auto* s = Host();
    if (!s || !call.object) return;
    const bool sent = SendCue(s, kCueRing, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: the red phone began to ring on the host -- cue %s", sent ? "sent" : "recorded only, no peer");
}

// Every locker that holds a head and was not announced; with `onlySlot`, every one to that slot. A locker whose head is gone
// (opened) leaves the announced list, so a head set on it again is a new one.
void SendHeads(coop::net::Session* s, int onlySlot) {
    std::vector<std::pair<void*, int32_t>> still;
    for (void* locker : R::FindObjectsByClass(L"locker_C")) {
        if (!locker || !R::IsLive(locker) || !ReadFlag(locker, L"head")) continue;
        const int32_t idx = R::InternalIndexOf(locker);
        still.emplace_back(locker, idx);
        bool known = false;
        for (const auto& k : g_headSent) known = known || (k.first == locker && k.second == idx);
        if (known && onlySlot < 0) continue;
        const ue_wrap::FVector at = PlaceOf(locker);
        const bool sent = SendCue(s, kCueLockerHead, at.X, at.Y, at.Z, onlySlot);
        UE_LOGI("event_world: a locker at (%.0f, %.0f, %.0f) holds a head on the host -- cue %s", at.X, at.Y, at.Z,
                sent ? "sent" : "recorded only, no peer");
    }
    if (onlySlot < 0) g_headSent.swap(still);
}

void OnLockerTickerPost(const SG::Call&) {
    if (auto* s = Host()) SendHeads(s, -1);
}

SG::Verdict BeforeKnock(const SG::Call&) {
    auto* s = g_session.load();
    return !g_applyingKnock && s && s->running() && s->role() == coop::net::Role::Client
           ? SG::Verdict::Cancel : SG::Verdict::Run;
}

void AfterKnock(const SG::Call& call) {
    auto* s = Host();
    if (!s || !s->connected()) return;
    const auto id = call.tag == kTagFridge ? kCueFridge : kCueFridgeQuiet;
    const bool sent = SendCue(s, id, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: fridge cue=%u sent=%d", id, sent);
}

// The sound seam: newsky's own PlaySound2D of the two Black Hole Sun sounds, which no state carries. Only a call from the sky's
// own graph is looked at (a pointer compare), and then the sound's name.
SG::Verdict OnPlaySound2DPre(void* /*context*/, void* source, const uint8_t* parms) {
    auto* s = Host();
    if (!s || !source || !parms || g_offSound < 0 || source != SKY::Sky()) return SG::Verdict::Run;
    void* sound = *reinterpret_cast<void* const*>(parms + g_offSound);
    if (!sound) return SG::Verdict::Run;
    const R::FName& n = R::NameOf(sound);
    const bool in = R::NameEquals(n, L"earthTP_in");
    if (!in && !R::NameEquals(n, L"earthTP_out")) return SG::Verdict::Run;
    const bool sent = SendCue(s, in ? kCueTpIn : kCueTpOut, 0.f, 0.f, 0.f);
    UE_LOGI("event_world: the sky played the Black Hole Sun's '%s' sound -- cue %s", in ? "in" : "out",
            sent ? "sent" : "recorded only, no peer");
    return SG::Verdict::Run;
}

void ArmSoundSeam(bool want) {
    if (want && !g_soundHooked) {
        const ue_wrap::facts::Resolved fn = ue_wrap::facts::Resolve(kRowPlaySound2D);
        if (!fn || !UH::InstallPreHook(fn, &OnPlaySound2DPre, /*armed=*/false)) return;  // tried again at the next tick
        g_soundHooked = true;
        g_soundFn = fn.Fn();
        g_offSound = R::FindParamOffset(g_soundFn, L"Sound");
        if (g_offSound < 0) UE_LOGW("event_world: PlaySound2D has no `Sound` parameter by that name -- the Black Hole Sun's sounds are not sent");
    }
    if (g_soundHooked && g_offSound >= 0 && want != g_soundArmed) g_soundArmed = UH::SetArmed(g_soundFn, &OnPlaySound2DPre, want) ? want : g_soundArmed;
}

// ---- CLIENT --------------------------------------------------------------------------------------------------------

// The meat rain's roll sits in the day cycle's big graph, where it mints the actor by an EX_CallMath deferred spawn: refused at
// the native seam while a client's session runs, by the class the call names. Our own spawn of the host's rain passes.
SG::Verdict OnBeginDeferredPre(void* /*context*/, void* /*source*/, const uint8_t* parms) {
    if (g_ownSpawn || !parms || g_offActorClass < 0 || !g_rainNameReady) return SG::Verdict::Run;
    void* cls = *reinterpret_cast<void* const*>(parms + g_offActorClass);
    if (!cls) return SG::Verdict::Run;
    const R::FName& n = R::NameOf(cls);
    if (n.ComparisonIndex != g_rainName.ComparisonIndex || n.Number != g_rainName.Number) return SG::Verdict::Run;
    if ((++g_rainRefused & (g_rainRefused - 1)) == 0)
        UE_LOGI("event_world: a client's own meat-rain roll is refused -- the host's is the rain (refusal #%llu)",
                static_cast<unsigned long long>(g_rainRefused));
    return SG::Verdict::Cancel;
}

void ArmRainRefusal(bool want) {
    if (!g_rainNameReady && ue_wrap::fname_utils::Resolved()) {
        g_rainName = ue_wrap::fname_utils::StringToFName(L"event_fleshRain_C");
        g_rainNameReady = true;
    }
    if (want && !g_rainHooked) {
        const ue_wrap::facts::Resolved fn = ue_wrap::facts::Resolve(kRowBeginDeferred);
        if (!fn || !UH::InstallPreHook(fn, &OnBeginDeferredPre, /*armed=*/false)) return;
        g_rainHooked = true;
        g_rainFn = fn.Fn();
        g_offActorClass = R::FindParamOffset(g_rainFn, L"ActorClass");
        if (g_offActorClass < 0) UE_LOGW("event_world: the deferred spawn has no `ActorClass` parameter by that name -- a client's own meat rain is not refused");
    }
    if (g_rainHooked && g_offActorClass >= 0 && want != g_rainArmed) g_rainArmed = UH::SetArmed(g_rainFn, &OnBeginDeferredPre, want) ? want : g_rainArmed;
}

bool PlaySound(const wchar_t* path) {
    void* sound = ue_wrap::asset_load::LoadObjectByPath(path);
    void* cdo = R::FindClassDefaultObject(P::name::GameplayStaticsClass);
    void* fn = cdo ? R::FindFunction(R::ClassOf(cdo), L"PlaySound2D") : nullptr;
    void* ctx = coop::players::Registry::Get().Local();
    if (!sound || !fn || !ctx) {
        UE_LOGW("event_world: the Black Hole Sun's sound %ls was not played (sound %p, verb %p, world context %p)", path, sound, fn, ctx);
        return false;
    }
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<void*>(L"WorldContextObject", ctx);
    f.Set<void*>(L"Sound", sound);
    f.Set<float>(L"VolumeMultiplier", 1.5f);
    f.Set<float>(L"PitchMultiplier", 0.4f);
    f.Set<float>(L"StartTime", 0.f);
    f.Set<bool>(L"bIsUISound", true);
    const bool ran = ue_wrap::Call(cdo, f);
    UE_LOGI("event_world: the host's Black Hole Sun sound %ls played here: %d", path, ran ? 1 : 0);
    return ran;
}

// One of our own, at the origin as the game's roll places it, when this peer has none of the class live.
bool SpawnOwn(const wchar_t* className, const wchar_t* path) {
    if (LiveInstance(className)) return true;
    void* cls = ue_wrap::asset_load::LoadObjectByPath(path);
    if (!cls) {
        UE_LOGW("event_world: %ls did not load by %ls -- the host's event is not shown here", className, path);
        return true;
    }
    g_ownSpawn = true;
    void* actor = E::SpawnActor(cls, {0.f, 0.f, 0.f});
    g_ownSpawn = false;
    UE_LOGI("event_world: this peer's own %ls spawned (%p)", className, actor);
    return true;
}

// The locker of this peer standing nearest the host's, within reach.
void* NearestLocker(float x, float y, float z) {
    void* best = nullptr;
    float bestD = kLockerReach * kLockerReach;
    for (void* locker : R::FindObjectsByClass(L"locker_C")) {
        if (!locker || !R::IsLive(locker) || R::NameStartsWith(R::NameOf(locker), L"Default__")) continue;
        const ue_wrap::FVector at = PlaceOf(locker);
        const float d = (at.X - x) * (at.X - x) + (at.Y - y) * (at.Y - y) + (at.Z - z) * (at.Z - z);
        if (d <= bestD) { bestD = d; best = locker; }
    }
    return best;
}

// Whether the panel's red-phone timer handle is live: an FTimerHandle is one 64-bit id, 0 when invalid.
bool RingLive(void* panel) {
    const int32_t off = panel ? R::FindPropertyOffset(R::ClassOf(panel), L"timerHandle_redphone") : -1;
    uint64_t handle = 0;
    if (off >= 0) std::memcpy(&handle, static_cast<const uint8_t*>(panel) + off, sizeof(handle));
    return handle != 0;
}

// Runs one cue on this peer: true when it is done (or hopeless), false to be tried again once its target is born.
Clock::time_point g_nextWater{}, g_refreshWater{};
unsigned g_mask = 0, g_layout = 0;
float g_level = -1.f;
// getLevel reports vertical displacement in UE units. During load the volume can still
// be at the world origin. Never use that transient displacement as a water height.
constexpr float kMaxWaterCm = 4096.f;

// Poll the result of the master's own tally. Calling addPumpkin on the guest would also
// run the thirteenth pumpkin's horde. Only the host runs that completion path.
Clock::time_point g_nextPumpkin{}, g_refreshPumpkin{};
int g_pumpkinCount = -1;
bool g_pumpkinDone = false;

int PumpkinOffset(void* master) {
    if (!master || !R::IsLive(master)) return -1;
    for (const auto& f : R::EnumerateStructFields(R::ClassOf(master)))
        if (f.name == L"pumpkinS" && f.size == sizeof(int32_t)) return f.offset;
    return -1;
}

void PollPumpkins(coop::net::Session* s) {
    const auto now = Clock::now();
    if (now < g_nextPumpkin) return;
    g_nextPumpkin = now + std::chrono::milliseconds(500);
    if (!ReadFlag(ue_wrap::world_singleton::Gamemode(), L"isHalloween")) return;
    auto* master = ue_wrap::world_singleton::Find(L"halloweenMaster_C");
    const auto off = PumpkinOffset(master);
    if (off < 0) return;
    int32_t count = -1;
    std::memcpy(&count, static_cast<uint8_t*>(master)+off, sizeof(count));
    const bool done = ReadFlag(master, L"Completed");
    if (count < 0 || count > 13 || (count == g_pumpkinCount && done == g_pumpkinDone && now < g_refreshPumpkin)) return;
    if (!SendCue(s,kCuePumpkins,static_cast<float>(count),done ? 1.f : 0.f,0.f)) return;
    g_refreshPumpkin = now + std::chrono::seconds(5);
    g_pumpkinCount = count;
    g_pumpkinDone = done;
    UE_LOGI("event_world: pumpkin count sent=%d complete=%d",count,done);
}

// Re-send a complete state after a join or lost world, without replaying damage or consuming a tool.
void PollWater(coop::net::Session* s) {
    const auto now = Clock::now();
    if (now < g_nextWater) return;
    g_nextWater = now + std::chrono::milliseconds(500);
    Basement b{};
    if (!ReadBasement(b)) return;
    if (b.level < 0.f || b.level > kMaxWaterCm) b.level = -1.f; // pipes only
    if (now < g_refreshWater && b.mask == g_mask && b.layout == g_layout && std::fabs(b.level - g_level) < 0.001f) return;
    if (!SendCue(s, kCueBasement, static_cast<float>(b.mask), b.level, static_cast<float>(b.layout))) return;
    g_mask = b.mask;
    g_layout = b.layout;
    g_level = b.level;
    g_refreshWater = now + std::chrono::seconds(5);
}

// The controller starts at a random signed Time offset (observed -185.091
// and +271.836). Duration is positive. Neither clock is normalized Alpha.
bool ValidFogClock(float time, float duration, float phase) {
    constexpr float limit = 86400.f;
    return std::fabs(time) <= limit && duration > 0.f && duration <= limit &&
           phase >= 0.f && phase <= limit;
}

bool Apply(const Pending& c) {
    switch (c.id) {
    case kCueLiftCloak: {
        if (c.x != 0.f && c.x != 1.f) return true;
        const int forward = c.x == 1.f;
        if (g_liftDirection == forward) return true;
        void* ship = ue_wrap::world_singleton::Find(L"trigger_agrav_C");
        if (!ship || !CallVerb(ship,L"cloak",L"Forward",forward != 0)) return false;
        ApplyLiftEffects(ship,forward != 0);
        g_liftDirection = forward;
        UE_LOGI("event_world: lift cloak applied forward=%d",forward);
        return true;
    }
    case kCuePumpkins: {
        if (c.x < 0 || c.x > 13 || std::floor(c.x) != c.x || (c.y != 0.f && c.y != 1.f)) return true;
        if (!ReadFlag(ue_wrap::world_singleton::Gamemode(), L"isHalloween")) return true;
        auto* master = ue_wrap::world_singleton::Find(L"halloweenMaster_C");
        const auto off = PumpkinOffset(master);
        if (off < 0) return true; // next full sample follows after load
        const int32_t count = static_cast<int32_t>(c.x);
        std::memcpy(static_cast<uint8_t*>(master)+off, &count, sizeof(count));
        WriteFlag(master, L"Completed", c.y == 1.f);
        UE_LOGI("event_world: pumpkin count applied=%d complete=%d",count,c.y == 1.f);
        return true;
    }
    case kCueRadioShip: {
        if ((c.x != 0.f && c.x != 1.f) || (c.y != 0.f && c.y != 1.f)) return true;
        void* ship = ue_wrap::world_singleton::Find(L"arirShip_tower_C");
        if (!ship) return false;
        const bool want = c.x == 1.f;
        if (ReadFlag(ship,L"Visible") != want) {
            g_applyingRadioShip = true;
            const bool ran = CallVerb(ship,L"appear",L"Dir",want);
            g_applyingRadioShip = false;
            if (!ran) return false;
        }
        if (R::IsLive(ship)) WriteFlag(ship,L"used",c.y == 1.f);
        UE_LOGI("event_world: radio ship applied visible=%d used=%d",want,c.y == 1.f);
        return true;
    }
    case kCueBasement: {
        // Discard stale samples during map loading. The next full snapshot supersedes this one.
        if (c.x < 0 || c.x > 511 || c.x != std::floor(c.x) ||
            (c.y != -1.f && (c.y < 0 || c.y > kMaxWaterCm))) return true;
        if (!coop::net_pump::IsWorldSettled() || !coop::world_load_episode::HasQuiesced()) return true;
        Basement b{};
        if (!ReadBasement(b) || c.z != static_cast<float>(b.layout)) return true;
        const unsigned next = static_cast<unsigned>(c.x);
        for (unsigned i = 0; i < 9; ++i) {
            if (((next ^ b.mask) & (1u << i)) && R::IsLive(b.pipes[i]))
                CallVerb(b.pipes[i], L"State", L"damaged", (next & (1u << i)) != 0);
        }
        if (c.y >= 0 && std::fabs(b.level - c.y) > 0.001f && R::IsLive(b.water)) SetWaterLevel(b.water, c.y);
        return true;
    }
    case kCueBlackFogClock:
        coop::weather_blackfog::ApplyClock(c.x);
        return true;
    case kCueFogClock: {
        // A sample only adjusts the actor that WeatherState already placed.
        // Never queue it for the next fog or trigger a second local roll.
        void* cycle = ue_wrap::world_singleton::Find(P::name::DaynightCycleClass);
        // fogPhase is a per-event offset (e.g. 292.19), independent of Alpha.
        if (!cycle || !ValidFogClock(c.x,c.y,c.z)) return true;
        auto* fog = *reinterpret_cast<void**>(static_cast<uint8_t*>(cycle) + P::off::AdaynightCycle_fogEventObject);
        if (!fog || !R::IsLive(fog) || R::ClassNameOf(fog) != L"weatherFogController_C") return true;
        WriteFloat(fog, L"Time", c.x);
        WriteFloat(fog, L"Duration", c.y);
        WriteFloat(fog, L"fogPhase", c.z);
        return true;
    }
    case kCueFridge:
    case kCueFridgeQuiet: {
        void* fridge = ue_wrap::world_singleton::Find(L"fridgeGlow_C");
        if (!fridge) return false;
        const bool big = c.id == kCueFridge;
        if (big && (ReadFlag(fridge, L"knocking") || ReadFlag(fridge, L"knocked"))) return true;
        g_applyingKnock = true;
        const bool ran = CallVerb(fridge, big ? L"startKnocking" : L"knockObscurity");
        g_applyingKnock = false;
        UE_LOGI("event_world: fridge cue=%u ran=%d knocking=%d", c.id, ran, ReadFlag(fridge, L"knocking"));
        return true;
    }
    case kCueTpIn:
        PlaySound(kSoundIn);
        return true;
    case kCueTpOut:
        PlaySound(kSoundOut);
        return true;
    case kCueShipOn:
    case kCueShipOff: {
        void* tower = ue_wrap::world_singleton::Find(L"arirShipAppear_C");
        if (!tower) return false;
        const bool want = c.id == kCueShipOn;
        // Its own tick may have hidden it already (the local camera looked at it): a second `appear(false)` would count the
        // event down twice, so only a change runs.
        const bool ran = ReadFlag(tower, L"visible") != want && CallVerb(tower, L"appear", L"dir", want);
        UE_LOGI("event_world: the host's ship tower %s -- this peer's own tower %s", want ? "shown" : "hidden", ran ? "followed" : "was already so");
        return true;
    }
    case kCueLakeOn:
    case kCueLakeOff: {
        void* lake = ue_wrap::world_singleton::Find(L"lakeglow_C");
        if (!lake) return false;
        const bool want = c.id == kCueLakeOn;
        const bool ran = ReadFlag(lake, L"isActive") != want && CallVerb(lake, L"setActive", L"activate", want);
        UE_LOGI("event_world: the host's lake glow is %s -- this peer's own lake %s", want ? "lit" : "out", ran ? "followed" : "was already so");
        return true;
    }
    case kCuePoof:
        return SpawnOwn(L"radiotowerPoof_C", kPoofPath);
    case kCueMeatRain:
        // Wait until the joining world has settled and its load tail quiesced so client rain clumps
        // do not perturb the quiescence census.
        if (!coop::net_pump::IsWorldSettled() || !coop::world_load_episode::HasQuiesced()) return false;
        return SpawnOwn(L"event_fleshRain_C", kRainPath);
    case kCueLockerCorpse: {
        void* cls = ue_wrap::asset_load::LoadObjectByPath(kCorpsePath);
        void* actor = cls ? E::SpawnActor(cls, {c.x, c.y, c.z}) : nullptr;
        UE_LOGI("event_world: the host's locker corpse at (%.0f, %.0f, %.0f) -- this peer's own spawned (%p)", c.x, c.y, c.z, actor);
        return true;
    }
    case kCueMidasUfo: {
        void* ufo = ue_wrap::world_singleton::Find(L"midasUfoTest_C");
        if (!ufo) return false;
        const bool started = !ReadFlag(ufo, L"active") && CallVerb(ufo, L"setActive", L"active", true);
        // A joiner during the flight: the host's progress along the spline. A start is sent at 0, which the call just wrote.
        const bool placed = (started || ReadFlag(ufo, L"active")) && c.x > 0.f && c.x < 1.f && WriteFloat(ufo, L"a", c.x);
        UE_LOGI("event_world: the host's Midas UFO is flying (progress %.3f) -- this peer's own flyer started %d, progress set %d", c.x,
                started ? 1 : 0, placed ? 1 : 0);
        return true;
    }
    case kCueRing: {
        void* panel = ue_wrap::world_singleton::Find(L"analogDScreenTest_C");
        if (!panel) return false;
        const bool ran = !RingLive(panel) && CallVerb(panel, L"startRinging");
        UE_LOGI("event_world: the host's red phone rings -- this peer's own panel %s", ran ? "started its ring" : "was already ringing");
        return true;
    }
    case kCueLockerHead: {
        void* locker = NearestLocker(c.x, c.y, c.z);
        if (!locker) return false;
        const bool wrote = WriteFlag(locker, L"head", true);
        UE_LOGI("event_world: the host's locker at (%.0f, %.0f, %.0f) holds a head -- this peer's nearest locker %p: %d", c.x, c.y, c.z, locker, wrote ? 1 : 0);
        return true;
    }
    default:
        return true;
    }
}

}  // namespace

bool ReadBasement(Basement& out) {
    out = {};
    void* world = ue_wrap::world_identity::CurrentWorld();
    if (!world) return false;
    auto actors = [world](const wchar_t* name) {
        std::vector<void*> found;
        if (void* cls = ue_wrap::object_index::ClassByName(name)) {
            ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* actor, int32_t) {
                if (actor) static_cast<std::vector<void*>*>(ctx)->push_back(actor);
            }, &found);
        }
        found.erase(std::remove_if(found.begin(), found.end(), [world](void* p) {
            return !R::IsLive(p) || R::NameStartsWith(R::NameOf(p), L"Default__") ||
                   ue_wrap::world_identity::WorldOf(p) != world;
        }), found.end());
        return found;
    };
    const auto water = actors(L"waterVolume_basementFlooder_C");
    if (water.size() != 1) return false;
    const auto pipes = actors(L"burstWaterPipe_C");
    if (pipes.size() != 9) return false;
    using Point = std::array<int32_t, 3>;
    std::array<std::pair<Point, void*>, 9> rows{};
    for (size_t i = 0; i < pipes.size(); ++i) {
        ue_wrap::FVector p{};
        if (!ue_wrap::engine::TryGetActorLocation(pipes[i], p)) return false;
        int j = 0;
        for (float v : {p.X, p.Y, p.Z}) {
            if (!std::isfinite(v) || std::fabs(v) > 1.e7f) return false;
            rows[i].first[j++] = static_cast<int32_t>(std::round(v));
        }
        rows[i].second = pipes[i];
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    unsigned tag = 2166136261u;
    for (unsigned i = 0; i < 9; ++i) {
        if (i && rows[i].first == rows[i-1].first) return false;
        for (int32_t v : rows[i].first) tag = (tag ^ static_cast<unsigned>(v)) * 16777619u;
        out.pipes[i] = rows[i].second;
        if (ReadFlag(out.pipes[i], L"damaged")) out.mask |= 1u << i;
    }
    out.layout = tag & 0xffffffu; // exactly representable in a cue float
    out.water = water.front();
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(out.water), L"getLevel");
    ue_wrap::ParamFrame f(fn);
    return fn && f.valid() && ue_wrap::Call(out.water, f) &&
           f.GetRaw(L"Level", &out.level, sizeof(out.level)) && std::isfinite(out.level);
}

bool SetWaterLevel(void* water, float level) {
    if (!water || !std::isfinite(level) || level < 0 || level > kMaxWaterCm) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(water), L"setLevel");
    ue_wrap::ParamFrame f(fn);
    return fn && f.valid() && f.Set<float>(L"Alpha", level) && ue_wrap::Call(water, f);
}

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched) return;
    g_watched = true;
    int ok = 0;
    ok += SG::WatchName(kRowLakeSetActive, kTagLake, nullptr, &OnLakePost) ? 1 : 0;
    ok += SG::WatchName(kRowShipAppear, kTagShip, nullptr, &OnShipPost) ? 1 : 0;
    ok += SG::WatchName(kRowRadioShip, kTagRadioShip, BeforeRadioShip, AfterRadioShip) ? 1 : 0;
    ok += SG::WatchName(kRowLiftCloak, kTagLiftCloak, nullptr, AfterLiftCloak) ? 1 : 0;
    ok += SG::WatchName(kRowPoofBeginPlay, kTagPoof, nullptr, &OnPoofPost) ? 1 : 0;
    ok += SG::WatchName(kRowRainBeginPlay, kTagRain, nullptr, &OnRainPost) ? 1 : 0;
    ok += SG::WatchName(kRowStartRinging, kTagRing, nullptr, &OnRingPost) ? 1 : 0;
    ok += SG::WatchName(kRowLockerTicker, kTagLocker, nullptr, &OnLockerTickerPost) ? 1 : 0;
    ok += SG::WatchName(kRowCorpseBeginPlay, kTagCorpse, nullptr, &OnCorpsePost) ? 1 : 0;
    ok += SG::WatchName(kRowMidasSetActive, kTagMidas, nullptr, &OnMidasPost) ? 1 : 0;
    ok += SG::WatchName(kRowFridge, kTagFridge, BeforeKnock, AfterKnock) ? 1 : 0;
    ok += SG::WatchName(kRowQuiet, kTagQuiet, BeforeKnock, AfterKnock) ? 1 : 0;
    if (ok == 12)
        UE_LOGI("event_world: the lake, the ship tower, the radio-tower vanish, the meat rain, the red phone, the locker head, the locker corpse and the Midas UFO are seen (script-gate watches)");
    else
        UE_LOGE("event_world: %d of 12 watches were refused", 12 - ok);
}

bool OnCue(const coop::net::EventCuePayload& p) {
    if (p.cueId < kCueTpIn || p.cueId > kCueLiftCloak) return false;
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() == coop::net::Role::Host) return true;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return true;
    if (g_pending.size() < 32) g_pending.push_back({p.cueId, p.x, p.y, p.z, Clock::now()});
    Tick();
    return true;
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s) return;
    const bool host = s->role() == coop::net::Role::Host;
    ArmSoundSeam(host && s->connected());
    ArmRainRefusal(!host && s->running());
    if (host && s->connected()) {
        PollWater(s);
        PollPumpkins(s);
    }
    if (host || g_pending.empty()) return;
    for (size_t i = 0; i < g_pending.size();) {
        const Pending c = g_pending[i];
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - c.since).count();
        const long long holdCapMs = (c.id == kCueMeatRain) ? kMeatRainHoldMs : kHoldMs;
        if (Apply(c)) {
            g_pending.erase(g_pending.begin() + static_cast<std::ptrdiff_t>(i));
        } else if (waited > holdCapMs) {
            UE_LOGW("event_world: cue %u found no target on this peer in %lld s -- dropped", c.id, holdCapMs / 1000);
            g_pending.erase(g_pending.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

void QueueConnectBroadcastForSlot(int slot) {
    g_refreshPumpkin = {};
    g_refreshWater = {};
    auto* s = Host();
    if (!s) return;
    int n = 0;
    if (void* lake = ue_wrap::world_singleton::Find(L"lakeglow_C"); lake && ReadFlag(lake, L"isActive")) {
        SendCue(s, kCueLakeOn, 0.f, 0.f, 0.f, slot);
        ++n;
    }
    if (void* ship = ue_wrap::world_singleton::Find(L"arirShip_tower_C")) {
        SendRadioShip(s,ship,slot);
        ++n;
    }
    // A returning client loads a cloaked level actor. Only an ongoing reveal
    // needs replay, including when the last disconnect cleared the edge cache.
    if (g_liftDirection == 1 || (g_liftDirection < 0 &&
        ReadFloat(ue_wrap::world_singleton::Find(L"trigger_agrav_C"),
                  L"b_a_DE080D9043B5FE98A3CAD9B8A5879F80",0.f) > 0.f)) {
        SendCue(s,kCueLiftCloak,1.f,0.f,0.f,slot);
        ++n;
    }
    if (void* tower = ue_wrap::world_singleton::Find(L"arirShipAppear_C"); tower && ReadFlag(tower, L"visible")) {
        const ue_wrap::FVector at = PlaceOf(tower);
        SendCue(s, kCueShipOn, at.X, at.Y, at.Z, slot);
        ++n;
    }
    if (LiveInstance(L"radiotowerPoof_C")) { SendCue(s, kCuePoof, 0.f, 0.f, 0.f, slot); ++n; }
    if (LiveInstance(L"event_fleshRain_C")) { SendCue(s, kCueMeatRain, 0.f, 0.f, 0.f, slot); ++n; }
    if (void* panel = ue_wrap::world_singleton::Find(L"analogDScreenTest_C"); panel && RingLive(panel)) {
        SendCue(s, kCueRing, 0.f, 0.f, 0.f, slot);
        ++n;
    }
    if (void* ufo = ue_wrap::world_singleton::Find(L"midasUfoTest_C"); ufo && ReadFlag(ufo, L"active")) {
        SendCue(s, kCueMidasUfo, ReadFloat(ufo, L"a", 0.f), 0.f, 0.f, slot);
        ++n;
    }
    for (void* corpse : R::FindObjectsByClass(L"lockerCorpse_C")) {
        if (!corpse || !R::IsLive(corpse) || R::NameStartsWith(R::NameOf(corpse), L"Default__")) continue;
        const ue_wrap::FVector at = PlaceOf(corpse);
        SendCue(s, kCueLockerCorpse, at.X, at.Y, at.Z, slot);
        ++n;
    }
    SendHeads(s, slot);
    if (ReadFlag(ue_wrap::world_singleton::Find(L"fridgeGlow_C"), L"knocking")) {
        SendCue(s, kCueFridge, 0.f, 0.f, 0.f, slot);
        ++n;
    }
    UE_LOGI("event_world: joiner slot %d told of %d lasting event state(s) (and any lockers with a head)", slot, n);
}

void OnDisconnect() {
    EndLiftEffects();
    g_nextPumpkin = g_refreshPumpkin = {};
    g_pumpkinCount = -1;
    g_pumpkinDone = false;
    g_applyingRadioShip = false;
    g_nextWater = g_refreshWater = {};
    g_liftDirection = -1;
    g_level = -1.f;
    g_applyingKnock = false;
    ArmSoundSeam(false);
    ArmRainRefusal(false);
    g_pending.clear();
    g_headSent.clear();
    g_lakeSent = g_shipSent = false;
    g_rainRefused = 0;
    g_session.store(nullptr, std::memory_order_release);
}

unsigned SentCount() { return g_sent.load(std::memory_order_relaxed); }

}  // namespace coop::event_world_sync
