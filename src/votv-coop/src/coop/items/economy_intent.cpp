// coop/items/economy_intent.cpp -- see coop/items/economy_intent.h.
//
// Zero CustomThunk calls: ATM bill reading and pricing use ui_atm_c.atmentries (TArray<ui_atmentry_C*>)
// and ui_atm_c::getbillcost(type, out cost); achievement awards use save_main_C arrays and
// ue_wrap::data_table::Rows on list_achievements.

#include "coop/items/economy_intent.h"

#include "coop/element/intent_authority.h"
#include "coop/net/intent_bucket.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/player/hand_item.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/player/roster_ledger.h"
#include "coop/save/save_transfer.h"
#include "coop/world/vending_sync.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/save_record.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_family.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/paths.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/devices/miner.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_component.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/economy.h"
#include "ue_wrap/world/world_singleton.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace coop::economy_intent {
namespace {

namespace R  = ue_wrap::reflection;
namespace E  = ue_wrap::engine;
namespace sg = ue_wrap::script_gate;
namespace SR = ue_wrap::save_record;
namespace op = coop::net::economy_op;
namespace fs = std::filesystem;
using Clock  = std::chrono::steady_clock;

UE_FACT_FN(kRowAtmWithdrawBtn,  "economy_intent", L"ui_atm_C",
           L"BndEvt__ui_atm_Button_56_K2Node_ComponentBoundEvent_0_OnButtonClickedEvent__DelegateSignature",
           Declared);
UE_FACT_FN(kRowAtmWithdraw,     "economy_intent", L"atm_C",       L"withdraw",            Declared);
UE_FACT_FN(kRowAtmUsedOn,       "economy_intent", L"atm_C",       L"playerUsedOn",        Declared);
UE_FACT_FN(kRowSaveAchievement, "economy_intent", L"save_main_C", L"progressAchievement", Declared);

constexpr int kTagAtmWithdrawBtn  = 0x45434142;  // 'ECAB'
constexpr int kTagAtmWithdraw     = 0x45434157;  // 'ECAW'
constexpr int kTagAtmUsedOn       = 0x45434155;  // 'ECAU'
constexpr int kTagSaveAchievement = 0x45435341;  // 'ECSA'

constexpr float    kReachUU          = 400.0f;
constexpr int32_t  kMaxWithdrawBills = 50;
constexpr float    kRefundBesideCm   = 70.0f;
constexpr float    kRefundUpCm       = 20.0f;
constexpr coop::net::IntentBudget kBudget{4.0f, 4.0f};

std::atomic<coop::net::Session*> g_session{nullptr};
bool     g_watched = false;
bool     g_settled = false;
uint16_t g_clientSeq = 0;

coop::roster_ledger::PerSlotState<coop::net::IntentBucket> g_rate;
coop::roster_ledger::PerSlotState<uint32_t> g_lastAtmHoldSeq;

// Host paid achievements set for the active save slot.
std::wstring g_loadedSlot;
bool g_paidLoaded = false;
std::unordered_set<std::string> g_paidAwards;

// TLS state bridging save_main_C::progressAchievement PRE -> POST on the game thread.
struct AchCallState {
    bool         active = false;
    std::wstring name;
    bool         wasCompleted = false;
};
thread_local AchCallState t_achCall;

uint64_t NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
}

std::string ToLowerAscii(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c > 0 && c < 128) out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string ToLowerAscii(const char* s, size_t maxLen) {
    std::string out;
    for (size_t i = 0; i < maxLen && s[i] != '\0'; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        out.push_back(c);
    }
    return out;
}

std::wstring FromNarrow(const char* s, size_t maxLen) {
    std::wstring out;
    for (size_t i = 0; i < maxLen && s[i] != '\0'; ++i)
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(s[i])));
    return out;
}

void CopyAscii(const std::wstring& w, char* dst, size_t cap) {
    if (cap == 0) return;
    std::memset(dst, 0, cap);
    size_t n = 0;
    for (wchar_t c : w) {
        if (n + 1 >= cap) break;
        if (c > 0 && c < 128) dst[n++] = static_cast<char>(c);
    }
}

std::wstring KeyOfAtm(void* atm) {
    if (!atm || !R::IsLive(atm)) return {};
    std::wstring k = ue_wrap::prop::GetInteractableKeyString(atm);
    if (!k.empty() && k != L"None") return k;
    k = R::ToString(R::NameOf(atm));
    return k == L"None" ? std::wstring() : k;
}

void* FindAtmByKey(const std::wstring& key) {
    if (key.empty()) return nullptr;
    void* cls = ue_wrap::object_index::ClassByName(L"atm_C");
    void* world = ue_wrap::world_identity::CurrentWorld();
    if (!cls || !world) return nullptr;
    std::vector<void*> found;
    ue_wrap::object_index::ForEachInstanceIncludingDerived(cls, [](void* ctx, void* obj, int32_t) {
        if (obj) static_cast<std::vector<void*>*>(ctx)->push_back(obj);
    }, &found);
    for (void* obj : found) {
        if (!R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) continue;
        if (ue_wrap::world_identity::WorldOf(obj) != world) continue;
        const std::wstring k = KeyOfAtm(obj);
        if (!k.empty() && ::_wcsicmp(k.c_str(), key.c_str()) == 0) return obj;
    }
    return nullptr;
}

void* ReadObjProp(void* obj, const wchar_t* name) {
    if (!obj || !R::IsLive(obj)) return nullptr;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return nullptr;
    void* v = nullptr;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return (v && R::IsLive(v)) ? v : nullptr;
}

int32_t ReadIntProp(void* obj, const wchar_t* name, int32_t fallback = 0) {
    if (!obj || !R::IsLive(obj)) return fallback;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return fallback;
    int32_t v = fallback;
    std::memcpy(&v, static_cast<const uint8_t*>(obj) + off, sizeof(v));
    return v;
}

std::wstring ReadFNameProp(void* obj, const wchar_t* name) {
    if (!obj || !R::IsLive(obj)) return {};
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), name);
    if (off < 0) return {};
    R::FName n{};
    std::memcpy(&n, static_cast<const uint8_t*>(obj) + off, sizeof(n));
    const std::wstring s = R::ToString(n);
    return s == L"None" ? std::wstring() : s;
}

bool ReadBoolProp(void* obj, const wchar_t* name) {
    if (!obj || !R::IsLive(obj)) return false;
    int32_t off = -1;
    uint8_t mask = 0;
    return R::FindBoolProperty(R::ClassOf(obj), name, off, mask) && off >= 0 &&
           (*(static_cast<const uint8_t*>(obj) + off) & mask) != 0;
}

bool CallNoArg(void* obj, const wchar_t* fnName) {
    if (!obj || !R::IsLive(obj)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(obj), fnName);
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    return f.valid() && ue_wrap::Call(obj, f);
}

bool CallGetBillCost(void* uiAtm, int32_t billType, int32_t& outCost) {
    outCost = 0;
    if (!uiAtm || !R::IsLive(uiAtm)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(uiAtm), L"getbillcost");
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid() || !f.Set<int32_t>(L"type", billType)) return false;
    if (!ue_wrap::Call(uiAtm, f)) return false;
    outCost = f.Get<int32_t>(L"cost");
    return outCost > 0;
}

struct AtmBillEntry {
    int32_t      billType = -1;
    int32_t      amount = 0;
    std::wstring billName;
};

std::vector<AtmBillEntry> ReadAtmEntries(void* uiAtm) {
    std::vector<AtmBillEntry> out;
    if (!uiAtm || !R::IsLive(uiAtm)) return out;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(uiAtm), L"atmentries");
    if (off < 0) return out;
    const SR::Arr arr = SR::ReadArr(uiAtm, off);
    if (!arr.data || arr.num <= 0 || arr.num > 64) return out;
    auto* const* items = reinterpret_cast<void* const*>(arr.data);
    for (int32_t i = 0; i < arr.num; ++i) {
        void* entry = items[i];
        if (!entry || !R::IsLive(entry)) continue;
        AtmBillEntry e;
        e.billType = ReadIntProp(entry, L"billtype", -1);
        e.amount   = ReadIntProp(entry, L"amount", 0);
        e.billName = ReadFNameProp(entry, L"bill");
        if (e.billType >= 0 && e.billType < static_cast<int32_t>(coop::net::kEconomyMaxBills) && !e.billName.empty())
            out.push_back(std::move(e));
    }
    return out;
}

void RefundBill(uint8_t slot, const std::wstring& billName, void* atm) {
    ue_wrap::FVector at{};
    bool placed = false;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(slot);
    void* body = (rp && rp->valid()) ? rp->GetActor() : nullptr;
    if (body && E::TryGetActorLocation(body, at)) {
        const ue_wrap::FVector fwd = E::GetActorForwardVector(body);
        at.X += fwd.X * kRefundBesideCm;
        at.Y += fwd.Y * kRefundBesideCm;
        at.Z += kRefundUpCm;
        placed = true;
    } else if (atm && R::IsLive(atm) && E::TryGetActorLocation(atm, at)) {
        at.Z += 60.0f;
        placed = true;
    }
    void* spawned = placed ? ue_wrap::miner::SpawnUpgradeProp(billName.c_str(), at) : nullptr;
    UE_LOGW("[ECONOMY] ATM deposit REFUND slot=%u bill='%ls' spawned=%p", slot, billName.c_str(), spawned);
}

// ---- Persistent paid achievements store (<ModDataDir>/coop_players/<HostSlot>/awards_paid.txt) ----

fs::path AwardsFilePath(const std::wstring& slot) {
    if (slot.empty() || slot == L"." || slot == L".." ||
        slot.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos)
        return {};
    const std::wstring base = ue_wrap::paths::ModDataDir();
    if (base.empty()) return {};
    return fs::path(base) / L"coop_players" / slot / L"awards_paid.txt";
}

void EnsurePaidAwardsLoaded() {
    const std::wstring slot = coop::save_transfer::HostSlot();
    if (g_paidLoaded && slot == g_loadedSlot) return;
    g_paidAwards.clear();
    g_loadedSlot = slot;
    g_paidLoaded = !slot.empty();
    const fs::path path = AwardsFilePath(slot);
    if (path.empty()) return;
    std::error_code ec;
    if (!fs::exists(path, ec)) return;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) g_paidAwards.insert(ToLowerAscii(line.c_str(), line.size()));
    }
    UE_LOGI("[ECONOMY] loaded %zu paid achievement(s) for save slot '%ls'", g_paidAwards.size(), slot.c_str());
}

void PersistPaidAwards() {
    const fs::path path = AwardsFilePath(g_loadedSlot);
    if (path.empty()) return;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.wstring() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            UE_LOGW("[ECONOMY] failed to write '%ls'", tmp.c_str());
            return;
        }
        std::vector<std::string> sorted(g_paidAwards.begin(), g_paidAwards.end());
        std::sort(sorted.begin(), sorted.end());
        for (const std::string& s : sorted) out << s << "\n";
        out.flush();
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(path, ec);
        ec.clear();
        fs::rename(tmp, path, ec);
    }
}

bool ReadAchievementCompleted(void* saveMain, const std::wstring& achName, bool& outFound, bool& outDone) {
    outFound = false;
    outDone = false;
    if (!saveMain || !R::IsLive(saveMain) || achName.empty()) return false;
    void* cls = R::ClassOf(saveMain);
    const int32_t namesOff = R::FindPropertyOffset(cls, L"achievementsnames");
    const int32_t doneOff  = R::FindPropertyOffset(cls, L"achievementscompleted");
    if (namesOff < 0 || doneOff < 0) return false;
    const SR::Arr names = SR::ReadArr(saveMain, namesOff);
    const SR::Arr done  = SR::ReadArr(saveMain, doneOff);
    if (!names.data || !done.data || names.num <= 0 || names.num > 1024) return true;
    const int32_t n = std::min(names.num, done.num);
    for (int32_t i = 0; i < n; ++i) {
        R::FName fn{};
        std::memcpy(&fn, names.data + static_cast<size_t>(i) * sizeof(R::FName), sizeof(fn));
        if (::_wcsicmp(R::ToString(fn).c_str(), achName.c_str()) == 0) {
            outFound = true;
            outDone = (done.data[i] != 0);
            return true;
        }
    }
    return true;
}

int32_t LookupAchievementAward(const std::wstring& achName) {
    if (achName.empty()) return 0;
    // 1. Check live save_main_C::achievements array first.
    if (void* gm = ue_wrap::world_singleton::Gamemode()) {
        if (void* saveMain = ReadObjProp(gm, L"save_main")) {
            void* cls = R::ClassOf(saveMain);
            const int32_t namesOff = R::FindPropertyOffset(cls, L"achievementsnames");
            const int32_t achOff   = R::FindPropertyOffset(cls, L"achievements");
            void* st = achOff >= 0 ? R::ArrayInnerStruct(cls, L"achievements") : nullptr;
            const int32_t awardOff = st ? R::FindPropertyOffsetByPrefix(st, L"award_") : -1;
            const int32_t rawSz = st ? R::StructSize(st) : 0;
            const int32_t stride = rawSz > 0 ? ((rawSz + 7) & ~7) : 0;
            if (namesOff >= 0 && achOff >= 0 && awardOff >= 0 && stride > awardOff) {
                const SR::Arr names = SR::ReadArr(saveMain, namesOff);
                const SR::Arr achs  = SR::ReadArr(saveMain, achOff);
                const int32_t n = std::min(names.num, achs.num);
                if (names.data && achs.data && n > 0 && n <= 1024) {
                    for (int32_t i = 0; i < n; ++i) {
                        R::FName fn{};
                        std::memcpy(&fn, names.data + static_cast<size_t>(i) * sizeof(R::FName), sizeof(fn));
                        if (::_wcsicmp(R::ToString(fn).c_str(), achName.c_str()) == 0) {
                            int32_t award = 0;
                            std::memcpy(&award, achs.data + static_cast<size_t>(i) * stride + awardOff, sizeof(award));
                            return award > 0 ? award : 0;
                        }
                    }
                }
            }
        }
    }
    // 2. Fallback: walk list_achievements UDataTable RowMap directly.
    void* dt = R::FindObject(L"list_achievements", L"DataTable");
    if (!dt) return 0;
    void* rowStruct = ue_wrap::data_table::RowStruct(dt);
    const int32_t awardOff = rowStruct ? R::FindPropertyOffsetByPrefix(rowStruct, L"award_") : -1;
    if (awardOff < 0) return 0;
    std::vector<ue_wrap::data_table::RowRef> rows;
    if (!ue_wrap::data_table::Rows(dt, rows, "economy_intent")) return 0;
    for (const auto& r : rows) {
        if (!r.row) continue;
        if (::_wcsicmp(R::ToString(r.key).c_str(), achName.c_str()) == 0) {
            int32_t award = 0;
            std::memcpy(&award, r.row + awardOff, sizeof(award));
            return award > 0 ? award : 0;
        }
    }
    return 0;
}

// ---- Script gate hooks ----

sg::Verdict OnAtmWithdrawBtnPre(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || s->role() != coop::net::Role::Client || call.fromOurCode || !call.object)
        return sg::Verdict::Run;

    void* atm = ReadObjProp(call.object, L"atm");
    const std::wstring atmKey = KeyOfAtm(atm);
    const auto entries = ReadAtmEntries(call.object);

    coop::net::EconomyIntentPayload p{};
    p.op = op::kAtmWithdraw;
    p.seq = ++g_clientSeq;
    CopyAscii(atmKey, p.targetKey, sizeof(p.targetKey));

    int32_t totalBills = 0;
    uint8_t maxEntries = 0;
    for (const auto& e : entries) {
        if (e.amount <= 0) continue;
        const int32_t qty = std::min(e.amount, kMaxWithdrawBills);
        p.billQty[e.billType] = static_cast<uint16_t>(qty);
        totalBills += qty;
        if (e.billType + 1 > maxEntries) maxEntries = static_cast<uint8_t>(e.billType + 1);
    }
    p.count = maxEntries;

    if (totalBills > 0 && !atmKey.empty()) {
        const bool sent = s->SendReliable(coop::net::ReliableKind::EconomyIntent, &p, sizeof(p));
        UE_LOGI("[ECONOMY] CLIENT SENT AtmWithdraw atm='%ls' totalBills=%d seq=%u sent=%d",
                atmKey.c_str(), totalBills, p.seq, sent ? 1 : 0);
    } else {
        UE_LOGW("[ECONOMY] CLIENT AtmWithdraw skipped (atmKey='%ls' totalBills=%d)", atmKey.c_str(), totalBills);
    }

    CallNoArg(call.object, L"quit");
    CallNoArg(call.object, L"reset");
    return sg::Verdict::Cancel;
}

sg::Verdict OnAtmWithdrawDirectPre(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || s->role() != coop::net::Role::Client || call.fromOurCode)
        return sg::Verdict::Run;
    return sg::Verdict::Cancel;
}

sg::Verdict OnAtmUsedOnPre(const sg::Call& call) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || s->role() != coop::net::Role::Client || call.fromOurCode || !call.object)
        return sg::Verdict::Run;

    void* holdObject = nullptr;
    if (call.locals) {
        const int32_t holdOff = R::FindParamOffset(call.function, L"holdObject");
        if (holdOff >= 0) std::memcpy(&holdObject, call.locals + holdOff, sizeof(holdObject));
    }
    if (!holdObject || !R::IsLive(holdObject)) holdObject = coop::hand_item::LocalHandActor();
    if (!holdObject || !R::IsLive(holdObject)) return sg::Verdict::Run;

    std::wstring billName = ue_wrap::prop::GetPropNameString(holdObject);
    if (billName.empty() || billName == L"None") {
        if (call.locals) {
            const int32_t nmOff = R::FindParamOffset(call.function, L"holdpropname");
            if (nmOff >= 0) {
                R::FName fn{};
                std::memcpy(&fn, call.locals + nmOff, sizeof(fn));
                billName = R::ToString(fn);
            }
        }
    }
    if (billName.empty() || billName == L"None") return sg::Verdict::Run;

    // Verify it is a known bill in this ATM's interface or starts with pmoney_.
    bool isBill = false;
    if (void* uiAtm = ReadObjProp(call.object, L"interface")) {
        for (const auto& e : ReadAtmEntries(uiAtm)) {
            if (::_wcsicmp(e.billName.c_str(), billName.c_str()) == 0) {
                isBill = true;
                break;
            }
        }
    }
    if (!isBill && ToLowerAscii(billName).rfind("pmoney_", 0) == 0) isBill = true;
    if (!isBill) return sg::Verdict::Run;  // let native print "Not a currency"

    const std::wstring atmKey = KeyOfAtm(call.object);
    if (atmKey.empty()) return sg::Verdict::Cancel;

    coop::hand_item::FlushLocalHandNow(*s, holdObject);

    coop::net::EconomyIntentPayload p{};
    p.op = op::kAtmDeposit;
    p.seq = ++g_clientSeq;
    CopyAscii(atmKey, p.targetKey, sizeof(p.targetKey));
    CopyAscii(billName, p.itemName, sizeof(p.itemName));

    if (!s->SendReliable(coop::net::ReliableKind::EconomyIntent, &p, sizeof(p))) {
        UE_LOGW("[ECONOMY] failed to send AtmDeposit bill='%ls' atm='%ls' -- kept", billName.c_str(), atmKey.c_str());
        return sg::Verdict::Cancel;
    }
    E::DestroyActor(holdObject);
    UE_LOGI("[ECONOMY] CLIENT SENT AtmDeposit bill='%ls' atm='%ls' seq=%u (bill consumed)",
            billName.c_str(), atmKey.c_str(), p.seq);
    return sg::Verdict::Cancel;
}

sg::Verdict OnAchievementPre(const sg::Call& call) {
    t_achCall = AchCallState{};
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !call.object || !call.locals) return sg::Verdict::Run;
    const int32_t off = R::FindParamOffset(call.function, L"achievement");
    if (off < 0) return sg::Verdict::Run;
    R::FName fn{};
    std::memcpy(&fn, call.locals + off, sizeof(fn));
    const std::wstring name = R::ToString(fn);
    if (name.empty() || name == L"None") return sg::Verdict::Run;

    bool found = false, done = false;
    ReadAchievementCompleted(call.object, name, found, done);
    t_achCall.active = true;
    t_achCall.name = name;
    t_achCall.wasCompleted = found && done;
    return sg::Verdict::Run;
}

void OnAchievementPost(const sg::Call& call) {
    if (!t_achCall.active) return;
    const AchCallState st = std::move(t_achCall);
    t_achCall = AchCallState{};

    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !call.object) return;

    bool found = false, nowDone = false;
    ReadAchievementCompleted(call.object, st.name, found, nowDone);
    if (!found || !nowDone || st.wasCompleted) return;  // not newly completed

    if (s->role() == coop::net::Role::Host) {
        EnsurePaidAwardsLoaded();
        const std::string key = ToLowerAscii(st.name);
        if (g_paidAwards.insert(key).second) {
            PersistPaidAwards();
            UE_LOGI("[ECONOMY] HOST recorded own achievement unlock '%s' (paid by game)", key.c_str());
        }
        return;
    }

    coop::net::EconomyIntentPayload p{};
    p.op = op::kAwardPay;
    p.seq = ++g_clientSeq;
    CopyAscii(st.name, p.itemName, sizeof(p.itemName));
    const bool sent = s->SendReliable(coop::net::ReliableKind::EconomyIntent, &p, sizeof(p));
    UE_LOGI("[ECONOMY] CLIENT SENT AwardPay '%ls' seq=%u sent=%d", st.name.c_str(), p.seq, sent ? 1 : 0);
}

// ---- Host intent handlers ----

void HandleAtmWithdraw(coop::net::Session& s, const coop::net::EconomyIntentPayload& p, uint8_t slot) {
    if (coop::players::Registry::Get().LifeOf(slot) != coop::players::PuppetLife::Alive) {
        UE_LOGI("[ECONOMY] DENY AtmWithdraw slot=%u -- sender not alive", slot);
        return;
    }
    const std::wstring atmKey = FromNarrow(p.targetKey, sizeof(p.targetKey));
    void* atm = FindAtmByKey(atmKey);
    if (!atm) {
        UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u atm='%ls' -- not found", slot, atmKey.c_str());
        return;
    }
    const auto reach = coop::element::IntentTarget::ForClientIntent(s, slot, kReachUU).Authorize(atm);
    if (!reach) {
        UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u atm='%ls' -- out of reach (%s)",
                slot, atmKey.c_str(), coop::element::OutcomeName(reach.outcome));
        return;
    }
    if (ReadBoolProp(atm, L"isbusy")) {
        UE_LOGI("[ECONOMY] DENY AtmWithdraw slot=%u atm='%ls' -- busy", slot, atmKey.c_str());
        return;
    }
    void* uiAtm = ReadObjProp(atm, L"interface");
    if (!uiAtm) {
        UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u atm='%ls' -- no interface", slot, atmKey.c_str());
        return;
    }

    const auto entries = ReadAtmEntries(uiAtm);
    std::unordered_map<int32_t, std::wstring> billByType;
    for (const auto& e : entries) billByType[e.billType] = e.billName;

    struct SpawnOrder { std::wstring name; int32_t qty; };
    std::vector<SpawnOrder> orders;
    int64_t totalCost = 0;
    int32_t totalBills = 0;
    for (size_t i = 0; i < coop::net::kEconomyMaxBills; ++i) {
        if (p.billQty[i] == 0) continue;
        auto it = billByType.find(static_cast<int32_t>(i));
        if (it == billByType.end()) {
            UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u -- unknown billtype %zu", slot, i);
            return;
        }
        int32_t unitCost = 0;
        if (!CallGetBillCost(uiAtm, static_cast<int32_t>(i), unitCost) || unitCost <= 0) {
            UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u -- invalid cost for billtype %zu", slot, i);
            return;
        }
        const int32_t qty = static_cast<int32_t>(p.billQty[i]);
        totalBills += qty;
        totalCost += static_cast<int64_t>(unitCost) * qty;
        if (totalBills > kMaxWithdrawBills || totalCost <= 0 || totalCost > 100000000) {
            UE_LOGW("[ECONOMY] DENY AtmWithdraw slot=%u -- bills=%d cost=%lld out of bounds",
                    slot, totalBills, static_cast<long long>(totalCost));
            return;
        }
        orders.push_back({it->second, qty});
    }
    if (orders.empty() || totalCost <= 0) return;

    int32_t balance = 0;
    if (!ue_wrap::economy::ReadPoints(&balance) || balance < totalCost) {
        UE_LOGI("[ECONOMY] DENY AtmWithdraw slot=%u -- insufficient funds (%d < %lld)",
                slot, balance, static_cast<long long>(totalCost));
        return;
    }

    if (!ue_wrap::economy::AddPoints(-static_cast<int32_t>(totalCost))) {
        UE_LOGE("[ECONOMY] AtmWithdraw AddPoints(-%lld) failed", static_cast<long long>(totalCost));
        return;
    }

    ue_wrap::FVector loc{};
    if (void* wloc = ReadObjProp(atm, L"withdraw_loc")) {
        loc = E::GetComponentLocation(wloc);
    } else if (!E::TryGetActorLocation(atm, loc)) {
        loc = {};
    } else {
        loc.Z += 40.0f;
    }

    int spawnedCount = 0;
    for (const auto& ord : orders) {
        for (int32_t k = 0; k < ord.qty; ++k) {
            ue_wrap::FVector at = loc;
            at.Z += static_cast<float>(spawnedCount) * 2.0f;
            if (ue_wrap::miner::SpawnUpgradeProp(ord.name.c_str(), at)) ++spawnedCount;
        }
    }
    UE_LOGI("[ECONOMY] HOST AtmWithdraw slot=%u atm='%ls' cost=%lld bills=%d spawned=%d",
            slot, atmKey.c_str(), static_cast<long long>(totalCost), totalBills, spawnedCount);
}

void HandleAtmDeposit(coop::net::Session& s, const coop::net::EconomyIntentPayload& p, uint8_t slot) {
    if (coop::players::Registry::Get().LifeOf(slot) != coop::players::PuppetLife::Alive) {
        UE_LOGI("[ECONOMY] DENY AtmDeposit slot=%u -- sender not alive", slot);
        return;
    }
    if (coop::hand_item::HandStateOwed(slot)) {
        UE_LOGW("[ECONOMY] DENY AtmDeposit slot=%u -- hand state owed", slot);
        return;
    }
    const std::wstring itemName = FromNarrow(p.itemName, sizeof(p.itemName));
    const std::wstring atmKey   = FromNarrow(p.targetKey, sizeof(p.targetKey));
    const std::wstring curItem  = coop::hand_item::HeldItem(slot);
    const std::wstring lastItem = coop::hand_item::LastHeldItem(slot);
    const uint32_t     holdSeq  = coop::hand_item::MainHoldSeq(slot);
    const bool used = (holdSeq != 0 && g_lastAtmHoldSeq[slot] == holdSeq);
    const bool matches = !itemName.empty() &&
        ((::_wcsicmp(curItem.c_str(), itemName.c_str()) == 0) ||
         (!coop::hand_item::HoldsItem(slot) && ::_wcsicmp(lastItem.c_str(), itemName.c_str()) == 0 && holdSeq != 0));
    if (used || !matches) {
        UE_LOGW("[ECONOMY] DENY AtmDeposit slot=%u bill='%ls' -- hand mismatch (cur='%ls' last='%ls' seq=%u used=%d)",
                slot, itemName.c_str(), curItem.c_str(), lastItem.c_str(), holdSeq, used ? 1 : 0);
        return;
    }

    void* atm = FindAtmByKey(atmKey);
    void* uiAtm = atm ? ReadObjProp(atm, L"interface") : nullptr;
    int32_t billType = -1;
    if (uiAtm) {
        for (const auto& e : ReadAtmEntries(uiAtm)) {
            if (::_wcsicmp(e.billName.c_str(), itemName.c_str()) == 0) {
                billType = e.billType;
                break;
            }
        }
    }
    int32_t cost = 0;
    if (billType >= 0) CallGetBillCost(uiAtm, billType, cost);

    if (holdSeq != 0) g_lastAtmHoldSeq[slot] = holdSeq;

    if (!atm || cost <= 0) {
        UE_LOGW("[ECONOMY] DENY AtmDeposit slot=%u atm='%ls' bill='%ls' (cost=%d) -- refunding",
                slot, atmKey.c_str(), itemName.c_str(), cost);
        RefundBill(slot, itemName, atm);
        return;
    }
    const auto reach = coop::element::IntentTarget::ForClientIntent(s, slot, kReachUU).Authorize(atm);
    if (!reach) {
        UE_LOGW("[ECONOMY] DENY AtmDeposit slot=%u atm='%ls' -- out of reach (%s); refunding '%ls'",
                slot, atmKey.c_str(), coop::element::OutcomeName(reach.outcome), itemName.c_str());
        RefundBill(slot, itemName, atm);
        return;
    }
    const bool ok = ue_wrap::economy::AddPoints(cost);
    UE_LOGI("[ECONOMY] HOST AtmDeposit slot=%u atm='%ls' bill='%ls' credit=%d ok=%d",
            slot, atmKey.c_str(), itemName.c_str(), cost, ok ? 1 : 0);
}

void HandleAwardPay(const coop::net::EconomyIntentPayload& p, uint8_t slot) {
    EnsurePaidAwardsLoaded();
    const std::wstring achName = FromNarrow(p.itemName, sizeof(p.itemName));
    const std::string key = ToLowerAscii(p.itemName, sizeof(p.itemName));
    if (key.empty()) return;

    if (g_paidAwards.find(key) != g_paidAwards.end()) {
        UE_LOGI("[ECONOMY] AwardPay slot=%u '%s' -- already paid for this save (ignored)", slot, key.c_str());
        return;
    }
    const int32_t award = LookupAchievementAward(achName);
    if (award <= 0) {
        UE_LOGI("[ECONOMY] AwardPay slot=%u '%s' -- no positive award found (award=%d)", slot, key.c_str(), award);
        return;
    }
    g_paidAwards.insert(key);
    PersistPaidAwards();
    const bool ok = ue_wrap::economy::AddPoints(award);
    UE_LOGI("[ECONOMY] HOST AwardPay slot=%u '%s' credit=%d ok=%d (persisted)", slot, key.c_str(), award, ok ? 1 : 0);
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
    if (g_watched) return;
    const bool a = sg::WatchName(kRowAtmWithdrawBtn,  kTagAtmWithdrawBtn,  &OnAtmWithdrawBtnPre,    nullptr);
    const bool b = sg::WatchName(kRowAtmWithdraw,     kTagAtmWithdraw,     &OnAtmWithdrawDirectPre, nullptr);
    const bool c = sg::WatchName(kRowAtmUsedOn,       kTagAtmUsedOn,       &OnAtmUsedOnPre,         nullptr);
    const bool d = sg::WatchName(kRowSaveAchievement, kTagSaveAchievement, &OnAchievementPre,       &OnAchievementPost);
    g_watched = a && b && c && d;
}

void Tick() {
    if (g_settled || !g_watched) return;
    sg::ResolvePendingNames();
    const bool allLive =
        sg::NameWatchLive(kRowAtmWithdrawBtn,  kTagAtmWithdrawBtn) &&
        sg::NameWatchLive(kRowAtmWithdraw,     kTagAtmWithdraw) &&
        sg::NameWatchLive(kRowAtmUsedOn,       kTagAtmUsedOn) &&
        sg::NameWatchLive(kRowSaveAchievement, kTagSaveAchievement);
    if (allLive) {
        g_settled = true;
        UE_LOGI("[ECONOMY] gates live: ui_atm_C withdraw btn, atm_C withdraw/playerUsedOn, save_main_C progressAchievement");
    } else if (sg::PendingNameCount() == 0) {
        g_settled = true;
        UE_LOGW("[ECONOMY] one or more economy gates did not go live");
    }
}

void OnIntent(coop::net::Session& session, const coop::net::EconomyIntentPayload& payload,
              uint8_t senderSlot) {
    if (session.role() != coop::net::Role::Host) return;
    if (senderSlot < 1 || senderSlot >= coop::net::kMaxPeers) return;
    if (payload.op != op::kVendingHandCoin && !g_rate[senderSlot].Take(kBudget, NowMs())) {
        UE_LOGW("[ECONOMY] DENY slot=%u op=%u -- rate limited", senderSlot, payload.op);
        return;
    }
    switch (payload.op) {
    case op::kAtmWithdraw:     HandleAtmWithdraw(session, payload, senderSlot); break;
    case op::kAtmDeposit:      HandleAtmDeposit(session, payload, senderSlot);  break;
    case op::kAwardPay:        HandleAwardPay(payload, senderSlot);             break;
    case op::kVendingHandCoin: coop::vending_sync::OnHandCoinIntent(session, payload, senderSlot); break;
    default: break;
    }
}

void OnWorldChange() {
    g_paidAwards.clear();
    g_loadedSlot.clear();
    g_paidLoaded = false;
    t_achCall = AchCallState{};
}

void OnDisconnect() {
    OnWorldChange();
    g_clientSeq = 0;
    for (uint8_t slot = 0; slot < coop::net::kMaxPeers; ++slot) {
        g_rate[slot].Reset();
        g_lastAtmHoldSeq[slot] = 0;
    }
}

bool IsAwardPaid(const char* achievementName) {
    if (!achievementName || !*achievementName) return false;
    EnsurePaidAwardsLoaded();
    return g_paidAwards.find(ToLowerAscii(achievementName, 64)) != g_paidAwards.end();
}

void ResetPaidAwardsForTest() {
    g_paidAwards.clear();
    g_paidLoaded = true;
}

}  // namespace coop::economy_intent
