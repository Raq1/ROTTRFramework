#pragma once
// (v1.1.17) The player's cloth against the level inside the cloth's own solver. The cloth level collision had corrected
// the knots once a frame after the game's solve (features.cpp, ApplyClothLevelCollision): the solver pulled them back
// into the level on the next frame and the correction pushed them out again, a strip knot only caught once it crossed
// the surface and then lifted the whole clearance at once, and on a cloth job the correction came after the job had
// already built the frame's cloth matrices (ClothComponent::SimulatePiece: Simulate, then CalculateClothMatrices), so a
// frame showed it or not depending on which thread ran the job. Here the level around the cloth's knots is probed on the
// game thread (level_spheres.h: downward probes in cells around every knot, sideways ones from the cloth's middle) and
// turned into spheres resting on it; each cloth state gets the ones near its knots added to its own collision primitives
// for its Simulate (type 0 spheres, which ClothState::SimulateStep pushes the knots out of in every constraint pass and
// whose inward velocity it takes away), so the solver keeps the knots out of the level while it solves. (v1.1.18) The
// only way: Cloth level collision ([General] ClothLevelCollision) is this; the correction after the solve removed.
#include <cstdint>

namespace ClothLevel {
// probe(context, from, to, point, normal): the level hit between from and to (point and normal), or false
using ProbeFn = bool (*)(void* context, const float* from, const float* to, float* point, float* normal);

// Game thread, every tick while the cloth level collision is on: the player's cloth states (null entries skipped).
void TickGameThread(void* const* states, int count, ProbeFn probe, void* context);
// Nothing given any more (off, no cloth, a load); the level is probed again from scratch.
void Clear();
// Any thread, in place of ClothState::Simulate: simulate(state) with the level's spheres near the state added to its
// collision primitives for the call (simulate(state) alone when there are none).
void Simulate(void* state, void (*simulate)(void*));
// The state's own collision primitives, the game's list and count (true: Simulate stands in for them right now).
bool GameCollisions(void* state, std::uint8_t*& collisions, unsigned int& count);
}
