// coop/world/bury_policy.h -- pure host-authoritative policy for B17.4 buried loot & mining.
//
// Covers buried mound state machine (Buried -> Detected -> Dug), single-award atomic dig,
// host-side metal detector nearest-mound query (RAW-179, RAW-245), and crystal/coal vein
// mining hit tracker (RAW-185, RAW-458, RAW-552).

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::bury_policy {

inline constexpr float kMaxCoordCm = 500000.0f;
inline constexpr float kDefaultDetectorRadiusCm = 1200.0f;
inline constexpr int32_t kDefaultVeinHitsToDrop = 3;
inline constexpr size_t kMaxMounds = 256;

enum class BuryOp : uint8_t {
    DetectMound = 1,
    DigMound    = 2,
    MineVein    = 3,
    PlaceMound  = 4,
};

enum class MoundState : uint8_t {
    Buried   = 0,
    Detected = 1,
    Dug      = 2,
};

enum class BuryStatus : uint8_t {
    Accepted          = 0,
    RefusedRole       = 1,
    RefusedOp         = 2,
    RefusedBounds     = 3,
    RefusedNotFound   = 4,
    RefusedAlreadyDug = 5,
    RefusedClass      = 6,
};

inline bool IsMiningClass(std::wstring_view cls) {
    return cls == L"prop_radCrystal_C" || cls == L"prop_radCrystal_quartz_C" || cls == L"prop_coalVein_C";
}

inline bool IsMiningClassAscii(std::string_view cls) {
    constexpr std::wstring_view allowed[] = {
        L"prop_radCrystal_C", L"prop_radCrystal_quartz_C", L"prop_coalVein_C",
    };
    for (auto w : allowed) {
        if (cls.size() != w.size()) continue;
        bool eq = true;
        for (size_t i = 0; i < cls.size(); ++i) {
            unsigned char a = static_cast<unsigned char>(cls[i]);
            wchar_t b = w[i];
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + 32);
            if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b + 32);
            if (static_cast<wchar_t>(a) != b) { eq = false; break; }
        }
        if (eq) return true;
    }
    return false;
}

inline bool FiniteLoc(float x, float y, float z) {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) &&
           std::fabs(x) <= kMaxCoordCm && std::fabs(y) <= kMaxCoordCm && std::fabs(z) <= kMaxCoordCm;
}

struct MoundRecord {
    uint32_t moundId = 0;
    float x = 0, y = 0, z = 0;
    MoundState state = MoundState::Buried;
    uint8_t awardedSlot = 0;
    uint32_t lastReqId = 0;
    std::string lootClass;
};

class MoundLedger {
public:
    void Upsert(const MoundRecord& m) {
        if (m.moundId == 0) return;
        if (mounds_.find(m.moundId) == mounds_.end() && mounds_.size() >= kMaxMounds) {
            mounds_.erase(mounds_.begin());
        }
        mounds_[m.moundId] = m;
    }

    bool Lookup(uint32_t moundId, MoundRecord& out) const {
        auto it = mounds_.find(moundId);
        if (it == mounds_.end()) return false;
        out = it->second;
        return true;
    }

    // Host-side nearest un-dug mound within radiusCm (RAW-179, RAW-245).
    bool QueryNearestMound(float x, float y, float z, float radiusCm, MoundRecord& out, float& outDistCm) const {
        if (!FiniteLoc(x, y, z) || !std::isfinite(radiusCm) || radiusCm <= 0.0f) return false;
        float bestSq = radiusCm * radiusCm;
        bool found = false;
        for (const auto& kv : mounds_) {
            const auto& m = kv.second;
            if (m.state == MoundState::Dug) continue;
            const float dx = m.x - x, dy = m.y - y, dz = m.z - z;
            const float dSq = dx * dx + dy * dy + dz * dz;
            if (dSq <= bestSq) {
                bestSq = dSq;
                out = m;
                found = true;
            }
        }
        if (found) outDistCm = std::sqrt(bestSq);
        return found;
    }

    bool MarkDetected(uint32_t moundId, uint32_t reqId) {
        auto it = mounds_.find(moundId);
        if (it == mounds_.end() || it->second.state == MoundState::Dug) return false;
        it->second.state = MoundState::Detected;
        it->second.lastReqId = reqId;
        return true;
    }

    // Atomic single-award dig: returns Accepted only for the first dig; repeat/concurrent returns RefusedAlreadyDug.
    BuryStatus DigMound(uint32_t moundId, uint8_t slot, uint32_t reqId) {
        auto it = mounds_.find(moundId);
        if (it == mounds_.end()) return BuryStatus::RefusedNotFound;
        if (it->second.state == MoundState::Dug) return BuryStatus::RefusedAlreadyDug;
        it->second.state = MoundState::Dug;
        it->second.awardedSlot = slot;
        it->second.lastReqId = reqId;
        return BuryStatus::Accepted;
    }

    void Clear() { mounds_.clear(); }
    size_t Size() const { return mounds_.size(); }

    std::vector<MoundRecord> Snapshot() const {
        std::vector<MoundRecord> out;
        out.reserve(mounds_.size());
        for (const auto& kv : mounds_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, MoundRecord> mounds_;
};

class VeinMineTracker {
public:
    // Returns true when hit threshold is reached and ore should drop (resets counter).
    bool RecordHit(uint32_t veinId, int32_t hitsToDrop = kDefaultVeinHitsToDrop) {
        if (veinId == 0 || hitsToDrop <= 0) return false;
        int32_t& h = hits_[veinId];
        ++h;
        if (h >= hitsToDrop) {
            h = 0;
            return true;
        }
        return false;
    }

    int32_t Hits(uint32_t veinId) const {
        auto it = hits_.find(veinId);
        return it == hits_.end() ? 0 : it->second;
    }

    void Clear() { hits_.clear(); }

private:
    std::unordered_map<uint32_t, int32_t> hits_;
};

}  // namespace coop::bury_policy
