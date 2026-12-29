// coop/items/link_policy.h -- pure host-authoritative policy for B17.2 linked objects & hooks.
//
// Covers hook take-back (RAW-479/616), garden hoses (RAW-424), wires/circuits (RAW-122/167),
// welds/struts/glue points (RAW-168/169), and constraint-joined prop cluster traversal (RAW-557).

#pragma once

#include <cmath>
#include <cstdint>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace coop::link_policy {

inline constexpr float kMaxCoordCm = 500000.0f;
inline constexpr float kMaxReachCm = 600.0f;
inline constexpr float kMaxLinkDistCm = 10000.0f;
inline constexpr size_t kMaxLinksPerSlot = 32;
inline constexpr size_t kMaxLedgerEntries = 256;

enum class LinkOp : uint8_t {
    HookTake       = 1,
    HosePlace      = 2,
    HoseRemove     = 3,
    WireConnect    = 4,
    WireDisconnect = 5,
    WeldAttach     = 6,
    StrutAttach    = 7,
    GluePoint      = 8,
    LinkBreak      = 9,
};

enum class LinkStatus : uint8_t {
    Accepted      = 0,
    RefusedRole   = 1,
    RefusedOp     = 2,
    RefusedBounds = 3,
    RefusedReach  = 4,
    RefusedCap    = 5,
    RefusedDedup  = 6,
};

inline bool IsValidOp(uint8_t op) {
    return op >= static_cast<uint8_t>(LinkOp::HookTake) &&
           op <= static_cast<uint8_t>(LinkOp::LinkBreak);
}

class LinkDedupWindow {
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

struct LinkEntry {
    uint32_t linkId = 0;
    uint32_t lastReqId = 0;
    uint8_t  ownerSlot = 0;
    LinkOp   op = LinkOp::WeldAttach;
    uint32_t eidA = 0;
    uint32_t eidB = 0;
    float    x = 0, y = 0, z = 0;
    float    maxDist = 0;
    uint8_t  flags = 0;
    std::string key;
};

class LinkLedger {
public:
    size_t CountBySlot(uint8_t slot) const {
        size_t n = 0;
        for (const auto& kv : entries_) {
            if (kv.second.ownerSlot == slot) ++n;
        }
        return n;
    }

    void Record(const LinkEntry& e) {
        if (e.linkId == 0) return;
        if (entries_.find(e.linkId) == entries_.end() && entries_.size() >= kMaxLedgerEntries) {
            entries_.erase(entries_.begin());
        }
        entries_[e.linkId] = e;
    }

    bool Remove(uint32_t linkId) { return entries_.erase(linkId) > 0; }
    bool Lookup(uint32_t linkId, LinkEntry& out) const {
        auto it = entries_.find(linkId);
        if (it == entries_.end()) return false;
        out = it->second;
        return true;
    }
    void Clear() { entries_.clear(); }
    size_t Size() const { return entries_.size(); }

    std::vector<LinkEntry> Snapshot() const {
        std::vector<LinkEntry> out;
        out.reserve(entries_.size());
        for (const auto& kv : entries_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, LinkEntry> entries_;
};

struct DecisionInput {
    bool isHost = true;
    uint8_t senderSlot = 0;
    uint32_t reqId = 0;
    uint32_t linkId = 0;
    uint8_t op = 0;
    uint32_t eidA = 0;
    uint32_t eidB = 0;
    float x = 0, y = 0, z = 0;
    float maxDist = 0;
    float distCm = 0;
    bool checkDedup = false;
};

inline LinkStatus DecideLink(const DecisionInput& in, const LinkLedger& ledger, LinkDedupWindow* dedup = nullptr) {
    if (!in.isHost) return LinkStatus::RefusedRole;
    if (!IsValidOp(in.op)) return LinkStatus::RefusedOp;
    if (in.linkId == 0) return LinkStatus::RefusedBounds;
    if (!std::isfinite(in.x) || !std::isfinite(in.y) || !std::isfinite(in.z) ||
        !std::isfinite(in.maxDist) || !std::isfinite(in.distCm)) {
        return LinkStatus::RefusedBounds;
    }
    if (std::fabs(in.x) > kMaxCoordCm || std::fabs(in.y) > kMaxCoordCm || std::fabs(in.z) > kMaxCoordCm) {
        return LinkStatus::RefusedBounds;
    }
    if (in.maxDist < 0.0f || in.maxDist > kMaxLinkDistCm) return LinkStatus::RefusedBounds;
    if (in.senderSlot != 0 && in.distCm > kMaxReachCm) return LinkStatus::RefusedReach;
    if (in.checkDedup && dedup && in.senderSlot != 0 && !dedup->Accept(in.senderSlot, in.reqId)) {
        return LinkStatus::RefusedDedup;
    }
    const auto op = static_cast<LinkOp>(in.op);
    if ((op == LinkOp::HosePlace || op == LinkOp::WireConnect || op == LinkOp::WeldAttach ||
         op == LinkOp::StrutAttach || op == LinkOp::GluePoint) &&
        in.senderSlot != 0 && ledger.CountBySlot(in.senderSlot) >= kMaxLinksPerSlot) {
        return LinkStatus::RefusedCap;
    }
    return LinkStatus::Accepted;
}

// RAW-557: BFS transitive cluster discovery across constraint edges without cycles.
struct ClusterEdge {
    uint32_t a = 0;
    uint32_t b = 0;
};

inline std::vector<uint32_t> ComputeJoinedCluster(uint32_t rootEid,
                                                  const std::vector<ClusterEdge>& edges,
                                                  size_t maxDepth = 4,
                                                  size_t maxNodes = 16) {
    std::vector<uint32_t> result;
    if (rootEid == 0 || maxNodes == 0) return result;
    std::unordered_set<uint32_t> visited;
    std::queue<std::pair<uint32_t, size_t>> q;
    visited.insert(rootEid);
    q.push({rootEid, 0});
    while (!q.empty() && result.size() < maxNodes) {
        const auto [node, depth] = q.front();
        q.pop();
        result.push_back(node);
        if (depth >= maxDepth) continue;
        for (const auto& e : edges) {
            uint32_t next = 0;
            if (e.a == node) next = e.b;
            else if (e.b == node) next = e.a;
            if (next != 0 && visited.insert(next).second && (result.size() + q.size()) < maxNodes) {
                q.push({next, depth + 1});
            }
        }
    }
    return result;
}

}  // namespace coop::link_policy
