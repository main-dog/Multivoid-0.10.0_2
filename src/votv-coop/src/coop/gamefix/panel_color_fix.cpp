// coop/gamefix/panel_color_fix.cpp -- see coop/gamefix/panel_color_fix.h.

#include "coop/gamefix/panel_color_fix.h"
#include "coop/gamefix/panel_color_policy.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/facts/function_row.h"
#include "ue_wrap/world/world_singleton.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

namespace coop::gamefix::panel_color_fix {
namespace {

namespace R  = ue_wrap::reflection;
namespace sg = ue_wrap::script_gate;

UE_FACT_FN(kRowSetSettings, "panel_color_fix", L"lib_C", L"setSettings", Declared);
constexpr int kTag = 0x47585043;  // 'GXPC'

constexpr const wchar_t* kSaveSettingsClass = L"save_settings_C";
constexpr const wchar_t* kColorNames[5] = {
    L"color_panelBase",
    L"color_panelLow",
    L"color_panelMid",
    L"color_panelHigh",
    L"color_panelConsole",
};

constexpr ue_wrap::FLinearColor kFallbackColors[5] = {
    {0.0f, 0.75f, 1.0f, 1.0f},   // Base
    {0.1f, 0.85f, 0.25f, 1.0f},  // Low
    {1.0f, 0.75f, 0.0f, 1.0f},   // Mid
    {1.0f, 0.15f, 0.1f, 1.0f},   // High
    {0.0f, 0.9f, 0.35f, 1.0f},   // Console
};

bool    g_watched = false;
void*   g_settingsCls = nullptr;
int32_t g_colorOff[5] = {-1, -1, -1, -1, -1};
bool    g_offsetsTried = false;
bool    g_offsetsOk = false;

R::InstanceOffset g_gmActiveSettings{L"activeSettingsFile"};

uint64_t g_nextTickMs = 0;
uint32_t g_lastOffsetWorldGen = 0;
bool     g_inDispatch = false;

bool EnsureColorOffsets(uint32_t worldGen) {
    if (g_offsetsOk) return true;
    void* cls = R::FindClass(kSaveSettingsClass);
    if (!cls) return false;
    if (g_offsetsTried && g_settingsCls == cls && g_lastOffsetWorldGen == worldGen) return false;
    g_settingsCls = cls;
    g_lastOffsetWorldGen = worldGen;
    g_offsetsTried = true;
    bool all = true;
    for (int i = 0; i < 5; ++i) {
        g_colorOff[i] = R::FindPropertyOffset(cls, kColorNames[i]);
        if (g_colorOff[i] < 0) {
            UE_LOGW("gamefix[panel_color]: '%ls' not found on save_settings_C -- will retry on world change",
                    kColorNames[i]);
            all = false;
        }
    }
    g_offsetsOk = all;
    return g_offsetsOk;
}

ue_wrap::FLinearColor ReadColor(void* obj, int i) {
    ue_wrap::FLinearColor c{};
    std::memcpy(&c, static_cast<const uint8_t*>(obj) + g_colorOff[i], sizeof(c));
    return c;
}

void WriteColor(void* obj, int i, const ue_wrap::FLinearColor& c) {
    std::memcpy(static_cast<uint8_t*>(obj) + g_colorOff[i], &c, sizeof(c));
}

bool RepairIfCorrupted(void* settingsObj, uint32_t worldGen) {
    if (!settingsObj || !R::IsLive(settingsObj)) return false;
    if (!EnsureColorOffsets(worldGen)) return false;

    ue_wrap::FLinearColor cur[5]{};
    for (int i = 0; i < 5; ++i) cur[i] = ReadColor(settingsObj, i);

    bool anyZero = false;
    for (int i = 0; i < 5; ++i) if (IsZeroPanelColor(cur[i])) { anyZero = true; break; }
    if (!anyZero) return false;

    ue_wrap::FLinearColor cdoVals[5]{};
    bool haveCdo = false;
    void* cdo = R::FindClassDefaultObject(kSaveSettingsClass);
    if (cdo && R::IsLive(cdo)) {
        for (int i = 0; i < 5; ++i) cdoVals[i] = ReadColor(cdo, i);
        haveCdo = true;
    }

    const uint8_t mask = RepairPanelColors(cur, cdoVals, haveCdo, kFallbackColors);
    if (mask == 0) return false;

    for (int i = 0; i < 5; ++i) {
        if ((mask & (1u << i)) != 0) WriteColor(settingsObj, i, cur[i]);
    }

    bool saved = false;
    if (void* saveFn = R::FindDispatchFunctionCached(R::ClassOf(settingsObj), L"saveSettings")) {
        ue_wrap::ParamFrame f(saveFn);
        if (f.valid()) {
            f.Set<bool>(L"mainSave", true);
            saved = ue_wrap::Call(settingsObj, f);
        }
    }
    if (!saved) {
        UE_LOGW("gamefix[panel_color]: restored colors in memory, but saveSettings(true) did not run");
    }
    UE_LOGI("gamefix[panel_color]: repaired color_panel* mask=0x%02X in save_settings_C (cdo=%d saved=%d)",
            static_cast<unsigned>(mask), haveCdo ? 1 : 0, saved ? 1 : 0);
    return true;
}

void* ActiveSettingsOf(void* gm) {
    if (!gm || !R::IsLive(gm)) return nullptr;
    const int32_t off = g_gmActiveSettings.Of(gm);
    if (off < 0) return nullptr;
    void* settingsObj = *reinterpret_cast<void* const*>(
        static_cast<const uint8_t*>(gm) + off);
    return (settingsObj && R::IsLive(settingsObj)) ? settingsObj : nullptr;
}

bool DispatchSetSettings(void* gm) {
    if (g_inDispatch) return false;
    void* libCdo = R::FindClassDefaultObject(L"lib_C");
    void* libCls = libCdo ? R::ClassOf(libCdo) : nullptr;
    void* fn = libCls ? R::FindFunction(libCls, L"setSettings") : nullptr;
    if (!libCdo || !fn) {
        UE_LOGW("gamefix[panel_color]: lib_C::setSettings unresolved -- live consoles will repaint on next settings apply");
        return false;
    }
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    f.Set<void*>(L"__WorldContext", gm);
    g_inDispatch = true;
    const bool ok = ue_wrap::Call(libCdo, f);
    g_inDispatch = false;
    return ok;
}

sg::Verdict OnSetSettingsPre(const sg::Call&) {
    if (g_inDispatch) return sg::Verdict::Run;
    if (void* gm = ue_wrap::world_singleton::Gamemode()) {
        RepairIfCorrupted(ActiveSettingsOf(gm), ue_wrap::world_identity::Generation());
    }
    return sg::Verdict::Run;
}

}  // namespace

void Install() {
    if (!g_watched) {
        g_watched = sg::WatchName(kRowSetSettings, kTag, &OnSetSettingsPre, nullptr);
    }
}

void Tick() {
    Install();
    const uint64_t now = ::GetTickCount64();
    if (now < g_nextTickMs) return;
    g_nextTickMs = now + 500;

    void* gm = ue_wrap::world_singleton::Gamemode();
    void* settingsObj = ActiveSettingsOf(gm);
    if (!settingsObj) return;

    const uint32_t worldGen = ue_wrap::world_identity::Generation();
    if (RepairIfCorrupted(settingsObj, worldGen)) {
        const bool repainted = DispatchSetSettings(gm);
        UE_LOGI("gamefix[panel_color]: live repaint dispatched=%d", repainted ? 1 : 0);
    }
}

}  // namespace coop::gamefix::panel_color_fix
