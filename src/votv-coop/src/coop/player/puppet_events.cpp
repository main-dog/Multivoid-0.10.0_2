// coop/player/puppet_events.cpp -- see coop/player/puppet_events.h.

#include "coop/player/puppet_events.h"

#include "coop/net/protocol.h"
#include "coop/player/players_registry.h"

#include "ue_wrap/core/hot_path_guard.h"

#include <array>
#include <vector>

namespace coop::puppet_events {
namespace {



template <typename Fn>
struct List {
    std::vector<Fn> fn;
    bool Add(Fn f) {
        for (size_t i = 0; i < fn.size(); ++i)
            if (fn[i] == f) return true;
        fn.push_back(f);
        return true;
    }
};

List<LifeFn> g_life;
List<PoseFn> g_pose;

enum class Seen : uint8_t { Nothing, Alive, Dead };
std::array<Seen, coop::players::kMaxPeers> g_seen{};

}  // namespace

bool AddLifeListener(LifeFn fn) {
    UE_ASSERT_GAME_THREAD("puppet_events::AddLifeListener");
    return fn != nullptr && g_life.Add(fn);
}

bool AddPoseListener(PoseFn fn) {
    UE_ASSERT_GAME_THREAD("puppet_events::AddPoseListener");
    return fn != nullptr && g_pose.Add(fn);
}

void Announce(uint8_t slot, const coop::net::PoseSnapshot& pose) {
    UE_ASSERT_GAME_THREAD("puppet_events::Announce");
    if (slot >= coop::players::kMaxPeers) return;
    // Alive is the test the registry's LifeOf applies to the same stream: any positive health.
    const bool alive = pose.healthFrac > 0;
    const Seen now = alive ? Seen::Alive : Seen::Dead;
    const Seen was = g_seen[slot];
    g_seen[slot] = now;
    if (was != Seen::Nothing && was != now)
        for (size_t i = 0, n = g_life.fn.size(); i < n; ++i) g_life.fn[i](slot, alive);
    for (size_t i = 0, n = g_pose.fn.size(); i < n; ++i) g_pose.fn[i](slot, pose);
}

void ForgetSlot(uint8_t slot) {
    UE_ASSERT_GAME_THREAD("puppet_events::ForgetSlot");
    if (slot < coop::players::kMaxPeers) g_seen[slot] = Seen::Nothing;
}

}  // namespace coop::puppet_events
