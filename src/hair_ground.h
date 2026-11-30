#pragma once
// (v1.1.14) PureHair against the ground; (v1.1.15) against the level's collision, as the cloth's level collision. The
// hair's simulation (HairSimSolveConstraintsCS) pushes each guide point out of a list of capsules that
// cdc::UpdateSimulationCollisionCapsules (Steam 0x286C70) fills every frame from the outfit's cloth collision shapes; the
// shader takes any number (g_NumCollisionCapsules). The level around the hair is added to that list as spheres
// (level_spheres.h): line probes against the level's collision (CollisionSceneClient::LineProbe with the cloth level
// collision's mask), a grid of them down around the hair and a ring of them sideways, on the game thread; each hit a
// sphere resting on the surface there, small near an edge that drops away and large on open floor, taken until the
// surface is covered. The list's room: cdc::GetNumCollisionCapsules (0x27B920), counted when a hair is made, answers
// LevelSpheres::kMaxSpheres more, and that many are always added (unused ones far under the hair), as the shader pairs each
// capsule with last frame's of the same index. [Hair] GroundCollision (1), the PureHair editor's "Level" section.
namespace HairGround {
bool Initialize();        // before MH_ApplyQueued: checks the code and creates the hooks
bool Available();
const char* Status();     // in words, for the menu and the log
void SetEnabled(bool on);
bool Enabled();
void TickGameThread();    // the probes and the spheres for the hairs drawn lately
}
