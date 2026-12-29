// coop/props/rc_control_policy.h -- pure host-authoritative policy for B17.6 recon drone & sled.
//
// Exclusive single-pilot lease table for prop_rdrone_C (explicitly rejecting cargo drone_C
// owned by B02.6!) and prop_sled_C (RAW-147, RAW-154, RAW-691). Supports ReleaseAllForSlot
// on disconnect and stale lease expiry.

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::rc_control_policy {

inline constexpr float kMaxCoordCm = 500000.0f;
inline constexpr float kMaxEnergy = 100.0f;
inline constexpr uint64_t kLeaseTimeoutMs = 15000ull;

enum class RcOp : uint8_t {
    AcquireLease = 1,
    ReleaseLease = 2,
    UpdateState  = 3,
};

enum class RcStatus : uint8_t {
    Accepted      = 0,
    RefusedRole   = 1,
    RefusedClass  = 2,
    RefusedBusy   = 3,
    RefusedNotOwner = 4,
    RefusedBounds = 5,
};

inline bool IsAllowedRcClass(std::wstring_view cls) {
    // Explicitly reject cargo drone_C (B02.6).
    return cls == L"prop_rdrone_C" || cls == L"prop_sled_C";
}

inline bool IsAllowedRcClassAscii(std::string_view cls) {
    constexpr std::wstring_view allowed[] = {L"prop_rdrone_C", L"prop_sled_C"};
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

inline bool ValidState(float x, float y, float z, float energy) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(energy))
        return false;
    if (std::fabs(x) > kMaxCoordCm || std::fabs(y) > kMaxCoordCm || std::fabs(z) > kMaxCoordCm)
        return false;
    return energy >= 0.0f && energy <= kMaxEnergy;
}

struct RcLease {
    uint32_t actorId = 0;
    uint8_t  pilotSlot = 0;
    uint64_t lastTouchMs = 0;
    float    x = 0, y = 0, z = 0;
    float    energy = kMaxEnergy;
    uint8_t  flags = 0; // bit0=power, bit1=light
    std::string className;
};

class RcLeaseTable {
public:
    RcStatus Acquire(uint32_t actorId, uint8_t slot, std::string_view className, uint64_t nowMs) {
        if (actorId == 0 || !IsAllowedRcClassAscii(className)) return RcStatus::RefusedClass;
        ExpireStale(nowMs);
        auto it = leases_.find(actorId);
        if (it != leases_.end() && it->second.pilotSlot != slot) {
            return RcStatus::RefusedBusy;
        }
        RcLease& l = leases_[actorId];
        l.actorId = actorId;
        l.pilotSlot = slot;
        l.lastTouchMs = nowMs;
        l.className = std::string(className);
        return RcStatus::Accepted;
    }

    RcStatus Release(uint32_t actorId, uint8_t slot) {
        auto it = leases_.find(actorId);
        if (it == leases_.end()) return RcStatus::Accepted;
        if (it->second.pilotSlot != slot && slot != 0) return RcStatus::RefusedNotOwner;
        leases_.erase(it);
        return RcStatus::Accepted;
    }

    RcStatus Update(uint32_t actorId, uint8_t slot, float x, float y, float z,
                    float energy, uint8_t flags, uint64_t nowMs) {
        if (!ValidState(x, y, z, energy)) return RcStatus::RefusedBounds;
        ExpireStale(nowMs);
        auto it = leases_.find(actorId);
        if (it == leases_.end() || it->second.pilotSlot != slot) return RcStatus::RefusedNotOwner;
        it->second.x = x; it->second.y = y; it->second.z = z;
        it->second.energy = energy;
        it->second.flags = flags;
        it->second.lastTouchMs = nowMs;
        return RcStatus::Accepted;
    }

    // Releases every lease held by `slot` and returns the released actorIds (for wire broadcast).
    std::vector<uint32_t> ReleaseAllForSlot(uint8_t slot) {
        std::vector<uint32_t> released;
        for (auto it = leases_.begin(); it != leases_.end();) {
            if (it->second.pilotSlot == slot) {
                released.push_back(it->first);
                it = leases_.erase(it);
            } else {
                ++it;
            }
        }
        return released;
    }

    std::vector<uint32_t> ExpireStale(uint64_t nowMs) {
        std::vector<uint32_t> expired;
        for (auto it = leases_.begin(); it != leases_.end();) {
            if (nowMs > it->second.lastTouchMs && (nowMs - it->second.lastTouchMs) > kLeaseTimeoutMs) {
                expired.push_back(it->first);
                it = leases_.erase(it);
            } else {
                ++it;
            }
        }
        return expired;
    }

    bool Lookup(uint32_t actorId, RcLease& out) const {
        auto it = leases_.find(actorId);
        if (it == leases_.end()) return false;
        out = it->second;
        return true;
    }

    size_t Size() const { return leases_.size(); }
    void Clear() { leases_.clear(); }

    std::vector<RcLease> Snapshot() const {
        std::vector<RcLease> out;
        out.reserve(leases_.size());
        for (const auto& kv : leases_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, RcLease> leases_;
};

}  // namespace coop::rc_control_policy
