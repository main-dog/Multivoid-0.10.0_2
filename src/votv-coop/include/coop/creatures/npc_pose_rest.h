// coop/creatures/npc_pose_rest.h -- suppress redundant pose snapshots for stationary NPCs (RAW-113).
//
// Pure header so unit tests can exercise the exact send/settle/suppress/keepalive/wake rules.
// Moving NPCs always get immediate SendMoved with zero added latency and reset settleLeft=2.

#pragma once

#include "coop/net/protocol.h"

#include <cmath>
#include <cstdint>
#include <unordered_map>

namespace coop::npc_sync {

struct NpcPoseRestTracker {
    enum class Verdict : uint8_t { SendMoved, SendSettle, SendKeepalive, Suppress };

    static constexpr float    kPosEpsCm      = 0.5f;
    static constexpr float    kAngleEpsDeg   = 0.5f;
    static constexpr float    kSpeedEps      = 1.0f;
    static constexpr uint8_t  kSettlePackets = 2;
    static constexpr uint64_t kKeepaliveMs   = 2000;

    struct Entry {
        coop::net::EntityPoseSnapshot last{};
        uint64_t lastSentMs = 0;
        uint8_t  settleLeft = 0;
    };

    static bool AngleDiffers(float a, float b) {
        float d = std::fmod(a - b, 360.0f);
        if (d > 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return std::fabs(d) > kAngleEpsDeg;
    }

    static bool PoseChanged(const coop::net::EntityPoseSnapshot& a,
                            const coop::net::EntityPoseSnapshot& b) {
        if (std::fabs(a.x - b.x) > kPosEpsCm ||
            std::fabs(a.y - b.y) > kPosEpsCm ||
            std::fabs(a.z - b.z) > kPosEpsCm)
            return true;
        if (AngleDiffers(a.yaw, b.yaw)) return true;
        if (std::fabs(a.speed - b.speed) > kSpeedEps) return true;
        if (a.stateBits != b.stateBits || a.kerfState != b.kerfState ||
            a.kerfFace != b.kerfFace || a._pad != b._pad)
            return true;
        if ((a.stateBits & coop::net::kEntityPoseBitHasBodyYaw) != 0 &&
            AngleDiffers(a.bodyYaw, b.bodyYaw))
            return true;
        if ((a.stateBits & coop::net::kEntityPoseBitHasLookAt) != 0) {
            if (std::fabs(a.lookAtX - b.lookAtX) > kPosEpsCm ||
                std::fabs(a.lookAtY - b.lookAtY) > kPosEpsCm ||
                std::fabs(a.lookAtZ - b.lookAtZ) > kPosEpsCm)
                return true;
        }
        return false;
    }

    Verdict Evaluate(const coop::net::EntityPoseSnapshot& snap, uint64_t nowMs) {
        auto it = entries_.find(snap.elementId);
        if (it == entries_.end()) {
            entries_.emplace(snap.elementId, Entry{snap, nowMs, kSettlePackets});
            return Verdict::SendMoved;
        }
        Entry& e = it->second;
        if (PoseChanged(snap, e.last)) {
            e.last = snap;
            e.lastSentMs = nowMs;
            e.settleLeft = kSettlePackets;
            return Verdict::SendMoved;
        }
        if (e.settleLeft > 0) {
            --e.settleLeft;
            e.lastSentMs = nowMs;
            return Verdict::SendSettle;
        }
        if (nowMs >= e.lastSentMs && (nowMs - e.lastSentMs) >= kKeepaliveMs) {
            e.lastSentMs = nowMs;
            return Verdict::SendKeepalive;
        }
        return Verdict::Suppress;
    }

    void Erase(uint32_t eid) { entries_.erase(eid); }
    void Clear() { entries_.clear(); }
    size_t Size() const { return entries_.size(); }

private:
    std::unordered_map<uint32_t, Entry> entries_;
};

}  // namespace coop::npc_sync
