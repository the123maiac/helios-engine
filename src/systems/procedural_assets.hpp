#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

namespace helios {

// Generates all procedural PBR textures (albedo/normal/ORM/emissive), materials,
// and high-detail architectural/prop meshes into AssetLibrary.
void generateProceduralAssets(AssetLibrary& assets);

// Builds a clean UE5-style blank starter scene (sky + SunLight + Ground grid floor),
// keeping all procedural assets loaded so + Add meshes/materials are ready immediately.
void buildBlankScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings);

// Builds the flagship "Sunlit Ancient Temple Courtyard" showcase scene,
// populating AssetLibrary (if needed), ECS Registry, and RenderSettings.
void buildTempleCourtyardScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings);

// Builds the Helios Engine 3.0 open-world "Sunlit Valley" showcase scene
// (128x128 HeightField terrain, instanced wind foliage, 13-bone animated Sentinel,
// 32 warm lanterns for clustered lighting, hinged pendulum, AudioReverbZone).
void buildOpenWorldValleyScene(Registry& registry, AssetLibrary& assets, RenderSettings& settings);

} // namespace helios
