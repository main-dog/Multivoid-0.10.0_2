// coop/props/snapshot_census_wire.h -- compact wire encoder/decoder for snapshot_census (RAW-023).
//
// Legacy format encoded every class name in UTF-16LE + 4-byte count, hitting the 224-byte
// SnapshotComplete tail cap at ~5 classes. Compact format sets bit 15 (0x8000) on the uint16
// class count header, strips the common "prop_" prefix (marked by bit 7 of length byte), stores
// class names as UTF-8/ASCII bytes, and packs counts < 65535 as uint16 (0xFFFF escapes to uint32).
// DecodeTail transparently reads both compact (0x8000) and legacy UTF-16 tails.

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace coop::snapshot_census {

inline constexpr uint16_t kCompactCountFlag = 0x8000u;
inline constexpr uint8_t  kStripPropPrefix  = 0x80u;
inline constexpr uint8_t  kNameLenMask      = 0x7Fu;
inline constexpr uint16_t kWideCountEscape  = 0xFFFFu;

inline bool EncodeUtf8Ascii(const std::wstring& w, std::string& out) {
    out.clear();
    out.reserve(w.size());
    for (wchar_t ch : w) {
        if (static_cast<unsigned int>(ch) > 0x7Fu) return false;
        out.push_back(static_cast<char>(ch));
    }
    return true;
}

inline void EncodeCompactTail(const std::vector<std::pair<std::wstring, uint32_t>>& ranked,
                              int budgetBytes,
                              std::vector<uint8_t>& outTail,
                              int& outEmitted,
                              int& outOmitted,
                              uint32_t& outOmittedTopCount,
                              std::wstring& outOmittedTopCls) {
    outTail.clear();
    outTail.resize(2);  // reserve uint16 header
    outEmitted = 0;
    outOmitted = 0;
    outOmittedTopCount = 0;
    outOmittedTopCls.clear();

    std::string ascii;
    for (const auto& [cls, cnt] : ranked) {
        if (!EncodeUtf8Ascii(cls, ascii)) {
            ++outOmitted;
            if (cnt > outOmittedTopCount) { outOmittedTopCount = cnt; outOmittedTopCls = cls; }
            continue;
        }
        uint8_t flags = 0;
        const char* namePtr = ascii.data();
        size_t nameLen = ascii.size();
        if (nameLen >= 5 && std::memcmp(namePtr, "prop_", 5) == 0) {
            flags = kStripPropPrefix;
            namePtr += 5;
            nameLen -= 5;
        }
        if (nameLen > kNameLenMask) {
            ++outOmitted;
            if (cnt > outOmittedTopCount) { outOmittedTopCount = cnt; outOmittedTopCls = cls; }
            continue;
        }
        const int countBytes = (cnt >= kWideCountEscape) ? 6 : 2;
        const int entryBytes = 1 + static_cast<int>(nameLen) + countBytes;
        if (static_cast<int>(outTail.size()) + entryBytes > budgetBytes ||
            outEmitted >= 0x7FFFu) {
            ++outOmitted;
            if (cnt > outOmittedTopCount) { outOmittedTopCount = cnt; outOmittedTopCls = cls; }
            continue;
        }
        size_t off = outTail.size();
        outTail.resize(off + static_cast<size_t>(entryBytes));
        outTail[off++] = static_cast<uint8_t>(flags | static_cast<uint8_t>(nameLen));
        if (nameLen > 0) {
            std::memcpy(&outTail[off], namePtr, nameLen);
            off += nameLen;
        }
        if (cnt >= kWideCountEscape) {
            const uint16_t esc = kWideCountEscape;
            std::memcpy(&outTail[off], &esc, 2);
            off += 2;
            std::memcpy(&outTail[off], &cnt, 4);
        } else {
            const uint16_t c16 = static_cast<uint16_t>(cnt);
            std::memcpy(&outTail[off], &c16, 2);
        }
        ++outEmitted;
    }

    const uint16_t header = static_cast<uint16_t>(kCompactCountFlag | static_cast<uint16_t>(outEmitted));
    std::memcpy(&outTail[0], &header, 2);
}

inline bool DecodeTail(const uint8_t* tail, size_t len,
                       std::unordered_map<std::wstring, uint32_t>& outMap,
                       const char** outTruncReason = nullptr) {
    outMap.clear();
    if (outTruncReason) *outTruncReason = nullptr;
    if (!tail || len < 2) return false;
    size_t off = 0;
    uint16_t rawCount = 0;
    std::memcpy(&rawCount, tail + off, 2);
    off += 2;

    const bool compact = (rawCount & kCompactCountFlag) != 0;
    const uint16_t cc = static_cast<uint16_t>(rawCount & ~kCompactCountFlag);

    if (compact) {
        for (uint16_t i = 0; i < cc; ++i) {
            if (off + 1 > len) {
                if (outTruncReason) *outTruncReason = "name len";
                return false;
            }
            const uint8_t lb = tail[off++];
            const bool addPrefix = (lb & kStripPropPrefix) != 0;
            const size_t nameLen = lb & kNameLenMask;
            if (off + nameLen + 2 > len) {
                if (outTruncReason) *outTruncReason = "entry body";
                return false;
            }
            std::wstring cls;
            if (addPrefix) cls = L"prop_";
            cls.reserve(cls.size() + nameLen);
            for (size_t k = 0; k < nameLen; ++k)
                cls.push_back(static_cast<wchar_t>(tail[off + k]));
            off += nameLen;
            uint16_t c16 = 0;
            std::memcpy(&c16, tail + off, 2);
            off += 2;
            uint32_t cnt = c16;
            if (c16 == kWideCountEscape) {
                if (off + 4 > len) {
                    if (outTruncReason) *outTruncReason = "wide count";
                    return false;
                }
                std::memcpy(&cnt, tail + off, 4);
                off += 4;
            }
            outMap[cls] = cnt;
        }
        return true;
    }

    // Legacy UTF-16LE format fallback.
    for (uint16_t i = 0; i < rawCount; ++i) {
        if (off + 2 > len) {
            if (outTruncReason) *outTruncReason = "name len";
            return false;
        }
        uint16_t nameLen = 0;
        std::memcpy(&nameLen, tail + off, 2);
        off += 2;
        if (off + static_cast<size_t>(nameLen) * 2 + 4 > len) {
            if (outTruncReason) *outTruncReason = "entry body";
            return false;
        }
        std::wstring cls;
        cls.resize(nameLen);
        if (nameLen > 0) std::memcpy(&cls[0], tail + off, static_cast<size_t>(nameLen) * 2);
        off += static_cast<size_t>(nameLen) * 2;
        uint32_t cnt = 0;
        std::memcpy(&cnt, tail + off, 4);
        off += 4;
        outMap[cls] = cnt;
    }
    return true;
}

}  // namespace coop::snapshot_census
