// coop/dev/world_event_drill.cpp -- see coop/dev/world_event_drill.h.

#include "coop/dev/world_event_drill.h"
#include "coop/world/weather_blackfog.h"

#include "coop/net/net_clock.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/world/event_prop.h"
#include "coop/props/prop_key_index.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/int_objects.h"
#include "ue_wrap/actors/prop_events.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/devices/appliance.h"

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/engine/world_identity.h"
#include "coop/world/event_world_sync.h"
#include "coop/dev/drill_hand.h"
#include "coop/player/hand_item.h"
#include "coop/session/teleport_client.h"
#include "ue_wrap/world/active_events.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/world/skysphere.h"
#include "ue_wrap/world/world_singleton.h"

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <vector>
#include <algorithm>
#include <unordered_set>

namespace coop::dev::world_event_drill {
namespace {

namespace R = ue_wrap::reflection;
namespace SKY = ue_wrap::skysphere;

constexpr const wchar_t* kTowerPath = L"/Game/objects/arirShipAppear.arirShipAppear_C";
constexpr const wchar_t* kLakePath = L"/Game/objects/lakeglow.lakeglow_C";
constexpr const wchar_t* kLockerPath = L"/Game/objects/locker.locker_C";
constexpr const wchar_t* kCorpsePath = L"/Game/objects/misc/lockerCorpse.lockerCorpse_C";
constexpr const wchar_t* kRainPath = L"/Game/objects/event_fleshRain.event_fleshRain_C";
// Where a stood level object goes when the save lacks one: the host's fixed place (the only one a drill may use), the same on
// both peers, a little off the ground so it settles alike.
constexpr float kStandX = -1692.f + 900.f, kStandY = 560.f, kStandZ = 6318.f + 150.f;

uint64_t g_clientSeenMs = 0;
bool     g_clientStood = false, g_clientRolled = false;
bool     g_hostStood = false, g_hostCalled1 = false, g_hostCalled2 = false, g_hostDone = false;
int      g_hostTries = 0;
uint64_t g_lastSayHost = 0, g_lastSayClient = 0;
void*    g_stood = nullptr;

void* LiveInstanceOf(const wchar_t* cls) {
    for (void* obj : R::FindObjectsByClass(cls))
        if (obj && R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__")) return obj;
    return nullptr;
}

size_t CountLive(const wchar_t* cls) {
    size_t n = 0;
    for (void* obj : R::FindObjectsByClass(cls))
        if (obj && R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__")) ++n;
    return n;
}

bool ReadFlag(void* obj, const wchar_t* name) {
    int32_t off = -1;
    uint8_t mask = 0;
    return obj && R::FindBoolProperty(R::ClassOf(obj), name, off, mask) && off >= 0 &&
           (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
}

void* Stand(const wchar_t* path, ue_wrap::FVector at) {
    void* cls = ue_wrap::asset_load::LoadObjectByPath(path);
    return cls ? ue_wrap::engine::SpawnActor(cls, at) : nullptr;
}

// A function of no arguments, or of one bool, `obj` declares or inherits; false when it did not resolve or run.
bool CallVerb(void* obj, const wchar_t* fnName, const wchar_t* boolArg = nullptr, bool value = false) {
    void* fn = obj ? R::FindDispatchFunctionCached(R::ClassOf(obj), fnName) : nullptr;
    ue_wrap::ParamFrame f(fn);
    if (!fn || !f.valid() || (boolArg && !f.Set<bool>(boolArg, value))) return false;
    return ue_wrap::Call(obj, f);
}

bool RingLive(void* panel) {
    const int32_t off = panel ? R::FindPropertyOffset(R::ClassOf(panel), L"timerHandle_redphone") : -1;
    uint64_t handle = 0;
    if (off >= 0) std::memcpy(&handle, static_cast<const uint8_t*>(panel) + off, sizeof(handle));
    return handle != 0;
}

size_t HeadCount() {
    size_t n = 0;
    for (void* l : R::FindObjectsByClass(L"locker_C"))
        if (l && R::IsLive(l) && !R::NameStartsWith(R::NameOf(l), L"Default__") && ReadFlag(l, L"head")) ++n;
    return n;
}

// Read the running version's schedule, including entries absent from the dev menu.
void Schedule() {
    namespace DT = ue_wrap::data_table;
    void* table = R::FindObject(L"list_events", L"DataTable");
    void* schema = table ? DT::RowStruct(table) : nullptr;
    const int32_t off = schema ? R::FindPropertyOffsetByPrefix(schema, L"time_") : -1;
    std::vector<DT::RowRef> rows;
    if (off < 0 || off > R::StructSize(schema) - 12 || !DT::Rows(table, rows, "event-drill")) {
        UE_LOGW("[B13] unreadable schedule");
        return;
    }
    for (const auto& row : rows) {
        int32_t t[3]{};
        std::memcpy(t, row.row + off, sizeof(t));
        UE_LOGI("[B13] row=%ls day=%d hour=%d minute=%d", R::ToString(row.key).c_str(), t[2], t[0], t[1]);
    }
    UE_LOGI("[B13] schedule=%zu", rows.size());
}

void InspectClasses() {
    std::vector<void*> classes;
    ue_wrap::object_index::ForEachClass([](void* ctx, void* cls, void*) {
        static_cast<std::vector<void*>*>(ctx)->push_back(cls);
    }, &classes);
    for (void* cls : classes) {
        if (!R::IsLive(cls)) continue;
        auto name = R::ToString(R::NameOf(cls));
        auto lower = name;
        for (auto& c : lower) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        for (auto part : {L"fridgeglow", L"snowballroll", L"snowman", L"leaf", L"leaves", L"pumpkin", L"halloweenmaster",
                          L"dreambase", L"bottomhole", L"bombbox", L"burstpipe", L"easterzone", L"weatherfog", L"blackfog"}) {
            if (lower.find(part) == std::wstring::npos) continue;
            std::wstring fields;
            for (const auto& f : R::EnumerateStructFields(cls)) fields += f.name + L",";
            UE_LOGI("[B13] class=%ls fields=%ls", name.c_str(), fields.c_str());
            break;
        }
    }
}

// The 0.10 story map changes some legacy actor names and event signatures.
// Record the live owners and parameter sizes before probing a particular verb.
void InspectEventActors() {
    std::vector<void*> classes;
    ue_wrap::object_index::ForEachClass([](void* ctx, void* cls, void*) {
        static_cast<std::vector<void*>*>(ctx)->push_back(cls);
    }, &classes);
    std::unordered_set<void*> selected;
    for (void* cls : classes) {
        if (!R::IsLive(cls)) continue;
        auto name = R::ToString(R::NameOf(cls));
        auto lower = name;
        for (auto& c : lower) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        for (auto part : {L"halloween", L"burstwater", L"basementflood", L"toolbox", L"snowballroll", L"xmastree",
                          L"easter", L"ominousbunny", L"trigger_agrav", L"arirship", L"holebottom", L"bottomhole",
                          L"pumpkinlocation", L"blackballspawner", L"teleportroom", L"lightningrod", L"pinecone"}) {
            if (lower.find(part) == std::wstring::npos) continue;
            selected.insert(cls);
            std::wstring fields;
            for (const auto& f : R::EnumerateStructFields(cls))
                fields += f.name + L":" + std::to_wstring(f.size) + L",";
            UE_LOGI("[B13-SDK] %ls n=%zu fields=%ls", name.c_str(), CountLive(name.c_str()), fields.c_str());
            break;
        }
    }
    for (void* fn : R::FindObjectsByClass(L"Function")) {
        if (!fn || !R::IsLive(fn) || !selected.count(R::OuterOf(fn))) continue;
        const auto name = R::ToString(R::NameOf(fn));
        if (name.find(L"ExecuteUbergraph") == 0) continue;
        std::wstring params;
        for (const auto& p : R::FunctionParams(fn)) params += p.name + L":" + p.type + L",";
        UE_LOGI("[B13-FN] %ls.%ls(%ls)", R::ToString(R::NameOf(R::OuterOf(fn))).c_str(), name.c_str(), params.c_str());
    }
}

// Take the same keyed sample on each peer before the lift, and follow it
// through the end instead of reselecting objects as they move away.
std::vector<std::wstring> g_floatKeys;
std::unordered_set<std::wstring> g_initiallyAwake;
bool g_probedWake = false;
void FloatSample(const char* peer, uint64_t elapsed) {
    // Guest time starts at transport connect, before the host save has replaced local props.
    // Keep a small margin around the host's nearest 100 for the boundary of a moving pile.
    if (*peer == 'C' && elapsed < 18000) return;
    if (g_floatKeys.empty()) {
        std::vector<coop::prop_key_index::DebugEntry> entries;
        coop::prop_key_index::DebugCollect(entries);
        std::vector<std::pair<float, std::wstring>> nearest;
        for (const auto& e : entries) {
            if (e.key.empty() || !R::IsLiveByIndex(e.actor, e.idx)) continue;
            ue_wrap::FVector at{};
            if (!ue_wrap::engine::TryGetActorLocation(e.actor, at)) continue;
            const float x = at.X + 2261.f, y = at.Y - 750.f, z = at.Z - 8301.f;
            nearest.emplace_back(x*x + y*y + z*z, e.key);
        }
        std::sort(nearest.begin(), nearest.end());
        for (const auto& row : nearest) {
            g_floatKeys.push_back(row.second);
            if (*peer == 'C') {
                auto* prop = coop::prop_key_index::Find(row.second);
                if (prop && !ue_wrap::prop::IsSleeping(prop)) g_initiallyAwake.insert(row.second);
            }
            if (g_floatKeys.size() >= (*peer == 'H' ? 100u : 140u)) break;
        }
    }
    for (const auto& key : g_floatKeys) {
        void* obj = coop::prop_key_index::Find(key);
        ue_wrap::FVector at{};
        if (obj && R::IsLive(obj) && ue_wrap::engine::TryGetActorLocation(obj, at)) {
            auto* mesh = ue_wrap::prop::GetStaticMesh(obj);
            UE_LOGI("[B13-FLOAT] %s t=%llu key=%ls pos=%.1f,%.1f,%.1f sleep=%d sim=%d", peer, elapsed/1000,
                    key.c_str(), at.X, at.Y, at.Z,ue_wrap::prop::IsSleeping(obj),
                    mesh && ue_wrap::engine::IsComponentSimulatingPhysics(mesh));
        }
        if (*peer == 'C' && elapsed >= 205000 && !g_probedWake && g_initiallyAwake.count(key) &&
            obj && R::IsLive(obj) && ue_wrap::prop::IsSleeping(obj) &&
            !ue_wrap::prop::IsStatic(obj) && !ue_wrap::prop::IsFrozen(obj)) {
            g_probedWake = true;
            const bool ran = ue_wrap::prop::CallBaseGrabPrelude(obj);
            auto* mesh = R::IsLive(obj) ? ue_wrap::prop::GetStaticMesh(obj) : nullptr;
            UE_LOGI("[B13-WAKE] actor=%p key=%ls grabPrelude=%d awake=%d sim=%d",obj,key.c_str(),ran,
                    mesh && !ue_wrap::prop::IsSleeping(obj),mesh && ue_wrap::engine::IsComponentSimulatingPhysics(mesh));
        }
    }
}

std::unordered_set<std::wstring> g_storyKeys;
void StorySample(const char* peer, uint64_t elapsed) {
    std::vector<coop::prop_key_index::DebugEntry> entries;
    coop::prop_key_index::DebugCollect(entries);
    std::unordered_set<std::wstring> seen;
    for (const auto& e : entries) {
        if (e.key.empty() || !R::IsLiveByIndex(e.actor, e.idx)) continue;
        seen.insert(e.key);
        if (!g_storyKeys.empty() && !g_storyKeys.count(e.key))
            UE_LOGI("[B13-PROP] %s t=%llu +%ls cls=%ls",peer,elapsed/1000,e.key.c_str(),R::ClassNameOf(e.actor).c_str());
    }
    for (const auto& key : g_storyKeys)
        if (!seen.count(key)) UE_LOGI("[B13-PROP] %s t=%llu -%ls",peer,elapsed/1000,key.c_str());
    g_storyKeys.swap(seen);
}

void Observe(const std::string& name, const char* peer, uint64_t elapsed, uint64_t& last) {
    if (last && elapsed + 1 < last + 3000) return;
    if (!last) {
        Schedule();
        InspectClasses();
        if (name == "agrav" && *peer == 'H') InspectEventActors();
    }
    if (name == "agrav") {
        FloatSample(peer, elapsed);
        void* ship = LiveInstanceOf(L"trigger_agrav_C");
        auto component = [ship](const wchar_t* key) -> void* {
            int32_t offset = -1;
            std::wstring type;
            if (!ship || !R::PropertyOffsetAndClass(R::ClassOf(ship),key,offset,type) ||
                type != L"ObjectProperty" || offset < 0) return nullptr;
            void* obj = nullptr;
            std::memcpy(&obj,static_cast<uint8_t*>(ship)+offset,sizeof(obj));
            return obj && R::IsLive(obj) ? obj : nullptr;
        };
        auto value = [](void* obj,const wchar_t* key) {
            int32_t offset = -1;
            std::wstring type;
            float out = -1.f;
            if (obj && R::PropertyOffsetAndClass(R::ClassOf(obj),key,offset,type) &&
                type == L"FloatProperty" && offset >= 0)
                std::memcpy(&out,static_cast<uint8_t*>(obj)+offset,sizeof(out));
            return out;
        };
        auto* audio = component(L"arirHover_Cue");
        auto* light = component(L"PointLight");
        auto* beam = component(L"PointLight1");
        UE_LOGI("[B13-LIGHTS] %s t=%llu present=%d,%d visible=%d,%d hidden=%d,%d",peer,elapsed/1000,
                light != nullptr,beam != nullptr,ReadFlag(light,L"bVisible"),ReadFlag(beam,L"bVisible"),
                ReadFlag(light,L"bHiddenInGame"),ReadFlag(beam,L"bHiddenInGame"));
        UE_LOGI("[B13-SHIP] %s t=%llu phase=%.4f lights=%.3f,%.3f audio=%d",peer,elapsed/1000,
                value(ship,L"b_a_DE080D9043B5FE98A3CAD9B8A5879F80"),
                value(light,L"Intensity"),value(beam,L"Intensity"),
                audio ? static_cast<int>(ue_wrap::engine::IsAudioComponentPlaying(audio)) : -1);
    }
    if (name == "b13Orbit") {
        void* ship = LiveInstanceOf(L"arirShip_tower_C");
        UE_LOGI("[B13-ORBIT] %s t=%llu radio=%d used=%d dreamer=%zu gray=%zu room=%zu orb=%zu",
                peer,elapsed/1000,ReadFlag(ship,L"Visible"),ReadFlag(ship,L"used"),
                CountLive(L"ufoDreamer_C"), CountLive(L"grayTest_C"),CountLive(L"holeBottom_C"),CountLive(L"npc_orborb_C"));
    }
    if (name == "b13Xmas" || name == "b13Pumpkins" || name == "b13Return") {
        void* gm = ue_wrap::world_singleton::Gamemode();
        void* master = LiveInstanceOf(L"halloweenMaster_C");
        int count = -1;
        if (master) {
            for (const auto& field : R::EnumerateStructFields(R::ClassOf(master)))
                if (field.name == L"pumpkinS" && field.offset >= 0 && field.size == sizeof(count))
                    std::memcpy(&count, static_cast<uint8_t*>(master)+field.offset, sizeof(count));
        }
        UE_LOGI("[B13-SEASON] %s t=%llu xmas=%d tree=%zu halloween=%d masters=%zu places=%zu pumpkins=%zu score=%d done=%d",
                peer, elapsed/1000, ReadFlag(gm,L"isChristmas"), CountLive(L"prop_xmastree_C"),
                ReadFlag(gm,L"isHalloween"), CountLive(L"halloweenMaster_C"), CountLive(L"halloweenPumpkinLocation_C"),
                CountLive(L"halloweenPumpkin_C"),count,ReadFlag(master,L"Completed"));
    }
    if (name == "b13Story" && elapsed >= 21000) StorySample(peer, elapsed);
    if (name == "b13Field" || name == "b13Return") {
        void* fridge = LiveInstanceOf(L"fridgeGlow_C");
        UE_LOGI("[B13-FIELD] %s t=%llu heads=%zu fridge=%d knocking=%d snow=%u boxes=%zu",peer,elapsed/1000,
                HeadCount(),fridge != nullptr,ReadFlag(fridge,L"knocking"),
                coop::event_prop::ReadSnow(LiveInstanceOf(L"snowman_C")),CountLive(L"prop_bombbox_C"));
    }
    if (name == "b13Flood" || name == "b13Repair" || name == "b13RepairTape" || name == "b13RepairHold" || name == "b13Return") {
        coop::event_world_sync::Basement b{};
        const bool read = coop::event_world_sync::ReadBasement(b);
        UE_LOGI("[B13-WATER] %s t=%llu ok=%d layout=%u mask=%u level=%.5f", peer, elapsed/1000, read, b.layout, b.mask, b.level);
    }
    last = elapsed + 1;
    namespace AE = ue_wrap::active_events;
    int32_t count = -1;
    AE::Senders arr{};
    if (AE::EnsureResolved() && AE::ReadCount(count) && AE::ReadSenders(arr))
        UE_LOGI("[B13] %s %s t=%llu active=%d senders=%d", peer, name.c_str(), elapsed / 1000, count, arr.num);
    for (auto cls : {L"dreamer_dreambase_C", L"arirShip_C", L"arirShipAppear_C", L"boarInvasion_C", L"firetank_C",
                     L"ufoDropper_tank_C", L"ufoDropper_pig_C", L"grayEventController_C", L"blackFog_C", L"eyer_C",
                     L"fridgeGlow_C", L"weatherFogController_C", L"prop_bombbox_C", L"snowman_C", L"soltomiaCleaning_C",
                     L"grime_fallenLeaves_C", L"grayTest_C", L"treehouse_C", L"picnic_C", L"ufoAlienDropper_C",
                     L"morningUfo_C", L"ufo_ballfo_C", L"blackball_C", L"igetis_C", L"kavotia_C",
                     L"prop_xmastree_C", L"halloweenPumpkin_C", L"halloweenMaster_C",
                     L"event_bottomHoleController_C", L"holeBottom_C", L"obelisk_C", L"trigger_agrav_C", L"lockerguy_C"}) {
        auto* type = ue_wrap::object_index::ClassByName(cls);
        if (!type) continue;
        std::vector<void*> instances;
        ue_wrap::object_index::ForEachInstance(type, [](void* ctx, void* obj, int32_t) {
            static_cast<std::vector<void*>*>(ctx)->push_back(obj);
        }, &instances);
        size_t n = 0;
        ue_wrap::FVector at{};
        for (void* obj : instances) {
            if (!R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__") ||
                ue_wrap::world_identity::WorldOf(obj) != ue_wrap::world_identity::CurrentWorld()) continue;
            if (!n) ue_wrap::engine::TryGetActorLocation(obj, at);
            ++n;
        }
        if (name == "spawnBlackFog" && (!std::wcscmp(cls, L"blackFog_C") || !std::wcscmp(cls, L"eyer_C")))
            UE_LOGI("[B13] %s count %ls=%zu", peer, cls, n);
        if (n) UE_LOGI("[B13] %s %ls n=%zu at=%.0f,%.0f,%.0f", peer, cls, n, at.X, at.Y, at.Z);
    }
    float dark = 0;
    if (coop::weather_blackfog::ReadClock(dark)) {
        void* eyes[32]{};
        UE_LOGI("[B13] %s dark=%.5f raw=%.6f localEyes=%d", peer, dark >= 1.f ? 1.f : dark, dark,
                coop::weather_blackfog::SnapshotEyes(eyes, 32));
    }
    if (void* fog = LiveInstanceOf(L"weatherFogController_C")) {
        const auto read = [fog](const wchar_t* member) {
            const auto offset = R::FindPropertyOffset(R::ClassOf(fog), member);
            float value = -1.f;
            if (offset >= 0) std::memcpy(&value, static_cast<uint8_t*>(fog) + offset, sizeof(value));
            return value;
        };
        UE_LOGI("[B13] %s fog elapsed=%.3f duration=%.3f phase=%.5f alpha=%.5f", peer, read(L"Time"),
                read(L"Duration"), read(L"fogPhase"), read(L"Alpha"));
    }
}
uint64_t g_seen = 0, g_observed = 0;
int g_phase = 0;
uint64_t g_repairAt = 0;
bool g_snowUsed = false, g_boxUsed = false;

void GuestUse(const wchar_t* cls, bool& used) {
    if (used) return;
    void* obj = LiveInstanceOf(cls);
    auto* player = coop::players::Registry::Get().Local();
    if (!obj || !player) return;
    const auto key = ue_wrap::prop::GetKeyString(obj);
    if (key.empty() || key == L"None") return;
    used = true;
    const bool ok = ue_wrap::appliance::CallAction(obj, player, 4);
    UE_LOGI("[B13] C action=4 cls=%ls key=%ls ok=%d", cls, key.c_str(), ok);
}

void* PlaceProp(const wchar_t* cls) {
    auto* guest = coop::players::Registry::Get().Puppet(1);
    ue_wrap::FVector loc{};
    void* product = nullptr;
    void* type = R::FindClass(cls);
    if (type && guest && guest->valid() && guest->TryGetLocation(loc))
        product = ue_wrap::engine::SpawnActor(type, {loc.X + 95.f, loc.Y, loc.Z});
    UE_LOGI("[B13] H placed %ls ok=%d", cls, product != nullptr);
    return product;
}

bool RollOnce(const std::string& name);
void SayState(const char* who, const std::string& name, uint64_t sinceMs);

// Independent timed cases on one loaded map. The explosive prop goes last.
void Field(uint64_t elapsed) {
    static bool finished = false;
    if (finished) return;
    constexpr int times[] = {1, 12, 18, 26, 32, 36, 45, 51, 56, 62, 66, 73, 85, 100};
    if (g_phase >= 14 || elapsed / 1000 < static_cast<uint64_t>(times[g_phase])) return;
    UE_LOGI("[B13] phase=%d", g_phase);
    switch (g_phase++) {
    case 0: PlaceProp(L"prop_snowballRoll_C"); break;
    case 1: {
        void* man = LiveInstanceOf(L"snowman_C");
        const auto v = coop::event_prop::ReadSnow(man);
        const bool ok = v && coop::event_prop::ApplySnow(man, (v & ~3u) | (((v & 3u) + 1) % 3) | 8u);
        UE_LOGI("[B13] H snow stage change=%d", ok);
        break;
    }
    case 2:
        for (int i = 0; i < 100 && !HeadCount(); ++i) RollOnce("lockerHead");
        SayState("H", "lockerHead", elapsed);
        break;
    case 3:
        for (auto* obj : R::FindObjectsByClass(L"locker_C"))
            if (obj && R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__") && ReadFlag(obj, L"head")) {
                UE_LOGI("[B13] H open=%d", CallVerb(obj, L"open", L"opened", true));
                break;
            }
        SayState("H", "lockerHead", elapsed);
        break;
    case 4: case 5:
        UE_LOGI("[B13] H knock=%d", CallVerb(LiveInstanceOf(L"fridgeGlow_C"), g_phase == 5 ? L"knockObscurity" : L"startKnocking"));
        break;
    case 6: case 7:
        UE_LOGI("[B13] H lake=%d", CallVerb(LiveInstanceOf(L"lakeglow_C"), L"setActive", L"activate", g_phase == 7));
        SayState("H", "lakeGlow", elapsed);
        break;
    case 8: case 9:
        UE_LOGI("[B13] H tower=%d", CallVerb(LiveInstanceOf(L"arirShipAppear_C"), L"appear", L"dir", g_phase == 9));
        SayState("H", "arirShip", elapsed);
        break;
    case 10: {
        void* type = R::FindClass(L"lightningStrike_C");
        void* bolt = type ? ue_wrap::engine::SpawnActor(type, {12000.f, 34000.f, 9200.f}) : nullptr;
        UE_LOGI("[B13] H strike=%d", bolt != nullptr);
        break;
    }
    case 11: PlaceProp(L"prop_bombbox_C"); break;
    case 12:
        if (!LiveInstanceOf(L"weatherFogController_C")) {
            const bool ran = CallVerb(ue_wrap::world_singleton::Find(L"daynightCycle_C"), L"spawnFog");
            UE_LOGI("[B13] H spawnFog=%d", ran);
        }
        break;
    case 13: finished = true; UE_LOGI("[B13] H field ended"); break;
    }
}

// What this peer shows for `name` now.
void SayState(const char* who, const std::string& name, uint64_t sinceMs) {
    const unsigned s = static_cast<unsigned>(sinceMs / 1000);
    if (name == "earthTp" || name == "earthTpHold") {
        bool hole = false;
        const bool read = SKY::ReadBlackHole(hole);
        UE_LOGI("[WORLD-DRILL] [%s] %s t=%us: black-hole sky %d (read %d)", who, name.c_str(), s, hole ? 1 : 0, read ? 1 : 0);
    } else if (name == "arirShip") {
        void* t = LiveInstanceOf(L"arirShipAppear_C");
        UE_LOGI("[WORLD-DRILL] [%s] arirShip t=%us: %zu tower(s), visible %d", who, s, CountLive(L"arirShipAppear_C"), ReadFlag(t, L"visible") ? 1 : 0);
    } else if (name == "lakeGlow") {
        void* l = LiveInstanceOf(L"lakeglow_C");
        UE_LOGI("[WORLD-DRILL] [%s] lakeGlow t=%us: %zu lake(s), isActive %d", who, s, CountLive(L"lakeglow_C"), ReadFlag(l, L"isActive") ? 1 : 0);
    } else if (name == "radioPoof") {
        void* tower = LiveInstanceOf(L"radiotower_C");
        UE_LOGI("[WORLD-DRILL] [%s] radioPoof t=%us: %zu radiotowerPoof_C live, the radio tower hidden %d", who, s, CountLive(L"radiotowerPoof_C"),
                ReadFlag(tower, L"bHidden") ? 1 : 0);
    } else if (name == "redPhone") {
        void* p = LiveInstanceOf(L"analogDScreenTest_C");
        UE_LOGI("[WORLD-DRILL] [%s] redPhone t=%us: %zu panel(s), ringing %d", who, s, CountLive(L"analogDScreenTest_C"), RingLive(p) ? 1 : 0);
    } else if (name == "lockerHead") {
        UE_LOGI("[WORLD-DRILL] [%s] lockerHead t=%us: %zu locker_C, %zu with a head, %zu lockerguy_C live", who, s, CountLive(L"locker_C"), HeadCount(),
                CountLive(L"lockerguy_C"));
    } else if (name == "lockerCorpse") {
        UE_LOGI("[WORLD-DRILL] [%s] lockerCorpse t=%us: %zu lockerCorpse_C, %zu prop_C, %zu prop_food_C, %zu grime_blood2_C live", who, s,
                CountLive(L"lockerCorpse_C"), CountLive(L"prop_C"), CountLive(L"prop_food_C"), CountLive(L"grime_blood2_C"));
    } else if (name == "fleshRain") {
        UE_LOGI("[WORLD-DRILL] [%s] fleshRain t=%us: %zu event_fleshRain_C, %zu prop_garbageClump_C live", who, s, CountLive(L"event_fleshRain_C"),
                CountLive(L"prop_garbageClump_C"));
    }
}

// How often a peer says its state, and until when: once per `everyMs` bucket, `last` being the latest bucket said, plus one.
bool SayDue(uint64_t sinceMs, uint64_t& last, uint64_t everyMs, uint64_t untilMs) {
    if (sinceMs > untilMs) return false;
    const uint64_t bucket = sinceMs / everyMs + 1;
    if (bucket <= last) return false;
    last = bucket;
    return true;
}

// A level object the save lacks, stood once per peer.
void StandIfAbsent(const char* who, const wchar_t* cls, const wchar_t* path, ue_wrap::FVector at) {
    if (LiveInstanceOf(cls)) return;
    void* a = Stand(path, at);
    UE_LOGI("[WORLD-DRILL] [%s] the save holds no %ls: this peer stood %p at (%.0f, %.0f, %.0f)", who, cls, a, at.X, at.Y, at.Z);
}

const wchar_t* LevelClassOf(const std::string& name, const wchar_t** path) {
    if (name == "arirShip") { *path = kTowerPath; return L"arirShipAppear_C"; }
    if (name == "lakeGlow") { *path = kLakePath; return L"lakeglow_C"; }
    if (name == "lockerHead") { *path = kLockerPath; return L"locker_C"; }
    return nullptr;
}

// One roll of the game's own timer handler (the gamemode's tickers, the panel's timer): the verb the game calls on its interval.
bool RollOnce(const std::string& name) {
    if (name == "radioPoof") return CallVerb(ue_wrap::world_singleton::Gamemode(), L"ticker_radioTowerPoof");
    if (name == "lockerHead") return CallVerb(ue_wrap::world_singleton::Gamemode(), L"ticker_lockerHead");
    if (name == "redPhone") return CallVerb(LiveInstanceOf(L"analogDScreenTest_C"), L"redPhoneEventTimer");
    return false;
}

bool RolledYet(const std::string& name) {
    if (name == "radioPoof") return CountLive(L"radiotowerPoof_C") > 0;
    if (name == "lockerHead") return HeadCount() > 0;
    if (name == "redPhone") return RingLive(LiveInstanceOf(L"analogDScreenTest_C"));
    return true;
}

bool IsRollDrill(const std::string& n) { return n == "radioPoof" || n == "lockerHead" || n == "redPhone"; }

}  // namespace

void Sample(const std::string& name, bool host) {
    const uint64_t now = coop::net::NowMs();
    if (!g_seen) g_seen = now;
    Observe(name, host ? "H" : "C", now - g_seen, g_observed);
}

bool IsWorldEventDrill(const std::string& n) {
    if (n == "b13Orbit") return true;
    if (n == "b13Xmas" || n == "b13Pumpkins") return true;
    if (n == "b13Repair" || n == "b13RepairTape" || n == "b13RepairHold" || n == "b13Return") return true;
    return n == "b13Flood" || n == "b13Field" || n == "earthTp" || n == "earthTpHold" || n == "arirShip" || n == "lakeGlow" || IsRollDrill(n) || n == "lockerCorpse" || n == "fleshRain";
}

bool IsStandalone(const std::string& n) { return IsWorldEventDrill(n) && n != "earthTp" && n != "arirShip" && n != "b13Orbit"; }

void ClientStep(const std::string& name) {
    if (name == "b13Return") {
        ClientStep("b13Field");
        ClientStep("b13RepairHold");
        return;
    }
    if (name == "b13Orbit") {
        const auto now = coop::net::NowMs();
        if (!g_clientSeenMs) g_clientSeenMs = now;
        if (!g_clientRolled && now-g_clientSeenMs >= 21000) {
            g_clientRolled = true;
            void* ship = LiveInstanceOf(L"arirShip_tower_C");
            if (ship) CallVerb(ship,L"appear",L"Dir",true);
            UE_LOGI("[B13-ORBIT] client forced roll visible=%d",ReadFlag(ship,L"Visible"));
        }
        return;
    }
    if (name == "b13Pumpkins") {
        // In a story save there is no mode-5 master. Give the guest the same level fixture once.
        if (!g_clientStood && ReadFlag(ue_wrap::world_singleton::Gamemode(), L"isHalloween")) {
            g_clientStood = true;
            auto* type = R::FindClass(L"halloweenMaster_C");
            if (type && !CountLive(L"halloweenMaster_C")) ue_wrap::engine::SpawnActor(type,{0.f,0.f,0.f});
        }
        return;
    }
    if (name == "b13Xmas") return;
    if (name == "b13Flood") return;
    const uint64_t now = coop::net::NowMs();
    if (name == "b13Repair" || name == "b13RepairTape" || name == "b13RepairHold") {
        if (g_phase >= 2 || now < g_repairAt) return;
        g_repairAt = now + 1000;
        coop::event_world_sync::Basement b{};
        if (!coop::event_world_sync::ReadBasement(b) || b.mask != 132) return;
        auto* pipe = b.pipes[2];
        if (!g_phase) {
            ue_wrap::FVector at{};
            if (!ue_wrap::engine::TryGetActorLocation(pipe, at)) return;
            const bool moved = teleport_client::ApplyLocally({at.X+90.f, at.Y, at.Z+50.f, 0, 0, 0});
            const bool tape = name == "b13RepairTape";
            const bool took = moved && drill_hand::TakeIntoHandNow(tape ? L"ducttape" : L"toolbox",
                                                                   tape ? L"prop_ducttape_C" : L"prop_toolbox_C");
            UE_LOGI("[B13-WATER] client moved=%d toolbox=%d", moved, took);
            if (took) { g_phase = 1; g_repairAt = now + 3500; }
            return;
        }
        ++g_phase;
        auto* held = hand_item::LocalHandActor();
        if (held) UE_LOGI("[B13-WATER] client repair class=%ls",R::ClassNameOf(held).c_str());
        void* fn = R::FindDispatchFunctionCached(R::ClassOf(pipe), L"toolboxFix");
        ue_wrap::ParamFrame f(fn);
        const bool ran = held && fn && f.valid() && f.Set<void*>(L"toolbox", held) && ue_wrap::Call(pipe, f);
        UE_LOGI("[B13-WATER] client toolboxFix ran=%d", ran);
        return;
    }
    if (!g_clientSeenMs) g_clientSeenMs = now;
    const uint64_t since = now - g_clientSeenMs;
    if (name == "b13Field") {
        if (SayDue(since, g_lastSayClient, 2000, 240000)) {
            GuestUse(L"prop_snowballRoll_C", g_snowUsed);
            GuestUse(L"prop_bombbox_C", g_boxUsed);
            SayState("C", "lockerHead", since);
            SayState("C", "lakeGlow", since);
            SayState("C", "arirShip", since);
            UE_LOGI("[B13] C snow=%u box=%zu", coop::event_prop::ReadSnow(LiveInstanceOf(L"snowman_C")), CountLive(L"prop_bombbox_C"));
        }
        return;
    }
    const uint64_t window = 150000; // the host waits for the late join window before firing
    if (SayDue(since, g_lastSayClient, 10000, window)) SayState("C", name, since);
    // 12 s in the session: a level object the host's save carried, if this peer's world lacks it.
    if (!g_clientStood && since > 12000) {
        g_clientStood = true;
        const wchar_t* path = nullptr;
        if (const wchar_t* cls = LevelClassOf(name, &path)) StandIfAbsent("C", cls, path, {kStandX, kStandY, kStandZ});
    }
    // 14 s: this peer's own roll of the game's timer handler, which the spawn authority refuses, or its own meat rain, which the
    // deferred-spawn refusal does. The lines to read are the refusals and the state a few seconds on.
    if (!g_clientRolled && since > 14000) {
        g_clientRolled = true;
        if (IsRollDrill(name)) {
            const int tries = name == "redPhone" ? 600 : 1500;
            int ran = 0;
            for (int i = 0; i < tries; ++i) ran += RollOnce(name) ? 1 : 0;
            UE_LOGI("[WORLD-DRILL] [C] %s: this peer's own roll ran %d of %d times", name.c_str(), ran, tries);
            SayState("C", name, since);
        } else if (name == "fleshRain") {
            void* cls = ue_wrap::asset_load::LoadObjectByPath(kRainPath);
            void* made = cls ? ue_wrap::engine::SpawnActor(cls, {0.f, 0.f, 0.f}) : nullptr;
            UE_LOGI("[WORLD-DRILL] [C] fleshRain: this peer's own event_fleshRain_C spawn made %p (class %p)", made, cls);
        } else if (name == "lakeGlow") {
            UE_LOGI("[WORLD-DRILL] [C] lakeGlow: this peer's own ticker_lakeMonsert called: %d", CallVerb(ue_wrap::world_singleton::Gamemode(), L"ticker_lakeMonsert") ? 1 : 0);
        }
    }
}

void HostStep(const std::string& name, uint64_t since) {
    if (name == "b13Return") {
        // Run the three fixtures in separate windows. One guest restart then
        // samples the same save for the removed tree, field and remaining leak.
        static int window = -1;
        const int next = since < 27000 ? 0 : since < 132000 ? 1 : 2;
        if (next < window) return;
        if (next != window) {
            window = next;
            g_phase = 0;
            UE_LOGI("[B13-RETURN] window=%d",window);
        }
        if (window == 0) HostStep("b13Xmas",since);
        else if (window == 1) {
            Field(since-27000);
            // Reproduce the signed clock from the failing return01 host, leaving
            // the guest's local roll and both peers' other fields untouched.
            static bool setTime = false;
            if (since >= 116000 && !setTime) {
                auto* fog = LiveInstanceOf(L"weatherFogController_C");
                int32_t offset = -1;
                std::wstring type;
                if (fog && R::PropertyOffsetAndClass(R::ClassOf(fog),L"Time",offset,type) &&
                    type == L"FloatProperty" && offset >= 0) {
                    const float value = -185.091f;
                    std::memcpy(static_cast<uint8_t*>(fog)+offset,&value,sizeof(value));
                    setTime = true;
                    UE_LOGI("[B13-RETURN] signed host fog time=%.3f",value);
                }
            }
        }
        else HostStep("b13RepairHold",since-132000);
        return;
    }
    if (name == "b13Orbit") {
        // Use the spawner's own wrap and spawn path. The orb's BeginPlay needs the
        // initialisation its spawner provides between the two deferred-spawn calls.
        if (since >= 8000 && since < 30000 && !g_hostDone &&
            (!g_lastSayHost || since >= g_lastSayHost + 250)) {
            g_lastSayHost = since;
            if (CountLive(L"npc_orborb_C")) {
                g_hostDone = true;
                UE_LOGI("[B13-ORBIT] host orb appeared after %d wraps",g_hostTries);
            } else if (void* spawner = LiveInstanceOf(L"blackballSpawner_C")) {
                int32_t laps=-1, angle=-1;
                std::wstring a,b;
                if (R::PropertyOffsetAndClass(R::ClassOf(spawner), L"laps", laps,a) &&
                    R::PropertyOffsetAndClass(R::ClassOf(spawner), L"Angle",angle,b) &&
                    a==L"IntProperty" && b==L"FloatProperty" && laps>=0 && angle>=0) {
                    auto* bytes = static_cast<uint8_t*>(spawner);
                    const int32_t wrap = 241;
                    const float degrees = 540.f;
                    std::memcpy(bytes+laps,&wrap,sizeof(wrap));
                    std::memcpy(bytes+angle,&degrees,sizeof(degrees));
                    if (++g_hostTries==1) UE_LOGI("[B13-ORBIT] host orb first wrap");
                }
            }
        }
        if (since >= 9000 && !g_hostCalled1) {
            g_hostCalled1 = true;
            auto* controller = LiveInstanceOf(L"grayEventController_C");
            const bool ran = controller && !CountLive(L"grayTest_C") && CallVerb(controller,L"spawn");
            UE_LOGI("[B13-ORBIT] gray controller spawn=%d",ran);
        }
        constexpr int times[] = {6,12,21};
        if (g_phase >= 3 || since/1000 < static_cast<uint64_t>(times[g_phase])) return;
        if (g_phase++ == 0) {
            void* controller = LiveInstanceOf(L"grayEventController_C");
            auto* player = coop::players::Registry::Get().Local();
            ue_wrap::FVector at{};
            const bool moved = controller && player && ue_wrap::engine::TryGetActorLocation(controller,at) &&
                ue_wrap::engine::TeleportTo(player,{at.X+150.f,at.Y,at.Z+90.f},{});
            UE_LOGI("[B13-ORBIT] moved to Grays=%d",moved);
        } else {
            void* ship = LiveInstanceOf(L"arirShip_tower_C");
            const bool want = g_phase == 2;
            const bool ran = ship && ReadFlag(ship,L"Visible") != want && CallVerb(ship,L"appear",L"Dir",want);
            UE_LOGI("[B13-ORBIT] host radio want=%d ran=%d",want,ran);
        }
        return;
    }
    if (name == "b13Xmas" || name == "b13Pumpkins") {
        const bool winter = name == "b13Xmas";
        static ue_wrap::CachedObjRef placedTree;
        // These one-shot fixtures are process scoped. Do not re-arm a destroyed tree when a guest rejoins.
        static bool started = false;
        if (g_phase == 0) {
            if (started) return;
            void* gm = ue_wrap::world_singleton::Gamemode();
            int32_t off = -1;
            uint8_t mask = 0;
            const auto flag = winter ? L"isChristmas" : L"isHalloween";
            if (!gm || !R::FindBoolProperty(R::ClassOf(gm), flag, off, mask) || off < 0 || !mask) return;
            *(static_cast<uint8_t*>(gm)+off) |= mask;
            started = true;
            ++g_phase;
            UE_LOGI("[B13-SEASON] host enabled %ls=%d",flag,ReadFlag(gm,flag));
        }
        if (g_phase == 1 && since >= 6000) {
            ++g_phase;
            if (winter) {
                if (!CountLive(L"prop_xmastree_C")) placedTree.Set(PlaceProp(L"prop_xmastree_C"));
            } else if (!CountLive(L"halloweenMaster_C")) {
                auto* type = R::FindClass(L"halloweenMaster_C");
                if (type) ue_wrap::engine::SpawnActor(type, {0.f,0.f,0.f});
            }
        }
        if (winter && g_phase == 2 && since >= 18000) {
            ++g_phase;
            void* tree = placedTree.Get();
            ue_wrap::FVector at{};
            auto* player = coop::players::Registry::Get().Local();
            const bool ran = tree && player && ue_wrap::engine::TryGetActorLocation(tree,at) &&
                ue_wrap::int_objects::InvokeAddDamage(tree,player,10000.f,at,{});
            UE_LOGI("[B13-SEASON] host tree damage=%d",ran);
        }
        if (winter && g_phase == 3 && since >= 24000) {
            ++g_phase;
            void* tree = placedTree.Get();
            // A surviving fixture is removed explicitly to test rejoin independently of damage.
            const bool removed = tree && ue_wrap::engine::DestroyActor(tree);
            UE_LOGI("[B13-SEASON] host tree survived=%d fixture removal=%d",tree != nullptr,removed);
        }
        if (!winter && g_phase >= 2 && g_phase < 15 && since >= 14000u + 2500u*(g_phase-2)) {
            ++g_phase;
            void* master = LiveInstanceOf(L"halloweenMaster_C");
            const bool ran = master && CallVerb(master,L"addPumpkin");
            UE_LOGI("[B13-SEASON] host addPumpkin step=%d ran=%d",g_phase-2,ran);
        }
        return;
    }
    if (name == "b13Flood" || name == "b13Repair" || name == "b13RepairTape" || name == "b13RepairHold") {
        // Keep just the second leak across a rejoin. A reset of g_phase must not start a new flood.
        static bool holding = false;
        if (holding) return;
        constexpr unsigned times[] = {6, 16, 32, 50, 62};
        if (g_phase >= 5 || since / 1000 < times[g_phase]) return;
        coop::event_world_sync::Basement b{};
        if (!coop::event_world_sync::ReadBasement(b)) return;
        bool ran = false;
        switch (g_phase++) {
        case 0: ran = CallVerb(b.pipes[2], L"State", L"damaged", true); break;
        case 1: ran = coop::event_world_sync::SetWaterLevel(b.water, 42.f); break;
        case 2: ran = CallVerb(b.pipes[7], L"State", L"damaged", true); break;
        case 3:
            ran = name == "b13Flood" ? CallVerb(b.pipes[2], L"State", L"damaged", false) : b.mask == 128;
            holding = name == "b13RepairHold";
            break;
        case 4: ran = CallVerb(b.pipes[7], L"State", L"damaged", false) &&
                      coop::event_world_sync::SetWaterLevel(b.water, 0.f); break;
        }
        UE_LOGI("[B13-WATER] phase=%d ran=%d", g_phase, ran);
        return;
    }
    if (name == "b13Field") { Field(since); return; }
    if (SayDue(since, g_lastSayHost, 10000, name == "earthTp" ? 140000 : 70000)) SayState("H", name, since);
    if (!g_hostStood && since >= 2000) {
        g_hostStood = true;
        const wchar_t* path = nullptr;
        if (const wchar_t* cls = LevelClassOf(name, &path)) StandIfAbsent("H", cls, path, {kStandX, kStandY, kStandZ});
    }
    if (name == "earthTpHold" && !g_hostCalled1 && since >= 4000) {
        g_hostCalled1 = true;
        UE_LOGI("[WORLD-DRILL] [H] earthTpHold: the sky put into the black hole by the game's own two writes: %d", SKY::CallBlackHole(true) ? 1 : 0);
    }
    if (name == "arirShip") {
        void* tower = LiveInstanceOf(L"arirShipAppear_C");
        for (int step = 0; step < 2 && tower; ++step) {
            bool& called = step == 0 ? g_hostCalled1 : g_hostCalled2;
            if (called || since < (step == 0 ? 16000u : 50000u)) continue;
            called = true;
            void* fn = R::FindDispatchFunctionCached(R::ClassOf(tower), L"runTrigger");
            ue_wrap::ParamFrame f(fn);
            bool ran = false;
            if (fn && f.valid()) {
                f.Set<void*>(L"owner", tower);
                f.Set<int32_t>(L"index", step);
                ran = ue_wrap::Call(tower, f);
            }
            UE_LOGI("[WORLD-DRILL] [H] arirShip: the tower's runTrigger(index %d) called: %d", step, ran ? 1 : 0);
        }
    }
    if (name == "lakeGlow") {
        void* lake = LiveInstanceOf(L"lakeglow_C");
        if (lake && !g_hostCalled1 && since >= 10000) {
            g_hostCalled1 = true;
            UE_LOGI("[WORLD-DRILL] [H] lakeGlow: setActive(true) called: %d", CallVerb(lake, L"setActive", L"activate", true) ? 1 : 0);
        }
        if (lake && !g_hostCalled2 && since >= 50000) {
            g_hostCalled2 = true;
            UE_LOGI("[WORLD-DRILL] [H] lakeGlow: setActive(false) called: %d", CallVerb(lake, L"setActive", L"activate", false) ? 1 : 0);
        }
    }
    if (IsRollDrill(name) && !g_hostDone && since >= 8000) {
        // Forty rolls to a tick, until the roll has come up once (a 0.5 % or 2.5 % or 8 % chance each).
        for (int i = 0; i < 40 && !g_hostDone; ++i) {
            RollOnce(name);
            ++g_hostTries;
            if (RolledYet(name)) {
                g_hostDone = true;
                UE_LOGI("[WORLD-DRILL] [H] %s: the game's own roll came up after %d call(s)", name.c_str(), g_hostTries);
            }
        }
        if (!g_hostDone && g_hostTries >= 4000) {
            g_hostDone = true;
            UE_LOGW("[WORLD-DRILL] [H] FAIL %s: %d calls of the game's roll made nothing (the world may hold no such object)", name.c_str(), g_hostTries);
        }
    }
    // A head's locker is opened 40 s on, the call a use makes: the lockerguy scare, and the open reaching the other peer's locker.
    if (name == "lockerHead" && g_hostDone && !g_hostCalled1 && since >= 40000) {
        g_hostCalled1 = true;
        for (void* l : R::FindObjectsByClass(L"locker_C")) {
            if (!l || !R::IsLive(l) || !ReadFlag(l, L"head")) continue;
            UE_LOGI("[WORLD-DRILL] [H] lockerHead: the head locker's open(true) called: %d", CallVerb(l, L"open", L"opened", true) ? 1 : 0);
            break;
        }
    }
    if (name == "lockerCorpse" && !g_hostCalled1 && since >= 6000) {
        g_hostCalled1 = true;
        void* player = coop::players::Registry::Get().Local();
        ue_wrap::FVector at{};
        if (!player || !ue_wrap::engine::TryGetActorLocation(player, at)) {
            UE_LOGW("[WORLD-DRILL] [H] FAIL lockerCorpse: no host player to stand the corpse beside");
            return;
        }
        SayState("H", name, since);
        g_stood = Stand(kCorpsePath, {at.X + 700.f, at.Y, at.Z + 50.f});
        UE_LOGI("[WORLD-DRILL] [H] lockerCorpse: the game's own corpse class stood 7 m from the host's player: %p", g_stood);
    }
    if (name == "fleshRain" && !g_hostCalled1 && since >= 8000) {
        g_hostCalled1 = true;
        g_stood = Stand(kRainPath, {0.f, 0.f, 0.f});
        UE_LOGI("[WORLD-DRILL] [H] fleshRain: the game's own rain class stood at the origin, where the day cycle's roll puts it: %p", g_stood);
    }
}

void OnDisconnect() {
    g_floatKeys.clear();
    g_initiallyAwake.clear();
    g_probedWake = false;
    g_storyKeys.clear();
    g_phase = 0;
    g_repairAt = 0;
    g_snowUsed = g_boxUsed = false;
    g_seen = g_observed = 0;
    g_clientSeenMs = 0;
    g_clientStood = g_clientRolled = false;
    g_hostStood = g_hostCalled1 = g_hostCalled2 = g_hostDone = false;
    g_hostTries = 0;
    g_lastSayHost = g_lastSayClient = 0;
    g_stood = nullptr;
}

}  // namespace coop::dev::world_event_drill
