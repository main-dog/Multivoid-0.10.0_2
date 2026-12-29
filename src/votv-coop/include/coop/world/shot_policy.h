// coop/world/shot_policy.h -- pure host-authoritative policy for B17.5 shots & projectiles.
//
// Covers FunGun family, fungun_igetis muzzle clearance offset (RAW-608), arir gun (RAW-165),
// flamethrower (RAW-164), fireball/crossbow/RPG (RAW-180/199/505), kavotia/igetis/doohickey (RAW-177/200/506),
// ceiling stars (RAW-172/202), velocity-stuck blades (RAW-178), thrown plungers (RAW-207/507),
// cookinator/zero-g/disintegrator (RAW-228/230/513), and duplicate shot refusal.

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace coop::shot_policy {

inline constexpr float kMaxCoordCm = 500000.0f;
inline constexpr float kDefaultMuzzleClearanceCm = 45.0f;  // RAW-608: prevents self-explosion inside firing client

enum class ShotOp : uint8_t {
    Fire       = 1,
    BeamStart  = 2,
    BeamStop   = 3,
    StickBlade = 4,
    StickStar  = 5,
};

enum class ShotStatus : uint8_t {
    Accepted      = 0,
    RefusedRole   = 1,
    RefusedClass  = 2,
    RefusedBounds = 3,
    RefusedDedup  = 4,
};

inline constexpr std::wstring_view kAllowedShotClasses[] = {
    L"prop_funGun_C",
    L"fungun_igetis_C",      // RAW-608
    L"prop_arirGun_C",       // RAW-165
    L"prop_flamethrower_C",  // RAW-164
    L"fireball_C",           // RAW-199, RAW-505
    L"crossbowBolt_C",       // RAW-199
    L"kavotiaShot_C",        // RAW-177, RAW-200, RAW-506
    L"tentacleBallShot_C",   // RAW-200
    L"doohickeyLazer_C",     // RAW-200, RAW-506
    L"plungerProjectile_C",  // RAW-207, RAW-507
    L"ceilingstars_C",       // RAW-172, RAW-202
    L"velocityStuck_C",      // RAW-178
    L"prop_cookinator_C",    // RAW-228, RAW-513
    L"prop_zeroGGun_C",      // RAW-230, RAW-513
    L"prop_disintegrator_C", // RAW-230, RAW-513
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

inline bool IsAllowedShotClassAscii(std::string_view cls) {
    for (auto w : kAllowedShotClasses) {
        if (EqualsIgnoreCaseAscii(cls, w)) return true;
    }
    return false;
}

inline bool IsAllowedShotClass(std::wstring_view cls) {
    for (auto w : kAllowedShotClasses) {
        if (cls == w) return true;
    }
    return false;
}

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

inline bool NormalizeDir(float dx, float dy, float dz, Vec3& out) {
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) return false;
    const float lenSq = dx * dx + dy * dy + dz * dz;
    if (lenSq < 1e-6f) return false;
    const float inv = 1.0f / std::sqrt(lenSq);
    out = Vec3{dx * inv, dy * inv, dz * inv};
    return true;
}

// RAW-608: move projectile spawn origin forward along normalized direction so explosive shots
// (especially fungun_igetis) never spawn inside the shooter's capsule.
inline bool ApplyMuzzleOffset(const Vec3& origin, const Vec3& dir, float minClearanceCm,
                              Vec3& outOrigin, Vec3& outNormDir) {
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z)) return false;
    if (std::fabs(origin.x) > kMaxCoordCm || std::fabs(origin.y) > kMaxCoordCm || std::fabs(origin.z) > kMaxCoordCm)
        return false;
    if (!std::isfinite(minClearanceCm) || minClearanceCm < 0.0f) return false;
    if (!NormalizeDir(dir.x, dir.y, dir.z, outNormDir)) return false;
    outOrigin = Vec3{
        origin.x + outNormDir.x * minClearanceCm,
        origin.y + outNormDir.y * minClearanceCm,
        origin.z + outNormDir.z * minClearanceCm,
    };
    return true;
}

class ShotDedupWindow {
public:
    bool Accept(uint8_t slot, uint32_t shotId) {
        if (shotId == 0) return false;
        const uint64_t key = (static_cast<uint64_t>(slot) << 32) | shotId;
        if (seen_.find(key) != seen_.end()) return false;
        if (seen_.size() > 2048) seen_.clear();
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

struct DecisionInput {
    bool isHost = true;
    uint8_t senderSlot = 0;
    uint32_t shotId = 0;
    std::string_view className;
    Vec3 origin{};
    Vec3 dir{};
    float clearanceCm = kDefaultMuzzleClearanceCm;
    bool checkDedup = false;
};

struct DecisionResult {
    ShotStatus status = ShotStatus::Accepted;
    Vec3 muzzleOrigin{};
    Vec3 normDir{};
    bool Accepted() const { return status == ShotStatus::Accepted; }
};

inline DecisionResult DecideShot(const DecisionInput& in, ShotDedupWindow* dedup = nullptr) {
    DecisionResult res{};
    if (!in.isHost) {
        res.status = ShotStatus::RefusedRole;
        return res;
    }
    if (in.shotId == 0 || !IsAllowedShotClassAscii(in.className)) {
        res.status = ShotStatus::RefusedClass;
        return res;
    }
    if (!ApplyMuzzleOffset(in.origin, in.dir, in.clearanceCm, res.muzzleOrigin, res.normDir)) {
        res.status = ShotStatus::RefusedBounds;
        return res;
    }
    if (in.checkDedup && dedup && in.senderSlot != 0 && !dedup->Accept(in.senderSlot, in.shotId)) {
        res.status = ShotStatus::RefusedDedup;
        return res;
    }
    res.status = ShotStatus::Accepted;
    return res;
}

}  // namespace coop::shot_policy
