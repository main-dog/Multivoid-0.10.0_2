// coop/world/content_policy.h -- pure host-authoritative policy for B17.3 object content.
//
// Covers whiteboards, drawable papers (8192-char limit, RAW-079), printed photos, custom
// posters/rugs/flags/frames (RAW-471, RAW-551, RAW-632), and 3D printer classes including
// 3dPrinter_desktop_C (RAW-193). Enforces path traversal protection and custom-content consent modes.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::content_policy {

inline constexpr size_t kMaxPaperTextChars = 8192;  // RAW-079
inline constexpr size_t kMaxLedgerEntries = 256;

enum class ContentPolicyMode : uint8_t {
    DenyCustom    = 0,
    AllowHostOnly = 1,
    AllowAll      = 2,
};

enum class ContentKind : uint8_t {
    Whiteboard    = 1,
    DrawablePaper = 2,
    PrintedPhoto  = 3,
    CustomPoster  = 4,
    CustomRug     = 5,
    CustomFlag    = 6,
    CustomFrame   = 7,
    Print3DModel  = 8,
};

enum class ContentStatus : uint8_t {
    Accepted       = 0,
    RefusedRole    = 1,
    RefusedPolicy  = 2,
    RefusedPath    = 3,
    RefusedKind    = 4,
    RefusedDedup   = 5,
};

inline bool IsValidKind(uint8_t k) {
    return k >= static_cast<uint8_t>(ContentKind::Whiteboard) &&
           k <= static_cast<uint8_t>(ContentKind::Print3DModel);
}

inline bool IsCustomAssetKind(ContentKind k) {
    return k == ContentKind::CustomPoster || k == ContentKind::CustomRug ||
           k == ContentKind::CustomFlag || k == ContentKind::CustomFrame ||
           k == ContentKind::Print3DModel;
}

inline bool IsPrinterClass(std::wstring_view cls) {
    return cls == L"3dPrinterAnim_C" || cls == L"3dPrinter_desktop_C";  // RAW-193
}

inline bool HasAllowedExtension(std::string_view p) {
    const size_t dot = p.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= p.size()) return false;
    std::string ext;
    ext.reserve(p.size() - dot);
    for (size_t i = dot; i < p.size(); ++i) {
        char ch = p[i];
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        ext.push_back(ch);
    }
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
           ext == ".obj" || ext == ".mtl" || ext == ".txt";
}

inline bool IsSafeAssetPath(std::string_view path) {
    if (path.empty() || path.size() > 64) return false;
    if (path[0] == '/' || path[0] == '\\') return false;
    if (path.find("..") != std::string_view::npos) return false;
    for (unsigned char c : path) {
        if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return false;
    }
    return HasAllowedExtension(path);
}

class ContentDedupWindow {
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

struct ContentEntry {
    uint32_t targetEid = 0;
    uint32_t lastReqId = 0;
    uint8_t  actorSlot = 0;
    ContentKind kind = ContentKind::Whiteboard;
    uint8_t  flags = 0;
    uint64_t contentHash = 0;
    std::string path;
};

class ContentLedger {
public:
    void Record(const ContentEntry& e) {
        if (e.targetEid == 0) return;
        if (entries_.find(e.targetEid) == entries_.end() && entries_.size() >= kMaxLedgerEntries) {
            entries_.erase(entries_.begin());
        }
        entries_[e.targetEid] = e;
    }

    bool Lookup(uint32_t targetEid, ContentEntry& out) const {
        auto it = entries_.find(targetEid);
        if (it == entries_.end()) return false;
        out = it->second;
        return true;
    }

    void Clear() { entries_.clear(); }
    size_t Size() const { return entries_.size(); }

    std::vector<ContentEntry> Snapshot() const {
        std::vector<ContentEntry> out;
        out.reserve(entries_.size());
        for (const auto& kv : entries_) out.push_back(kv.second);
        return out;
    }

private:
    std::unordered_map<uint32_t, ContentEntry> entries_;
};

struct DecisionInput {
    bool isHost = true;
    uint8_t senderSlot = 0;
    uint32_t reqId = 0;
    uint32_t targetEid = 0;
    uint8_t kind = 0;
    ContentPolicyMode mode = ContentPolicyMode::AllowHostOnly;
    std::string_view path;
    bool checkDedup = false;
};

inline ContentStatus DecideContent(const DecisionInput& in, ContentDedupWindow* dedup = nullptr) {
    if (!in.isHost) return ContentStatus::RefusedRole;
    if (!IsValidKind(in.kind) || in.targetEid == 0) return ContentStatus::RefusedKind;
    const auto kind = static_cast<ContentKind>(in.kind);
    if (IsCustomAssetKind(kind)) {
        if (in.mode == ContentPolicyMode::DenyCustom) return ContentStatus::RefusedPolicy;
        if (in.mode == ContentPolicyMode::AllowHostOnly && in.senderSlot != 0) return ContentStatus::RefusedPolicy;
    }
    if (!in.path.empty() && !IsSafeAssetPath(in.path)) return ContentStatus::RefusedPath;
    if (IsCustomAssetKind(kind) && in.path.empty()) return ContentStatus::RefusedPath;
    if (in.checkDedup && dedup && in.senderSlot != 0 && !dedup->Accept(in.senderSlot, in.reqId)) {
        return ContentStatus::RefusedDedup;
    }
    return ContentStatus::Accepted;
}

}  // namespace coop::content_policy
