// coop/props/prop_verb_policy.h -- pure host-authoritative policy for Block B16 prop verbs.
//
// Engine-free and header-only so standalone C++ unit tests can verify every class rule,
// monotonic drain rule, dedup window, state ledger, and refusal code offline.

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::prop_verb_policy {

inline constexpr float kDefaultMaxReachCm = 450.0f;
inline constexpr uint32_t kDefaultDedupWindowMs = 250u;
inline constexpr float kMaxFluidLevel = 100.0f;
inline constexpr float kMaxFireExtCharge = 1.0f;
inline constexpr size_t kMaxLedgerEntries = 512;

enum class VerbKind : uint8_t {
    ActionOption = 1,
    PlantHarvest = 2,
    Damage       = 3,
    BucketEdit   = 4,
    FireExtState = 5,
    Nametag      = 6,
    PhotoFlash   = 7,
};

enum class VerbStatus : uint8_t {
    Accepted      = 0,
    RefusedReach  = 1,
    RefusedClass  = 2,
    RefusedBounds = 3,
    RefusedDedup  = 4,
    RefusedOrder  = 5,
    RefusedRole   = 6,
};

struct PropVerbClassRule {
    std::wstring_view className;
    VerbKind defaultVerb;
    int32_t allowedActionMin;  // -1 means any action index
    int32_t allowedActionMax;  // -1 means any action index
    bool monotonicDrain;
    bool hostOnlyTrigger;
    const char* group;         // e.g. "B16.2", "B16.3", "B16.6", "B16.7", "B16.8"
};

inline constexpr PropVerbClassRule kClassRules[] = {
    // B16.2 -- Food & consumables (delegated MRE, first aid, raw foods, counted foods, leftovers)
    {L"prop_food_mre_C",                VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_firstAid_C",                VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_cookingFood_rawPatty_C",    VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_cookingFood_rawSausage_C",  VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_cookingFood_doughBurger_C", VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_cookingFood_doughHotdog_C", VerbKind::ActionOption, 4, 4,  false, false, "B16.2"},
    {L"prop_food_coffeeCup_C",          VerbKind::ActionOption, -1, -1, true, false, "B16.2"},
    {L"prop_food_pizza_C",              VerbKind::ActionOption, -1, -1, true, false, "B16.2"},
    {L"prop_bandageBag_C",              VerbKind::ActionOption, 4, 4,  true,  false, "B16.2"},
    {L"prop_scubaMask_C",               VerbKind::ActionOption, 4, 4,  true,  false, "B16.2"},
    {L"prop_toiletRoll_C",              VerbKind::ActionOption, 4, 4,  true,  false, "B16.2"},
    {L"prop_brickStack_C",              VerbKind::ActionOption, 4, 4,  true,  false, "B16.2"},
    {L"prop_vaccine_C",                 VerbKind::ActionOption, -1, -1, true, false, "B16.2"},
    {L"prop_spatula_C",                 VerbKind::ActionOption, -1, -1, false, false, "B16.2"},
    {L"prop_soap_C",                    VerbKind::ActionOption, -1, -1, true, false, "B16.2"},

    // B16.3 -- Workbenches, destructible secret wall, smoke detector, butter churn
    {L"prop_asologoPiece_C",            VerbKind::Damage,       -1, -1, true, false, "B16.3"},
    {L"prop_basementSecretWall_C",      VerbKind::Damage,       -1, -1, true, false, "B16.3"},
    {L"prop_workbench_C",               VerbKind::ActionOption, -1, -1, false, false, "B16.3"},
    {L"prop_workbench_portable_C",      VerbKind::ActionOption, -1, -1, false, false, "B16.3"},
    {L"prop_butterChurn_C",             VerbKind::ActionOption, -1, -1, false, false, "B16.3"},
    {L"prop_smokeDetec_C",              VerbKind::ActionOption, -1, -1, false, true,  "B16.3"},

    // B16.4 -- Fluids & extinguishers (also handled by dedicated bucket_sync / fireext_thrust_sync)
    {L"prop_fireExt_C",                 VerbKind::FireExtState, -1, -1, true, false, "B16.4"},
    {L"prop_bucket_C",                  VerbKind::BucketEdit,   -1, -1, false, false, "B16.4"},
    {L"prop_bucket_mop_C",              VerbKind::BucketEdit,   -1, -1, false, false, "B16.4"},

    // B16.6 -- Plants, bee boxes, compost
    {L"growingPlant_C",                 VerbKind::PlantHarvest, 4, 4,  false, false, "B16.6"},
    {L"prop_beebox_C",                  VerbKind::ActionOption, 4, 4,  false, false, "B16.6"},
    {L"prop_compostBucket_C",           VerbKind::ActionOption, -1, -1, false, false, "B16.6"},

    // B16.7 -- Lights, nametags, copper wire, tripods, table clock, camera flash
    {L"prop_nametag_C",                 VerbKind::Nametag,      -1, -1, false, false, "B16.7"},
    {L"prop_copperWire_C",              VerbKind::ActionOption, -1, -1, true,  false, "B16.7"},
    {L"prop_crankFlashlight_C",         VerbKind::ActionOption, -1, -1, false, false, "B16.7"},
    {L"prop_tripod_C",                  VerbKind::ActionOption, -1, -1, false, false, "B16.7"},
    {L"prop_tableClock_C",              VerbKind::ActionOption, -1, -1, false, false, "B16.7"},
    {L"prop_camera_C",                  VerbKind::PhotoFlash,   -1, -1, false, false, "B16.7"},

    // B16.8 -- Interactive props & rituals
    {L"prop_partyDemon_C",              VerbKind::Damage,       -1, -1, false, false, "B16.8"},
    {L"prop_tio_C",                     VerbKind::Damage,       -1, -1, true,  false, "B16.8"},
    {L"prop_goose_C",                   VerbKind::Damage,       -1, -1, false, false, "B16.8"},
    {L"arirCrate_C",                    VerbKind::ActionOption, -1, -1, false, false, "B16.8"},
    {L"prop_safe_C",                    VerbKind::ActionOption, -1, -1, false, false, "B16.8"},
    {L"prop_furfurAltar_C",             VerbKind::ActionOption, -1, -1, false, false, "B16.8"},
    {L"prop_lambert_C",                 VerbKind::ActionOption, -1, -1, false, false, "B16.8"},
};

inline const PropVerbClassRule* FindRule(std::wstring_view className) {
    for (const auto& rule : kClassRules) {
        if (rule.className == className) return &rule;
    }
    return nullptr;
}

// Case-insensitive ASCII compare helper for narrow wire class names.
inline bool EqualsIgnoreCaseAscii(std::string_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        wchar_t cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
        if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb + 32);
        if (static_cast<wchar_t>(ca) != cb) return false;
    }
    return true;
}

inline const PropVerbClassRule* FindRuleAscii(std::string_view className) {
    for (const auto& rule : kClassRules) {
        if (EqualsIgnoreCaseAscii(className, rule.className)) return &rule;
    }
    return nullptr;
}

// Monotonic drain helper for fire extinguishers and finite-use consumables.
// Rejects non-finite values, clamps into [minVal, maxVal], and never allows refilling past `current`.
inline bool ClampMonotonicDrain(float current, float requested, float minVal, float maxVal, float& outAccepted) {
    if (!std::isfinite(current) || !std::isfinite(requested) || !std::isfinite(minVal) || !std::isfinite(maxVal))
        return false;
    if (requested < minVal || requested > maxVal) return false;
    if (requested > current + 1e-4f) return false;
    outAccepted = (requested < current) ? requested : current;
    if (outAccepted < minVal) outAccepted = minVal;
    return true;
}

// Generic fluid level clamp for buckets (allows both fill and drain within [0, maxVal]).
inline bool ClampFluidLevel(float requested, float maxVal, float& outAccepted) {
    if (!std::isfinite(requested) || !std::isfinite(maxVal) || requested < 0.0f || requested > maxVal)
        return false;
    outAccepted = requested;
    return true;
}

// Per-(slot, reqId) dedup + rapid-repeat guard.
class ReqDedupWindow {
public:
    explicit ReqDedupWindow(uint32_t windowMs = kDefaultDedupWindowMs) : windowMs_(windowMs) {}

    bool Accept(uint8_t slot, uint32_t reqId, uint64_t nowMs) {
        if (reqId == 0) return false;
        const uint64_t key = (static_cast<uint64_t>(slot) << 32) | reqId;
        Prune(nowMs);
        if (seen_.find(key) != seen_.end()) return false;
        seen_.emplace(key, nowMs);
        return true;
    }

    void Clear() { seen_.clear(); }
    void ClearSlot(uint8_t slot) {
        for (auto it = seen_.begin(); it != seen_.end();) {
            if (static_cast<uint8_t>(it->first >> 32) == slot) it = seen_.erase(it);
            else ++it;
        }
    }
    size_t Size() const { return seen_.size(); }

private:
    void Prune(uint64_t nowMs) {
        if (seen_.size() < 64) return;
        for (auto it = seen_.begin(); it != seen_.end();) {
            if (nowMs > it->second && (nowMs - it->second) > static_cast<uint64_t>(windowMs_) * 8ull)
                it = seen_.erase(it);
            else
                ++it;
        }
    }

    uint32_t windowMs_;
    std::unordered_map<uint64_t, uint64_t> seen_;
};

struct DecisionInput {
    bool isHost = true;
    uint8_t senderSlot = 0;
    uint32_t reqId = 0;
    VerbKind verb = VerbKind::ActionOption;
    int32_t actionIndex = 0;
    float value = 0.0f;
    float value2 = 0.0f;
    float currentValue = 0.0f;
    float distCm = 0.0f;
    float maxReachCm = kDefaultMaxReachCm;
    std::string_view className;
    bool checkDedup = false;
    uint64_t nowMs = 0;
};

struct DecisionResult {
    VerbStatus status = VerbStatus::Accepted;
    float acceptedValue = 0.0f;
    float acceptedValue2 = 0.0f;
    bool Accepted() const { return status == VerbStatus::Accepted; }
};

inline DecisionResult DecideVerb(const DecisionInput& in, ReqDedupWindow* dedup = nullptr) {
    DecisionResult res{};
    res.acceptedValue = in.value;
    res.acceptedValue2 = in.value2;

    if (!in.isHost) {
        res.status = VerbStatus::RefusedRole;
        return res;
    }
    if (!std::isfinite(in.value) || !std::isfinite(in.value2) || !std::isfinite(in.distCm)) {
        res.status = VerbStatus::RefusedBounds;
        return res;
    }

    const PropVerbClassRule* rule = FindRuleAscii(in.className);
    if (!rule) {
        res.status = VerbStatus::RefusedClass;
        return res;
    }
    if (rule->hostOnlyTrigger && in.senderSlot != 0) {
        res.status = VerbStatus::RefusedRole;
        return res;
    }
    if (in.senderSlot != 0 && in.distCm > in.maxReachCm) {
        res.status = VerbStatus::RefusedReach;
        return res;
    }
    if (in.verb == VerbKind::ActionOption || in.verb == VerbKind::PlantHarvest) {
        if (rule->allowedActionMin >= 0 && in.actionIndex < rule->allowedActionMin) {
            res.status = VerbStatus::RefusedBounds;
            return res;
        }
        if (rule->allowedActionMax >= 0 && in.actionIndex > rule->allowedActionMax) {
            res.status = VerbStatus::RefusedBounds;
            return res;
        }
    }
    if (in.verb == VerbKind::FireExtState) {
        float clamped = 0.0f;
        if (!ClampMonotonicDrain(in.currentValue, in.value, 0.0f, kMaxFireExtCharge, clamped)) {
            res.status = VerbStatus::RefusedOrder;
            return res;
        }
        res.acceptedValue = clamped;
    } else if (in.verb == VerbKind::BucketEdit) {
        float w = 0.0f, c = 0.0f;
        if (!ClampFluidLevel(in.value, kMaxFluidLevel, w) ||
            !ClampFluidLevel(in.value2, kMaxFluidLevel, c)) {
            res.status = VerbStatus::RefusedBounds;
            return res;
        }
        res.acceptedValue = w;
        res.acceptedValue2 = c;
    } else if (in.verb == VerbKind::Damage) {
        if (in.value < 0.0f || in.value > 10000.0f) {
            res.status = VerbStatus::RefusedBounds;
            return res;
        }
    }
    if (in.checkDedup && dedup && in.senderSlot != 0 && !dedup->Accept(in.senderSlot, in.reqId, in.nowMs)) {
        res.status = VerbStatus::RefusedDedup;
        return res;
    }

    res.status = VerbStatus::Accepted;
    return res;
}

// Late-joiner / reconnect state ledger keyed by element id.
struct LedgerEntry {
    uint32_t eid = 0;
    uint32_t lastReqId = 0;
    uint8_t actorSlot = 0;
    VerbKind verb = VerbKind::ActionOption;
    int32_t actionIndex = 0;
    float value = 0.0f;
    float value2 = 0.0f;
    uint8_t flags = 0;
    std::string className;
    std::string text;
};

class VerbStateLedger {
public:
    void Record(const LedgerEntry& e) {
        if (e.eid == 0) return;
        auto it = entries_.find(e.eid);
        if (it == entries_.end() && entries_.size() >= kMaxLedgerEntries) {
            entries_.erase(entries_.begin());
        }
        entries_[e.eid] = e;
    }

    bool Lookup(uint32_t eid, LedgerEntry& out) const {
        auto it = entries_.find(eid);
        if (it == entries_.end()) return false;
        out = it->second;
        return true;
    }

    void Erase(uint32_t eid) { entries_.erase(eid); }
    void Clear() { entries_.clear(); }
    size_t Size() const { return entries_.size(); }

    std::vector<LedgerEntry> Snapshot() const {
        std::vector<LedgerEntry> out;
        out.reserve(entries_.size());
        for (const auto& kv : entries_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, LedgerEntry> entries_;
};

}  // namespace coop::prop_verb_policy
