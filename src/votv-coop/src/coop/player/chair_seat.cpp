// coop/player/chair_seat.cpp -- chair/swing sitting replication & dynamic seat prop claim (RAW-076, RAW-161).

#include "coop/player/chair_seat.h"

#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/interactables/atv_passenger.h"
#include "coop/net/protocol.h"
#include "coop/net/session.h"
#include "coop/net/wire_key_util.h"
#include "coop/player/players_registry.h"
#include "coop/player/remote_player.h"
#include "coop/props/prop_key_index.h"
#include "coop/props/prop_syncer.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/devices/atv.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_attach.h"
#include "ue_wrap/engine/engine_mainplayer.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace coop::chair_seat {
namespace {

namespace E = ue_wrap::engine;
namespace P = ue_wrap::prop;
namespace R = ue_wrap::reflection;

using coop::net::ChairSeatStatePayload;
using coop::net::ReliableKind;
using coop::net::StringFromWireKey;
using coop::net::WireKeyFromString;
using ue_wrap::FVector;

struct SeatEntry {
    bool seated = false;
    std::wstring propKey;
    uint32_t propEid = 0;
    float relX = 0.f, relY = 0.f, relZ = 0.f;
};

struct PuppetAttach {
    bool attached = false;
    std::wstring propKey;
    ue_wrap::CachedObjRef seatActor;
    ue_wrap::CachedObjRef puppetActor;
};

std::atomic<coop::net::Session*> g_session{nullptr};
bool g_localSeated = false;
std::wstring g_localKey;
uint32_t g_localEid = 0;
ue_wrap::CachedObjRef g_localSeatProp;
SeatEntry g_slots[coop::net::kMaxPeers] = {};
PuppetAttach g_puppet[coop::net::kMaxPeers] = {};

void* ResolveSeatProp(void* sittingOn) {
    if (!sittingOn || !R::IsLive(sittingOn)) return nullptr;
    void* cur = sittingOn;
    for (int hop = 0; hop < 5 && cur && R::IsLive(cur); ++hop) {
        if (ue_wrap::atv::IsAtv(cur)) return nullptr;
        if (P::IsDescendantOfProp(cur)) return cur;
        void* next = E::ParentActorOf(cur);
        if (!next || next == cur) {
            void* owner = nullptr;
            void* cls = R::ClassOf(cur);
            const int32_t off = cls ? R::FindPropertyOffset(cls, L"Owner") : -1;
            if (off >= 0) std::memcpy(&owner, static_cast<const uint8_t*>(cur) + off, sizeof(owner));
            next = owner;
        }
        cur = next;
    }
    if (sittingOn && ue_wrap::atv::IsAtv(sittingOn)) return nullptr;
    return sittingOn;
}

void* FindSeatActor(const SeatEntry& e) {
    if (e.propEid != 0) {
        if (auto* el = coop::element::Registry::Get().Get(e.propEid)) {
            if (void* a = el->GetActor(); a && R::IsLive(a)) return a;
        }
    }
    if (!e.propKey.empty()) {
        if (void* a = coop::prop_key_index::Find(e.propKey); a && R::IsLive(a)) return a;
    }
    return nullptr;
}

bool ValidRel(const ChairSeatStatePayload& p) {
    return std::isfinite(p.relX) && std::isfinite(p.relY) && std::isfinite(p.relZ) &&
           std::fabs(p.relX) <= 500.f && std::fabs(p.relY) <= 500.f && std::fabs(p.relZ) <= 500.f;
}

void SendState(coop::net::Session* s, int toSlot, const ChairSeatStatePayload& p, int exceptSlot = -1) {
    if (!s || !s->running()) return;
    if (toSlot >= 0) {
        s->SendReliableToSlot(toSlot, ReliableKind::ChairSeatState, &p, sizeof(p));
        return;
    }
    if (s->role() == coop::net::Role::Client) {
        s->SendReliableToSlot(0, ReliableKind::ChairSeatState, &p, sizeof(p));
        return;
    }
    for (int to = 1; to < static_cast<int>(coop::net::kMaxPeers); ++to) {
        if (to != exceptSlot && s->IsSlotWorldReady(to))
            s->SendReliableToSlot(to, ReliableKind::ChairSeatState, &p, sizeof(p));
    }
}

void FillPayload(ChairSeatStatePayload& p, uint8_t slot, const SeatEntry& e) {
    p = ChairSeatStatePayload{};
    WireKeyFromString(e.propKey, p.propKey);
    p.propEid = e.propEid;
    p.relX = e.relX;
    p.relY = e.relY;
    p.relZ = e.relZ;
    p.slot = slot;
    p.seated = e.seated ? 1u : 0u;
}

void DetachPuppet(int slot) {
    PuppetAttach& pa = g_puppet[slot];
    if (!pa.attached) return;
    coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(slot));
    if (rp && rp->valid() && rp->GetActor() == pa.puppetActor.Raw() && R::IsLive(pa.puppetActor.Raw())) {
        E::DetachActorFromParent(pa.puppetActor.Raw());
        rp->SetChairSeated(false);
    }
    pa = PuppetAttach{};
    UE_LOGI("chair_seat: puppet slot %d detached from chair", slot);
}

}  // namespace

void Install(coop::net::Session* session) {
    g_session.store(session, std::memory_order_release);
}

void Tick() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    void* local = coop::players::Registry::Get().Local();
    if (!local || !R::IsLive(local)) return;

    void* sittingOn = nullptr;
    const bool hasSit = E::ReadMainPlayerSittingOn(local, sittingOn) && sittingOn && R::IsLive(sittingOn);
    void* seatProp = (hasSit && !coop::atv_passenger::LocalIsPassenger()) ? ResolveSeatProp(sittingOn) : nullptr;
    const bool nowSeated = seatProp != nullptr;

    std::wstring key;
    uint32_t eid = 0;
    if (nowSeated) {
        if (P::IsDescendantOfProp(seatProp)) {
            key = P::GetInteractableKeyString(seatProp);
            if (key == L"None") key.clear();
            const auto foundEid = coop::element::Registry::Get().EidForActor(seatProp);
            if (foundEid != coop::element::kInvalidId) eid = foundEid;
            if (E::IsActorRootSimulatingPhysics(seatProp)) {
                coop::prop_syncer::Claim(seatProp, coop::net::PropSyncReason::Seat);
            }
        }
    }

    const bool changed = (nowSeated != g_localSeated) ||
                         (nowSeated && (key != g_localKey || seatProp != g_localSeatProp.Raw()));
    if (!changed) return;

    const uint8_t me = coop::players::Registry::Get().LocalPeerId();
    g_localSeated = nowSeated;
    g_localKey = key;
    g_localEid = eid;
    if (nowSeated) g_localSeatProp.Set(seatProp);
    else g_localSeatProp.Reset();

    SeatEntry& self = g_slots[me < coop::net::kMaxPeers ? me : 0];
    self = SeatEntry{};
    self.seated = nowSeated;
    self.propKey = key;
    self.propEid = eid;
    if (nowSeated) {
        FVector pLoc{}, sLoc{};
        if (E::TryGetActorLocation(local, pLoc) && E::TryGetActorLocation(seatProp, sLoc)) {
            self.relX = pLoc.X - sLoc.X;
            self.relY = pLoc.Y - sLoc.Y;
            self.relZ = pLoc.Z - sLoc.Z;
        }
    }
    ChairSeatStatePayload pkt{};
    FillPayload(pkt, me, self);
    SendState(s, -1, pkt);
    UE_LOGI("chair_seat: local %s key='%ls' eid=%u rel=(%.1f,%.1f,%.1f)",
            nowSeated ? "SAT" : "STOOD", key.c_str(), eid, self.relX, self.relY, self.relZ);
}

void TickPuppets() {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running() || !s->connected()) return;
    const uint8_t me = coop::players::Registry::Get().LocalPeerId();
    for (int slot = 0; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (slot == me) continue;
        const SeatEntry& e = g_slots[slot];
        if (!e.seated) {
            DetachPuppet(slot);
            continue;
        }
        coop::RemotePlayer* rp = coop::players::Registry::Get().Puppet(static_cast<uint8_t>(slot));
        if (!rp || !rp->valid() || rp->IsRagdollDisplayed() || !R::IsLive(rp->GetActor())) {
            DetachPuppet(slot);
            continue;
        }
        void* seatActor = FindSeatActor(e);
        if (!seatActor || !R::IsLive(seatActor)) continue;
        void* puppetActor = rp->GetActor();
        PuppetAttach& pa = g_puppet[slot];
        if (pa.attached && pa.seatActor.Is(seatActor) && pa.puppetActor.Is(puppetActor)) {
            continue;
        }
        DetachPuppet(slot);
        FVector sLoc{};
        if (E::TryGetActorLocation(seatActor, sLoc)) {
            E::SetActorLocation(puppetActor, FVector{sLoc.X + e.relX, sLoc.Y + e.relY, sLoc.Z + e.relZ});
        }
        if (E::AttachActorToActorKeepWorld(puppetActor, seatActor, false)) {
            rp->SetChairSeated(true);
            pa.attached = true;
            pa.propKey = e.propKey;
            pa.seatActor.Set(seatActor);
            pa.puppetActor.Set(puppetActor);
            UE_LOGI("chair_seat: puppet slot %d attached to chair '%ls' (eid=%u)",
                    slot, e.propKey.c_str(), e.propEid);
        }
    }
}

void OnReliable(const ChairSeatStatePayload& p, uint8_t senderSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || !s->running()) return;
    if (!ValidRel(p) || p.seated > 1) return;
    if (s->role() == coop::net::Role::Host) {
        if (senderSlot == 0 || senderSlot >= coop::net::kMaxPeers) return;
        if (p.slot != senderSlot) return;
        SeatEntry& e = g_slots[senderSlot];
        e.seated = p.seated != 0;
        e.propKey = StringFromWireKey(p.propKey);
        e.propEid = p.propEid;
        e.relX = p.relX;
        e.relY = p.relY;
        e.relZ = p.relZ;
        SendState(s, -1, p, senderSlot);
        UE_LOGI("chair_seat: HOST slot %u %s key='%ls' eid=%u",
                static_cast<unsigned>(senderSlot), e.seated ? "SAT" : "STOOD", e.propKey.c_str(), e.propEid);
        return;
    }
    if (senderSlot != 0 || p.slot >= coop::net::kMaxPeers) return;
    const uint8_t me = coop::players::Registry::Get().LocalPeerId();
    if (p.slot == me) return;
    SeatEntry& e = g_slots[p.slot];
    e.seated = p.seated != 0;
    e.propKey = StringFromWireKey(p.propKey);
    e.propEid = p.propEid;
    e.relX = p.relX;
    e.relY = p.relY;
    e.relZ = p.relZ;
    UE_LOGI("chair_seat: CLIENT slot %u %s key='%ls' eid=%u",
            static_cast<unsigned>(p.slot), e.seated ? "SAT" : "STOOD", e.propKey.c_str(), e.propEid);
}

void QueueConnectBroadcastForSlot(int peerSlot) {
    auto* s = g_session.load(std::memory_order_acquire);
    if (!s || s->role() != coop::net::Role::Host) return;
    if (peerSlot <= 0 || peerSlot >= static_cast<int>(coop::net::kMaxPeers)) return;
    for (int slot = 0; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        if (!g_slots[slot].seated) continue;
        ChairSeatStatePayload pkt{};
        FillPayload(pkt, static_cast<uint8_t>(slot), g_slots[slot]);
        SendState(s, peerSlot, pkt);
    }
}

void OnDisconnectForSlot(int slot) {
    if (slot <= 0 || slot >= static_cast<int>(coop::net::kMaxPeers)) return;
    DetachPuppet(slot);
    g_slots[slot] = SeatEntry{};
}

bool IsLocalSeated() { return g_localSeated; }

void OnDisconnect() {
    for (int slot = 0; slot < static_cast<int>(coop::net::kMaxPeers); ++slot) {
        DetachPuppet(slot);
        g_slots[slot] = SeatEntry{};
    }
    g_localSeated = false;
    g_localKey.clear();
    g_localEid = 0;
    g_localSeatProp.Reset();
}

}  // namespace coop::chair_seat
