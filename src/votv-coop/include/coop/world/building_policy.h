// coop/world/building_policy.h -- pure host-authoritative policy for B17.1 building & decor.
//
// Engine-free and header-only so standalone C++ unit tests can verify class allowlists,
// bounds/reach checks, per-slot caps, dedup with ClearSlot, health clamping, and ledger replay.

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::building_policy {

inline constexpr float kMaxCoordCm = 500000.0f;
inline constexpr float kMaxReachCm = 600.0f;
inline constexpr float kMaxHealth = 100.0f;
inline constexpr size_t kMaxPiecesPerSlot = 64;
inline constexpr size_t kMaxLedgerEntries = 512;

enum class BuildOp : uint8_t {
    Place   = 1,
    Remove  = 2,
    Damage  = 3,
    Repair  = 4,
    Preview = 5,
};

enum class BuildStatus : uint8_t {
    Accepted      = 0,
    RefusedRole   = 1,
    RefusedClass  = 2,
    RefusedBounds = 3,
    RefusedReach  = 4,
    RefusedCap    = 5,
    RefusedDedup  = 6,
    RefusedNotFound = 7,
};

inline constexpr std::wstring_view kAllowedBuildClasses[] = {
    L"wall_C",
    L"builtWall_C",
    L"nail_C",
    L"nail_ax_super_C",        // RAW-192
    L"poster_C",               // RAW-059, RAW-071
    L"rug_C",                  // RAW-072
    L"sticker_C",              // RAW-072
    L"faucet_C",               // RAW-072
    L"candle_C",               // RAW-072
    L"stringLights_C",         // RAW-072
    L"prop_wallBuilder_C",     // RAW-189
    L"prop_wallfixer_C",       // RAW-194
    L"prop_wallfixer_Child_C", // RAW-194
};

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

inline bool IsAllowedBuildClass(std::wstring_view cls) {
    for (auto c : kAllowedBuildClasses) {
        if (c == cls) return true;
    }
    return false;
}

inline bool IsAllowedBuildClassAscii(std::string_view cls) {
    for (auto c : kAllowedBuildClasses) {
        if (EqualsIgnoreCaseAscii(cls, c)) return true;
    }
    return false;
}

inline bool FiniteTransform(float x, float y, float z, float pitch, float yaw, float roll) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (!std::isfinite(pitch) || !std::isfinite(yaw) || !std::isfinite(roll)) return false;
    return std::fabs(x) <= kMaxCoordCm && std::fabs(y) <= kMaxCoordCm && std::fabs(z) <= kMaxCoordCm;
}

class BuildDedupWindow {
public:
    bool Accept(uint8_t slot, uint32_t reqId) {
        if (reqId == 0) return false;
        const uint64_t key = (static_cast<uint64_t>(slot) << 32) | reqId;
        if (seen_.find(key) != seen_.end()) return false;
        if (seen_.size() > 1024) seen_.clear();
        seen_.emplace(key, 1u);
        return true;
    }

    void ClearSlot(uint8_t slot) {
        for (auto it = seen_.begin(); it != seen_.end();) {
            if (static_cast<uint8_t>(it->first >> 32) == slot) it = seen_.erase(it);
            else ++it;
        }
    }

    void Clear() { seen_.clear(); }

private:
    std::unordered_map<uint64_t, uint8_t> seen_;
};

struct BuildPiece {
    uint32_t pieceId = 0;
    uint32_t lastReqId = 0;
    uint8_t  ownerSlot = 0;
    float    x = 0, y = 0, z = 0;
    float    pitch = 0, yaw = 0, roll = 0;
    float    health = kMaxHealth;
    uint8_t  flags = 0;
    std::string className;
};

class BuildLedger {
public:
    size_t CountBySlot(uint8_t slot) const {
        size_t n = 0;
        for (const auto& kv : pieces_) {
            if (kv.second.ownerSlot == slot) ++n;
        }
        return n;
    }

    bool Lookup(uint32_t pieceId, BuildPiece& out) const {
        auto it = pieces_.find(pieceId);
        if (it == pieces_.end()) return false;
        out = it->second;
        return true;
    }

    void PlaceOrUpdate(const BuildPiece& p) {
        if (p.pieceId == 0) return;
        if (pieces_.find(p.pieceId) == pieces_.end() && pieces_.size() >= kMaxLedgerEntries) {
            pieces_.erase(pieces_.begin());
        }
        pieces_[p.pieceId] = p;
    }

    bool Remove(uint32_t pieceId) { return pieces_.erase(pieceId) > 0; }
    void Clear() { pieces_.clear(); }
    size_t Size() const { return pieces_.size(); }

    std::vector<BuildPiece> Snapshot() const {
        std::vector<BuildPiece> out;
        out.reserve(pieces_.size());
        for (const auto& kv : pieces_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, BuildPiece> pieces_;
};

struct DecisionInput {
    bool isHost = true;
    uint8_t senderSlot = 0;
    uint32_t reqId = 0;
    uint32_t pieceId = 0;
    BuildOp op = BuildOp::Place;
    float x = 0, y = 0, z = 0;
    float pitch = 0, yaw = 0, roll = 0;
    float matCost = 0;
    float distCm = 0;
    std::string_view className;
    bool checkDedup = false;
};

struct DecisionResult {
    BuildStatus status = BuildStatus::Accepted;
    float healthAfter = kMaxHealth;
    bool Accepted() const { return status == BuildStatus::Accepted; }
};

inline DecisionResult DecideBuild(const DecisionInput& in, BuildLedger& ledger, BuildDedupWindow* dedup = nullptr) {
    DecisionResult res{};
    if (!in.isHost) {
        res.status = BuildStatus::RefusedRole;
        return res;
    }
    if (in.pieceId == 0 || !std::isfinite(in.matCost) || !std::isfinite(in.distCm)) {
        res.status = BuildStatus::RefusedBounds;
        return res;
    }
    if (!IsAllowedBuildClassAscii(in.className)) {
        res.status = BuildStatus::RefusedClass;
        return res;
    }
    if (in.op == BuildOp::Place || in.op == BuildOp::Preview) {
        if (!FiniteTransform(in.x, in.y, in.z, in.pitch, in.yaw, in.roll)) {
            res.status = BuildStatus::RefusedBounds;
            return res;
        }
    }
    if (in.senderSlot != 0 && in.distCm > kMaxReachCm) {
        res.status = BuildStatus::RefusedReach;
        return res;
    }
    if (in.checkDedup && dedup && in.senderSlot != 0 && !dedup->Accept(in.senderSlot, in.reqId)) {
        res.status = BuildStatus::RefusedDedup;
        return res;
    }
    BuildPiece existing{};
    const bool exists = ledger.Lookup(in.pieceId, existing);
    if (in.op == BuildOp::Place) {
        if (!exists && in.senderSlot != 0 && ledger.CountBySlot(in.senderSlot) >= kMaxPiecesPerSlot) {
            res.status = BuildStatus::RefusedCap;
            return res;
        }
        res.healthAfter = exists ? existing.health : kMaxHealth;
    } else if (in.op == BuildOp::Damage) {
        if (!exists) {
            res.status = BuildStatus::RefusedNotFound;
            return res;
        }
        const float dmg = (in.matCost < 0.0f) ? 0.0f : in.matCost;
        res.healthAfter = existing.health - dmg;
        if (res.healthAfter < 0.0f) res.healthAfter = 0.0f;
    } else if (in.op == BuildOp::Repair) {
        if (!exists) {
            res.status = BuildStatus::RefusedNotFound;
            return res;
        }
        const float amt = (in.matCost < 0.0f) ? 0.0f : in.matCost;
        res.healthAfter = existing.health + amt;
        if (res.healthAfter > kMaxHealth) res.healthAfter = kMaxHealth;
    } else if (in.op == BuildOp::Remove) {
        res.healthAfter = 0.0f;
    }
    res.status = BuildStatus::Accepted;
    return res;
}

}  // namespace coop::building_policy
