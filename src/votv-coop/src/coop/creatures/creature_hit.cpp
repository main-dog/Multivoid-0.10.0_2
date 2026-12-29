// coop/creatures/creature_hit.cpp -- see coop/creatures/creature_hit.h.

#include "coop/creatures/creature_hit.h"

#include "coop/creatures/hunt_gray.h"
#include "coop/creatures/npc_mirror_brain.h"
#include "coop/element/element.h"
#include "coop/element/registry.h"

#include "ue_wrap/actors/ambient_creature.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"

namespace coop::creature_hit {

namespace R  = ue_wrap::reflection;
namespace EL = coop::element;

namespace {

// B11.6 (RAW-102, RAW-413): non-Npc hazard actors whose hits on client puppets the host delivers.
bool IsDeliveredHazard(void* actor) {
    void* cls = actor ? R::ClassOf(actor) : nullptr;
    if (!cls) return false;
    static ue_wrap::CachedObjRef s_lazerBase;
    static ue_wrap::CachedObjRef s_ufoZap;
    if (!s_lazerBase.Alive()) {
        if (void* c = ue_wrap::object_index::ClassByName(L"doohickeyLazer_C")) s_lazerBase.Set(c);
    }
    if (!s_ufoZap.Alive()) {
        if (void* c = ue_wrap::object_index::ClassByName(L"hoelUfoAttack_C")) s_ufoZap.Set(c);
    }
    if (void* lz = s_lazerBase.Get(); lz && R::IsDescendantOfAny(cls, &lz, 1)) return true;
    if (void* uz = s_ufoZap.Get(); uz && R::IsDescendantOfAny(cls, &uz, 1)) return true;
    return false;
}

}  // namespace

bool IsCreature(void* actor) {
    if (!actor) return false;
    const EL::Registry& reg = EL::Registry::Get();
    const EL::ElementId eid = reg.EidForActor(actor);
    if (eid == EL::kInvalidId) return false;
    const EL::Element* el = reg.Get(eid);
    return el && el->GetType() == EL::ElementType::Npc;
}

bool IsDelivered(void* actor) {
    if (ue_wrap::ambient_creature::IsWalker(actor)) return true;  // a prop, not an Npc, and its copy's timers are off
    if (coop::hunt_gray::IsController(actor)) return true;        // the Grays' punch: a level actor whose copy never punches
    if (IsDeliveredHazard(actor)) return true;                    // bunny/dodecahedron lasers & Thunder Wisp zap
    return IsCreature(actor) && coop::npc_mirror_brain::IsParkedClass(R::ClassOf(actor));
}

}  // namespace coop::creature_hit
