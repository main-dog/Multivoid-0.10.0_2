// ue_wrap/core/log_timestamp.h -- pure ISO-8601 local timestamp + UTC offset formatter (RAW-663).
//
// Formats `YYYY-MM-DD HH:MM:SS+HH:MM` (or `-HH:MM`) using localtime_s / gmtime_s calendar diff
// so DST transitions and half-hour timezones are always exact without relying on process-wide locale.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>

namespace ue_wrap::log {

inline int64_t DaysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

inline int64_t ComputeUtcOffsetMinutes(const std::tm& localTm, const std::tm& utcTm) {
    const int64_t localDays = DaysFromCivil(localTm.tm_year + 1900,
                                            static_cast<unsigned>(localTm.tm_mon + 1),
                                            static_cast<unsigned>(localTm.tm_mday));
    const int64_t utcDays = DaysFromCivil(utcTm.tm_year + 1900,
                                          static_cast<unsigned>(utcTm.tm_mon + 1),
                                          static_cast<unsigned>(utcTm.tm_mday));
    const int64_t localMins = localDays * 1440 + localTm.tm_hour * 60 + localTm.tm_min;
    const int64_t utcMins   = utcDays   * 1440 + utcTm.tm_hour   * 60 + utcTm.tm_min;
    return localMins - utcMins;
}

inline void FormatIsoLocalWithOffset(const std::tm& localTm, int64_t offsetMinutes,
                                     char* out, size_t cap) {
    if (!out || cap == 0) return;
    const char sign = offsetMinutes < 0 ? '-' : '+';
    const int64_t absMin = offsetMinutes < 0 ? -offsetMinutes : offsetMinutes;
    const int offH = static_cast<int>(absMin / 60);
    const int offM = static_cast<int>(absMin % 60);
    std::snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d%c%02d:%02d",
                  localTm.tm_year + 1900,
                  localTm.tm_mon + 1,
                  localTm.tm_mday,
                  localTm.tm_hour,
                  localTm.tm_min,
                  localTm.tm_sec,
                  sign, offH, offM);
}

inline void FormatIsoLocalTimestamp(std::time_t now, char* out, size_t cap) {
    if (!out || cap == 0) return;
    std::tm localTm{};
    std::tm utcTm{};
#ifdef _WIN32
    if (localtime_s(&localTm, &now) != 0 || gmtime_s(&utcTm, &now) != 0) {
        out[0] = '\0';
        return;
    }
#else
    if (!localtime_r(&now, &localTm) || !gmtime_r(&now, &utcTm)) {
        out[0] = '\0';
        return;
    }
#endif
    FormatIsoLocalWithOffset(localTm, ComputeUtcOffsetMinutes(localTm, utcTm), out, cap);
}

}  // namespace ue_wrap::log
