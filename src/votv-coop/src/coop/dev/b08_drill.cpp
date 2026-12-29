// coop/dev/b08_drill.cpp -- live verification drill for Stage 2 Block B08 (B08.1-B08.5).
// Armed by VOTVCOOP_B08_DRILL=<b08_a|b08_b|b08_c>.
#include "coop/dev/b08_drill.h"

#include "coop/config/config.h"
#include "coop/interactables/miner_sync.h"
#include "coop/items/coingun_sync.h"
#include "coop/items/economy_intent.h"
#include "coop/net/net_clock.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/hand_item.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_echo_suppress.h"
#include "coop/props/prop_key_index.h"
#include "coop/props/prop_snapshot.h"
#include "coop/session/net_pump.h"
#include "coop/session/teleport_client.h"
#include "coop/world/balance_sync.h"
#include "coop/world/fuse_tower_kind.h"
#include "coop/world/fuse_tower_ops.h"
#include "coop/world/power_grid.h"
#include "coop/world/vending_sync.h"

#include "ue_wrap/actors/inventory.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/actors/save_record.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_family.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/devices/coord_tower.h"
#include "ue_wrap/devices/generator.h"
#include "ue_wrap/devices/miner.h"
#include "ue_wrap/devices/radio_tower.h"
#include "ue_wrap/engine/data_table.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_mainplayer.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/economy.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace coop::dev::b08_drill {
namespace {

namespace R   = ue_wrap::reflection;
namespace E   = ue_wrap::engine;
namespace OI  = ue_wrap::object_index;
namespace W   = ue_wrap::world_identity;
namespace P   = ue_wrap::prop;
namespace SR  = ue_wrap::save_record;
namespace FK  = coop::fuse_tower_kind;
namespace GEN = ue_wrap::generator;

void* Local() { return coop::players::Registry::Get().Local(); }

std::vector<void*> AllDerived(const wchar_t* clsName) {
    std::vector<void*> out;
    void* cls = OI::ClassByName(clsName);
    void* world = W::CurrentWorld();
    if (!cls || !world) return out;
    OI::ForEachInstanceIncludingDerived(cls, [](void* ctx, void* obj, int32_t) {
        if (obj && R::IsLive(obj) && !R::NameStartsWith(R::NameOf(obj), L"Default__") &&
            W::WorldOf(obj) == W::CurrentWorld()) {
            static_cast<std::vector<void*>*>(ctx)->push_back(obj);
        }
    }, &out);
    return out;
}

void CopyAscii(const std::wstring& w, char* dst, size_t cap) {
    std::memset(dst, 0, cap);
    size_t n = 0;
    for (wchar_t c : w) {
        if (n + 1 >= cap) break;
        if (c > 0 && c < 128) dst[n++] = static_cast<char>(c);
    }
}

void WriteHeldItemName(void* player, const wchar_t* itemName) {
    if (!player || !R::IsLive(player)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(player), L"holdingObjectName_main");
    if (off < 0) return;
    const R::FName fn = ue_wrap::fname_utils::StringToFName(itemName);
    std::memcpy(static_cast<uint8_t*>(player) + off, &fn, sizeof(fn));
}

void WriteIntField(void* obj, const wchar_t* field, int32_t val) {
    if (!obj || !R::IsLive(obj)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), field);
    if (off >= 0) *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(obj) + off) = val;
}

int32_t ReadIntField(void* obj, const wchar_t* field, int32_t fallback = -1) {
    if (!obj || !R::IsLive(obj)) return fallback;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), field);
    return off >= 0 ? *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(obj) + off) : fallback;
}

void WriteFloatField(void* obj, const wchar_t* field, float val) {
    if (!obj || !R::IsLive(obj)) return;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), field);
    if (off >= 0) *reinterpret_cast<float*>(static_cast<uint8_t*>(obj) + off) = val;
}

float ReadFloatField(void* obj, const wchar_t* field, float fallback = -1.0f) {
    if (!obj || !R::IsLive(obj)) return fallback;
    const int32_t off = R::FindPropertyOffset(R::ClassOf(obj), field);
    return off >= 0 ? *reinterpret_cast<const float*>(static_cast<const uint8_t*>(obj) + off) : fallback;
}

std::string NarrowAscii(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w)
        if (c > 0 && c < 128) out.push_back(static_cast<char>(c));
    return out;
}

bool TeleportNear(const ue_wrap::FVector& target, float dx = 120.0f, float dy = 0.0f, float dz = 90.0f) {
    return coop::teleport_client::ApplyLocally({target.X + dx, target.Y + dy, target.Z + dz, 0.f, 0.f, 0.f});
}

void* SpawnNamedProp(const wchar_t* name, const ue_wrap::FVector& at, bool localMirror = false) {
    void* propCls = OI::ClassByName(L"prop_C");
    if (!propCls) return nullptr;
    R::FName fname = ue_wrap::fname_utils::StringToFName(name);
    auto stamp = [](void* ctx, void* actor) {
        if (ctx && actor) P::WritePropName(actor, *static_cast<const R::FName*>(ctx));
    };
    if (localMirror) {
        coop::prop_echo_suppress::ScopedMirrorSpawn sc;
        void* a = E::BeginDeferredSpawn(propCls, at, ue_wrap::FRotator{});
        if (!a) return nullptr;
        P::WritePropName(a, fname);
        coop::prop_echo_suppress::MarkMirrorSpawn(a);
        if (!E::FinishDeferredSpawn(a, at, ue_wrap::FRotator{})) {
            coop::prop_echo_suppress::MarkIncomingDestroy(a);
            E::DestroyActor(a);
            return nullptr;
        }
        return a;
    }
    return E::SpawnActor(propCls, at, false, stamp, &fname);
}

void* SpawnClassAt(const wchar_t* clsName, const ue_wrap::FVector& at, bool localMirror = false) {
    void* cls = OI::ClassByName(clsName);
    if (!cls) return nullptr;
    if (localMirror) {
        coop::prop_echo_suppress::ScopedMirrorSpawn sc;
        void* a = E::BeginDeferredSpawn(cls, at, ue_wrap::FRotator{});
        if (!a) return nullptr;
        coop::prop_echo_suppress::MarkMirrorSpawn(a);
        if (!E::FinishDeferredSpawn(a, at, ue_wrap::FRotator{})) {
            coop::prop_echo_suppress::MarkIncomingDestroy(a);
            E::DestroyActor(a);
            return nullptr;
        }
        return a;
    }
    return E::SpawnActor(cls, at);
}

bool FindPaidAchievement(std::wstring& outName, int32_t& outAward) {
    outName.clear();
    outAward = 0;
    void* dt = R::FindObject(L"list_achievements", L"DataTable");
    if (!dt) return false;
    void* rs = ue_wrap::data_table::RowStruct(dt);
    const int32_t off = rs ? R::FindPropertyOffsetByPrefix(rs, L"award_") : -1;
    if (off < 0) return false;
    std::vector<ue_wrap::data_table::RowRef> rows;
    if (!ue_wrap::data_table::Rows(dt, rows, "b08_drill")) return false;
    for (const auto& r : rows) {
        if (!r.row) continue;
        int32_t aw = 0;
        std::memcpy(&aw, r.row + off, sizeof(aw));
        if (aw > 0) {
            outName = R::ToString(r.key);
            outAward = aw;
            return true;
        }
    }
    return false;
}

std::wstring KeyOf(void* actor) {
    std::wstring k = P::GetInteractableKeyString(actor);
    if (!k.empty() && k != L"None") return k;
    k = P::GetKeyString(actor);
    if (!k.empty() && k != L"None") return k;
    return R::ToString(R::NameOf(actor));
}

// Drill state
uint64_t g_startMs = 0;
int      g_step = 0;
uint64_t g_stepMs = 0;
bool     g_done = false;
uint32_t g_seq0 = 0;
int32_t  g_ptsBefore = 0, g_achAward = 0, g_vendBefore = 0, g_genBefore = 0;
int32_t  g_atmCost = 0;
std::wstring g_minerKey, g_atmKey, g_vendKey, g_achName, g_atmBillName;
ue_wrap::CachedObjRef g_minerRef, g_gpuA, g_gpuB, g_gpuC, g_coinRef, g_billRef;
ue_wrap::CachedObjRef g_fuseA, g_fuseB, g_upgA, g_upgB, g_farProp, g_savedHand;
int32_t g_towerId = -1;
uint8_t g_towerKind = 0;
int32_t g_genIdx = -1;
bool    g_haveAtm = false;

void StepA(coop::net::Session& s, bool host, uint64_t now) {
    // B08.1 (identical held items, mirror, hotbar, equip) + B08.2 (miner 2x GPU, full-slot refund, extinguish)
    if (g_step == 0) {
        if (host) {
            auto miners = AllDerived(L"prop_miner_C");
            void* miner = miners.empty() ? nullptr : miners[0];
            if (!miner) {
                ue_wrap::FVector loc{};
                if (coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(1); rp && rp->valid()) {
                    E::TryGetActorLocation(rp->GetActor(), loc);
                    loc.X += 120.0f;
                } else if (Local()) {
                    E::TryGetActorLocation(Local(), loc);
                    loc.X += 120.0f;
                }
                miner = SpawnClassAt(L"prop_miner_C", loc, false);
            }
            if (miner) {
                g_minerRef.Set(miner);
                g_minerKey = KeyOf(miner);
                WriteIntField(miner, L"upg_slots", 2);
                WriteIntField(miner, L"upg_gpu", 0);
                WriteIntField(miner, L"upg_fans", 6);
                WriteFloatField(miner, L"overheat", 0.0f);
                UE_LOGI("[B08-2] HOST miner ready key='%ls' slots=2 gpus=0 fans=6", g_minerKey.c_str());
            }
            g_seq0 = coop::hand_item::MainHoldSeq(1);
            UE_LOGI("[B08-1] HOST baseline holdseq=%u", g_seq0);
        } else {
            auto miners = AllDerived(L"prop_miner_C");
            if (miners.empty()) { g_stepMs = now; return; }
            g_minerRef.Set(miners[0]);
            g_minerKey = KeyOf(miners[0]);
            ue_wrap::FVector mloc{};
            if (E::TryGetActorLocation(miners[0], mloc)) {
                TeleportNear(mloc, 100.0f, 0.0f, 40.0f);
                UE_LOGI("[B08-2] CLIENT teleported near miner key='%ls'", g_minerKey.c_str());
            }
            void* lp = Local();
            if (lp) {
                const int32_t invOff = R::FindPropertyOffset(R::ClassOf(lp), L"inventoryComponent_player");
                void* inv = invOff >= 0 ? *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(lp) + invOff) : nullptr;
                int32_t slotBNum = -1;
                if (inv && R::IsLive(inv)) {
                    const int32_t sbOff = R::FindPropertyOffset(R::ClassOf(inv), L"slotArray_B");
                    if (sbOff >= 0) slotBNum = SR::ReadArr(inv, sbOff).num;
                }
                UE_LOGI("[B08-1] CLIENT inv_ready=%d slotArray_B_num=%d", inv ? 1 : 0, slotBNum);
            }
        }
        g_step = 1;
        g_stepMs = now;
        return;
    }

    if (now - g_stepMs < 2000) return;

    if (g_step == 1) {
        if (!host) {
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            loc.X += 40.0f;
            void* a = SpawnNamedProp(L"miner_gpu", loc, true);
            loc.X += 15.0f;
            void* b = SpawnNamedProp(L"miner_gpu", loc, true);
            loc.X += 15.0f;
            void* c = SpawnNamedProp(L"miner_gpu", loc, true);
            g_gpuA.Set(a); g_gpuB.Set(b); g_gpuC.Set(c);
            E::MainPlayerGrabState gs{};
            E::ReadMainPlayerGrabState(Local(), gs);
            g_savedHand.Set(gs.mainHand);

            // Install GPU A first
            WriteHeldItemName(Local(), L"miner_gpu");
            E::WriteMainPlayerMainHandActor(Local(), a);
            coop::hand_item::FlushLocalHandNow(s, a);
            coop::net::MinerActionIntentPayload p{};
            coop::net::WireKeyFromString(g_minerKey, p.key);
            p.op = coop::net::miner_op::kUpgradeGpu;
            const bool sent1 = s.SendReliable(coop::net::ReliableKind::MinerActionIntent, &p, sizeof(p));
            UE_LOGI("[B08-1] CLIENT gpuA=%p sent1=%d", a, sent1 ? 1 : 0);
        }
        g_step = 2;
        g_stepMs = now;
        return;
    }

    if (g_step == 2) {
        if (!host) {
            // Switch directly to identical GPU B (no stow in between) and install
            void* b = g_gpuB.Get();
            WriteHeldItemName(Local(), L"miner_gpu");
            E::WriteMainPlayerMainHandActor(Local(), b);
            coop::hand_item::FlushLocalHandNow(s, b);
            coop::net::MinerActionIntentPayload p{};
            coop::net::WireKeyFromString(g_minerKey, p.key);
            p.op = coop::net::miner_op::kUpgradeGpu;
            const bool sent2 = s.SendReliable(coop::net::ReliableKind::MinerActionIntent, &p, sizeof(p));
            UE_LOGI("[B08-1] CLIENT switched identical miner_gpu A->B(%p) sent2=%d", b, sent2 ? 1 : 0);
        }
        g_step = 3;
        g_stepMs = now;
        return;
    }

    if (g_step == 3) {
        if (host) {
            void* m = g_minerRef.Get();
            const int32_t gpus = m ? ReadIntField(m, L"upg_gpu", -1) : -1;
            const uint32_t seqNow = coop::hand_item::MainHoldSeq(1);
            void* mir = coop::hand_item::MirrorActorForSlot(1);
            UE_LOGI("[B08-1] HOST holdseq_after=%u delta=%u mirror=%p", seqNow, seqNow - g_seq0, mir);
            UE_LOGI("[B08-2] HOST miner_after_2gpu gpus=%d slots=%d", gpus, m ? ReadIntField(m, L"upg_slots", -1) : -1);
        } else {
            // Attempt 3rd GPU install into full slots (2/2) -> expect refusal + refund!
            void* c = g_gpuC.Get();
            if (c) {
                WriteHeldItemName(Local(), L"miner_gpu");
                E::WriteMainPlayerMainHandActor(Local(), c);
                coop::hand_item::FlushLocalHandNow(s, c);
                coop::net::MinerActionIntentPayload p{};
                coop::net::WireKeyFromString(g_minerKey, p.key);
                p.op = coop::net::miner_op::kUpgradeGpu;
                const bool sent3 = s.SendReliable(coop::net::ReliableKind::MinerActionIntent, &p, sizeof(p));
                UE_LOGI("[B08-2] CLIENT sent 3rd GPU (full slots) sent=%d", sent3 ? 1 : 0);
            }
            if (void* m = g_minerRef.Get()) {
                UE_LOGI("[B08-2] CLIENT miner_after_2gpu gpus=%d", ReadIntField(m, L"upg_gpu", -1));
            }
        }
        g_step = 4;
        g_stepMs = now;
        return;
    }

    if (g_step == 4) {
        if (host) {
            if (void* m = g_minerRef.Get()) {
                WriteFloatField(m, L"overheat", 80.0f);
                UE_LOGI("[B08-2] HOST overheat_set=80.0 gpus=%d", ReadIntField(m, L"upg_gpu", -1));
            }
        }
        g_step = 5;
        g_stepMs = now;
        return;
    }

    if (g_step == 5) {
        if (!host) {
            coop::net::MinerActionIntentPayload p{};
            coop::net::WireKeyFromString(g_minerKey, p.key);
            p.op = coop::net::miner_op::kExtinguish;
            const bool sent = s.SendReliable(coop::net::ReliableKind::MinerActionIntent, &p, sizeof(p));
            UE_LOGI("[B08-2] CLIENT sent extinguish key='%ls' sent=%d", g_minerKey.c_str(), sent ? 1 : 0);
            E::WriteMainPlayerMainHandActor(Local(), g_savedHand.Get());
        }
        g_step = 6;
        g_stepMs = now;
        return;
    }

    if (g_step == 6) {
        if (now - g_startMs < 20000) return;  // allow hotbar_icon_edge to settle on CLIENT_1
        void* m = g_minerRef.Get();
        const float heat = m ? ReadFloatField(m, L"overheat", -1.0f) : -1.0f;
        UE_LOGI("[B08-2] %s final gpus=%d heat=%.1f", host ? "HOST" : "CLIENT", m ? ReadIntField(m, L"upg_gpu", -1) : -1, heat);
        UE_LOGI("[B08] DONE arm=b08_a role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

void StepB(coop::net::Session& s, bool host, uint64_t now) {
    // B08.3 (coin-gun refusal, achievement paid once, ATM withdraw/deposit) + B08.4 (vending hand coin)
    if (g_step == 0) {
        auto atms = AllDerived(L"atm_C");
        auto vends = AllDerived(L"prop_vending_C");
        void* coffeeCls = OI::ClassByName(L"prop_coffeevending_C");
        int vendCount = 0;
        void* firstVend = nullptr;
        for (void* v : vends) {
            if (coffeeCls && R::ClassOf(v) == coffeeCls) continue;
            if (!firstVend) {
                firstVend = v;
                g_vendKey = KeyOf(v);
            }
            ++vendCount;
        }
        g_haveAtm = !atms.empty();
        if (g_haveAtm) {
            g_atmKey = KeyOf(atms[0]);
            g_atmBillName = L"pmoney_c_1";
            g_atmCost = 1;
        }
        if (host) {
            coop::economy_intent::ResetPaidAwardsForTest();
            ue_wrap::economy::WritePoints(1000);
            ue_wrap::economy::ReadPoints(&g_ptsBefore);
            FindPaidAchievement(g_achName, g_achAward);
            if (firstVend) g_vendBefore = ReadIntField(firstVend, L"balance", 0);
            ue_wrap::FVector far{5000.0f, 5000.0f, 300.0f};
            if (void* fp = SpawnNamedProp(L"miner_gpu", far, false)) {
                g_farProp.Set(fp);
                coop::prop_snapshot::ExpressIncrementalSpawn(fp);
            }
            UE_LOGI("[B08-3] HOST init pts=%d atm='%ls' ach='%ls' award=%d", g_ptsBefore, g_atmKey.c_str(), g_achName.c_str(), g_achAward);
            UE_LOGI("[B08-4] HOST machines=%d vend='%ls' balance=%d", vendCount, g_vendKey.c_str(), g_vendBefore);
        } else {
            FindPaidAchievement(g_achName, g_achAward);
            if (firstVend) {
                ue_wrap::FVector vloc{};
                if (E::TryGetActorLocation(firstVend, vloc)) {
                    TeleportNear(vloc, 120.0f, 0.0f, 40.0f);
                    UE_LOGI("[B08-4] CLIENT teleported near vend=(%.0f,%.0f,%.0f)", vloc.X, vloc.Y, vloc.Z);
                }
            }
            UE_LOGI("[B08-3] CLIENT init atm='%ls' ach='%ls'", g_atmKey.c_str(), g_achName.c_str());
            UE_LOGI("[B08-4] CLIENT machines=%d vend='%ls'", vendCount, g_vendKey.c_str());
        }
        g_step = 1;
        g_stepMs = now;
        return;
    }

    if (now - g_stepMs < 3500) return;

    if (g_step == 1) {
        if (!host) {
            // 1. Far CoinGunSell refusal test
            auto gpus = AllDerived(L"prop_C");
            std::wstring farKey;
            for (void* p : gpus) {
                if (P::GetPropNameString(p) == L"miner_gpu") {
                    ue_wrap::FVector pl{}, gl{};
                    E::TryGetActorLocation(Local(), pl);
                    E::TryGetActorLocation(p, gl);
                    const float dx = pl.X - gl.X, dy = pl.Y - gl.Y;
                    if (dx * dx + dy * dy > 1500.0f * 1500.0f) {
                        farKey = P::GetKeyString(p);
                        break;
                    }
                }
            }
            if (!farKey.empty()) {
                coop::net::CoinGunSellPayload cg{};
                coop::net::WireKeyFromString(farKey, cg.key);
                s.SendReliable(coop::net::ReliableKind::CoinGunSell, &cg, sizeof(cg));
                UE_LOGI("[B08-3] CLIENT sent far CoinGunSell key='%ls'", farKey.c_str());
            }

            // 2. Achievement award sent twice -> paid ONCE
            if (!g_achName.empty()) {
                coop::net::EconomyIntentPayload ap{};
                ap.op = coop::net::economy_op::kAwardPay;
                ap.seq = 1;
                CopyAscii(g_achName, ap.itemName, sizeof(ap.itemName));
                s.SendReliable(coop::net::ReliableKind::EconomyIntent, &ap, sizeof(ap));
                ap.seq = 2;
                s.SendReliable(coop::net::ReliableKind::EconomyIntent, &ap, sizeof(ap));
                UE_LOGI("[B08-3] CLIENT sent AwardPay x2 ach='%ls' award=%d", g_achName.c_str(), g_achAward);
            }

            // 3. Vending hand-view coin (+5 via pmoney_c_5)
            if (!g_vendKey.empty()) {
                ue_wrap::FVector loc{};
                E::TryGetActorLocation(Local(), loc);
                loc.X += 30.0f;
                if (void* coin = SpawnNamedProp(L"pmoney_c_5", loc, true)) {
                    g_coinRef.Set(coin);
                    WriteHeldItemName(Local(), L"pmoney_c_5");
                    E::WriteMainPlayerMainHandActor(Local(), coin);
                    coop::hand_item::FlushLocalHandNow(s, coin);
                    coop::net::EconomyIntentPayload vp{};
                    vp.op = coop::net::economy_op::kVendingHandCoin;
                    vp.seq = 3;
                    CopyAscii(g_vendKey, vp.targetKey, sizeof(vp.targetKey));
                    CopyAscii(L"pmoney_c_5", vp.itemName, sizeof(vp.itemName));
                    const bool sent = s.SendReliable(coop::net::ReliableKind::EconomyIntent, &vp, sizeof(vp));
                    UE_LOGI("[B08-4] CLIENT sent VendingHandCoin pmoney_c_5 sent=%d", sent ? 1 : 0);
                }
            }
        }
        g_step = 2;
        g_stepMs = now;
        return;
    }

            if (g_step == 2) {
        if (!host && g_haveAtm) {
            auto atms = AllDerived(L"atm_C");
            if (!atms.empty()) {
                ue_wrap::FVector aloc{};
                if (E::TryGetActorLocation(atms[0], aloc)) {
                    TeleportNear(aloc, 120.0f, 0.0f, 40.0f);
                    UE_LOGI("[B08-3] CLIENT teleported near atm='%ls' aloc=(%.0f,%.0f,%.0f)", g_atmKey.c_str(), aloc.X, aloc.Y, aloc.Z);
                }
            }
        }
        g_step = 3;
        g_stepMs = now;
        return;
    }

    if (g_step == 3) {
        if (!host && g_haveAtm) {
            coop::net::EconomyIntentPayload wp{};
            wp.op = coop::net::economy_op::kAtmWithdraw;
            wp.count = 1;
            wp.seq = 4;
            wp.billQty[0] = 1;  // 1x pmoney_c_1 (cost 1)
            CopyAscii(g_atmKey, wp.targetKey, sizeof(wp.targetKey));
            const bool sent = s.SendReliable(coop::net::ReliableKind::EconomyIntent, &wp, sizeof(wp));
            UE_LOGI("[B08-3] CLIENT sent AtmWithdraw atm='%ls' qty=1 sent=%d", g_atmKey.c_str(), sent ? 1 : 0);
        }
        g_step = 4;
        g_stepMs = now;
        return;
    }

    if (g_step == 4) {
        if (host) {
            int32_t pts = 0;
            ue_wrap::economy::ReadPoints(&pts);
            UE_LOGI("[B08-3] HOST after_withdraw pts=%d", pts);
        } else if (g_haveAtm) {
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            if (void* bill = SpawnNamedProp(g_atmBillName.c_str(), loc, true)) {
                g_billRef.Set(bill);
                WriteHeldItemName(Local(), g_atmBillName.c_str());
                E::WriteMainPlayerMainHandActor(Local(), bill);
                coop::hand_item::FlushLocalHandNow(s, bill);
                coop::net::EconomyIntentPayload dp{};
                dp.op = coop::net::economy_op::kAtmDeposit;
                dp.seq = 5;
                CopyAscii(g_atmKey, dp.targetKey, sizeof(dp.targetKey));
                CopyAscii(g_atmBillName, dp.itemName, sizeof(dp.itemName));
                const bool sent = s.SendReliable(coop::net::ReliableKind::EconomyIntent, &dp, sizeof(dp));
                UE_LOGI("[B08-3] CLIENT sent AtmDeposit bill='%ls' sent=%d", g_atmBillName.c_str(), sent ? 1 : 0);
            }
        }
        g_step = 5;
        g_stepMs = now;
        return;
    }

    if (g_step == 5) {
        if (host && now - g_stepMs < 6000) return;
        if (host) {
            int32_t pts = 0;
            ue_wrap::economy::ReadPoints(&pts);
            const std::string achNarrow = NarrowAscii(g_achName);
            const bool paid = !achNarrow.empty() && coop::economy_intent::IsAwardPaid(achNarrow.c_str());
            auto vends = AllDerived(L"prop_vending_C");
            const int32_t vbal = vends.empty() ? -1 : ReadIntField(vends[0], L"balance", -1);
            const bool farLive = g_farProp.Alive();
            UE_LOGI("[B08-3] HOST after_award pts=%d expected=%d paid=%d far_live=%d have_atm=%d",
                    pts, g_ptsBefore + g_achAward, paid ? 1 : 0, farLive ? 1 : 0, g_haveAtm ? 1 : 0);
            UE_LOGI("[B08-4] HOST after_coin vend_balance=%d expected=%d", vbal, g_vendBefore + 5);
        } else {
            int32_t pts = 0;
            ue_wrap::economy::ReadPoints(&pts);
            auto vends = AllDerived(L"prop_vending_C");
            const int32_t vbal = vends.empty() ? -1 : ReadIntField(vends[0], L"balance", -1);
            UE_LOGI("[B08-3] CLIENT after_award pts=%d", pts);
            UE_LOGI("[B08-4] CLIENT after_coin vend_balance=%d", vbal);
        }
        UE_LOGI("[B08] DONE arm=b08_b role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

void StepC(coop::net::Session& s, bool host, uint64_t now) {
    // B08.5 (fuse tower + generator upgrade via hand-held spend + refusal refund)
    if (g_step == 0) {
        FK::Tower towers[coop::net::kFuseTowers];
        const int32_t nT = FK::ReadAll(towers, coop::net::kFuseTowers);
        if (nT > 0) {
            g_towerId = towers[0].id;
            g_towerKind = static_cast<uint8_t>(towers[0].kind);
            if (host) {
                if (towers[0].kind == FK::Kind::Radio) {
                    ue_wrap::radio_tower::WriteFuse(towers[0].obj, 0, 0);
                    ue_wrap::radio_tower::UpdFuses(towers[0].obj);
                } else {
                    ue_wrap::coord_tower::WriteFuse(towers[0].obj, 0, 0);
                    ue_wrap::coord_tower::UpdFuses(towers[0].obj);
                }
            } else {
                ue_wrap::FVector tloc{};
                if (FK::PartLocation(towers[0].kind, towers[0].obj, coop::net::kFuseTowerOpPull, 0, tloc)) {
                    TeleportNear(tloc, 100.0f, 0.0f, 40.0f);
                    UE_LOGI("[B08-5] CLIENT teleported near tower=%d", g_towerId);
                }
            }
        }
        std::vector<void*> gens;
        GEN::ReadGenerators(gens);
        if (!gens.empty()) {
            g_genIdx = 0;
            if (host) {
                GEN::Row r{};
                GEN::ReadRow(gens[0], r);
                g_genBefore = r.upgradeLevel;
                GEN::WriteUpgradeLevel(gens[0], 4);
                GEN::CallUpdUpgrades(gens[0]);
            }
        }
        UE_LOGI("[B08-5] %s init tower=%d kind=%u genIdx=%d genBefore=%d", host ? "HOST" : "CLIENT", g_towerId, g_towerKind, g_genIdx, g_genBefore);
        g_step = 1;
        g_stepMs = now;
        return;
    }

    if (now - g_stepMs < 2000) return;

    if (g_step == 1) {
        if (!host && g_towerId >= 0) {
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            if (void* fuse = SpawnClassAt(L"prop_fuse_C", loc, true)) {
                g_fuseA.Set(fuse);
                WriteHeldItemName(Local(), L"fuse");
                E::WriteMainPlayerMainHandActor(Local(), fuse);
                coop::hand_item::FlushLocalHandNow(s, fuse);
                coop::net::FuseTowerPayload fp{};
                fp.op = coop::net::kFuseTowerOpInsert;
                fp.kind = g_towerKind;
                fp.tower = g_towerId;
                fp.index = 0;
                fp.seq = 1;
                const bool sent = s.SendReliable(coop::net::ReliableKind::FuseTowerState, &fp, sizeof(fp));
                UE_LOGI("[B08-5] CLIENT sent hand fuse insert #1 tower=%d sent=%d", g_towerId, sent ? 1 : 0);
            }
        }
        g_step = 2;
        g_stepMs = now;
        return;
    }

    if (g_step == 2) {
        if (!host && g_towerId >= 0) {
            // Second insert into same slot (already 1) -> expect refusal + refund!
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            if (void* fuse = SpawnClassAt(L"prop_fuse_C", loc, true)) {
                g_fuseB.Set(fuse);
                WriteHeldItemName(Local(), L"fuse");
                E::WriteMainPlayerMainHandActor(Local(), fuse);
                coop::hand_item::FlushLocalHandNow(s, fuse);
                coop::net::FuseTowerPayload fp{};
                fp.op = coop::net::kFuseTowerOpInsert;
                fp.kind = g_towerKind;
                fp.tower = g_towerId;
                fp.index = 0;
                fp.seq = 2;
                const bool sent = s.SendReliable(coop::net::ReliableKind::FuseTowerState, &fp, sizeof(fp));
                UE_LOGI("[B08-5] CLIENT sent hand fuse insert #2 (filled slot) tower=%d sent=%d", g_towerId, sent ? 1 : 0);
            }
        }
        g_step = 3;
        g_stepMs = now;
        return;
    }

    if (g_step == 3) {
        if (host) {
            FK::Tower towers[coop::net::kFuseTowers];
            const int32_t nT = FK::ReadAll(towers, coop::net::kFuseTowers);
            int32_t fuse0 = -1;
            if (nT > 0) {
                FK::View v{};
                if (FK::ReadView(towers[0].kind, towers[0].obj, v) && v.fuseCount > 0) fuse0 = v.fuses[0];
            }
            if (fuse0 != 1 && now - g_stepMs < 15000) return;
            UE_LOGI("[B08-5] HOST tower_after_inserts fuse0=%d", fuse0);
        } else if (g_genIdx >= 0) {
            std::vector<void*> gens;
            GEN::ReadGenerators(gens);
            if (!gens.empty()) {
                ue_wrap::FVector gloc{};
                if (E::TryGetActorLocation(gens[0], gloc)) {
                    TeleportNear(gloc, 120.0f, 0.0f, 40.0f);
                    UE_LOGI("[B08-5] CLIENT teleported near gen=%d", g_genIdx);
                }
            }
        }
        g_step = 4;
        g_stepMs = now;
        return;
    }

    if (g_step == 4) {
        if (!host && g_genIdx >= 0) {
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            if (void* upg = SpawnClassAt(L"prop_transformerUpgrade_C", loc, true)) {
                g_upgA.Set(upg);
                WriteHeldItemName(Local(), L"transformerUpgrade");
                E::WriteMainPlayerMainHandActor(Local(), upg);
                coop::hand_item::FlushLocalHandNow(s, upg);
                coop::power_grid::DevSendInstall(g_genIdx);
                UE_LOGI("[B08-5] CLIENT sent hand generator upgrade #1 (4->5) idx=%d", g_genIdx);
            }
        }
        g_step = 5;
        g_stepMs = now;
        return;
    }

    if (g_step == 5) {
        if (host && g_genIdx >= 0) {
            std::vector<void*> gens;
            GEN::ReadGenerators(gens);
            if (!gens.empty()) {
                GEN::Row r{};
                GEN::ReadRow(gens[0], r);
                if (r.upgradeLevel < 5 && now - g_stepMs < 15000) return;
                UE_LOGI("[B08-5] HOST gen_after_hand lvl=%d", r.upgradeLevel);
                GEN::WriteUpgradeLevel(gens[0], 6);
                GEN::CallUpdUpgrades(gens[0]);
            }
        }
        g_step = 6;
        g_stepMs = now;
        return;
    }

    if (g_step == 6) {
        if (!host && g_genIdx >= 0) {
            ue_wrap::FVector loc{};
            E::TryGetActorLocation(Local(), loc);
            if (void* upg = SpawnClassAt(L"prop_transformerUpgrade_C", loc, true)) {
                g_upgB.Set(upg);
                WriteHeldItemName(Local(), L"transformerUpgrade");
                E::WriteMainPlayerMainHandActor(Local(), upg);
                coop::hand_item::FlushLocalHandNow(s, upg);
                coop::power_grid::DevSendInstall(g_genIdx);
                UE_LOGI("[B08-5] CLIENT sent hand generator upgrade #2 (full=6) idx=%d", g_genIdx);
            }
        }
        g_step = 7;
        g_stepMs = now;
        return;
    }

    if (g_step == 7) {
        if (host && now - g_stepMs < 4000) return;
        if (host) {
            FK::Tower towers[coop::net::kFuseTowers];
            const int32_t nT = FK::ReadAll(towers, coop::net::kFuseTowers);
            int32_t fuse0 = -1;
            if (nT > 0) {
                FK::View v{};
                if (FK::ReadView(towers[0].kind, towers[0].obj, v) && v.fuseCount > 0) fuse0 = v.fuses[0];
            }
            std::vector<void*> gens;
            GEN::ReadGenerators(gens);
            int32_t genLvl = -1;
            if (!gens.empty()) {
                GEN::Row r{};
                if (GEN::ReadRow(gens[0], r)) genLvl = r.upgradeLevel;
            }
            UE_LOGI("[B08-5] HOST after_hand tower_fuse0=%d gen_lvl=%d", fuse0, genLvl);
        } else {
            UE_LOGI("[B08-5] CLIENT check_complete");
        }
        UE_LOGI("[B08] DONE arm=b08_c role=%s", host ? "HOST" : "CLIENT");
        g_done = true;
    }
}

}  // namespace

void Tick(coop::net::Session& s) {
    if (g_done) return;
    static const std::string arm = coop::config::ReadEnv("VOTVCOOP_B08_DRILL");
    if (arm.empty()) return;
    if (!s.connected()) return;
    const bool host = (s.role() == coop::net::Role::Host);
    if (host) {
        if (!s.AnyWorldReadyPeer()) return;
        // Wait until slot 1 puppet is actually spawned & alive before starting any reach-checked drill.
        if (coop::players::Registry::Get().LifeOf(1) != coop::players::PuppetLife::Alive) return;
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(1);
        if (!rp || !rp->valid()) return;
    } else {
        if (!coop::net_pump::HasAnnouncedWorldReady()) return;
        if (!Local()) return;
    }

    const uint64_t now = coop::net::NowMs();
    if (g_startMs == 0) {
        g_startMs = now;
        g_stepMs = now;
        UE_LOGI("[B08] START arm=%s role=%s", arm.c_str(), host ? "HOST" : "CLIENT");
        return;
    }
    if (now - g_startMs < (host ? 2000u : 12000u)) return;

    if (arm == "b08_a") StepA(s, host, now);
    else if (arm == "b08_b") StepB(s, host, now);
    else if (arm == "b08_c") StepC(s, host, now);
}

}  // namespace coop::dev::b08_drill
