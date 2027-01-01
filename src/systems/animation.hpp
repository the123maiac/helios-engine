#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <string>
#include <vector>

namespace helios {

// Advances AnimatorComponent timers/crossfades and evaluates SkeletonComponent
// global poses + finalSkinMatrices for GPU compute skinning.
void updateAnimations(Registry& registry, const AssetLibrary& assets, float dt);

// Starts or smoothly crossfades an AnimatorComponent to a named clip.
void triggerAnimationBlend(AnimatorComponent& anim, const std::string& clipName, float blendSec = 0.25f, bool loop = true);

// Builds just the 13-bone Sentinel skeleton + inverseBindMatrices (zero mesh/clip rebuild).
SkeletonComponent buildSentinelSkeleton();

// Builds the procedural 13-bone articulated bronze Sentinel Guardian rig with
// normalized SkinVertex weights and Idle / Walk / Wave animation clips.
void buildSentinelRig(
    MeshData& outMesh,
    SkeletonComponent& outSkel,
    std::vector<AnimationClip>& outClips);

} // namespace helios
