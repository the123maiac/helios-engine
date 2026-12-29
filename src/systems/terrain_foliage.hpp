#pragma once

#include "core/ecs.hpp"
#include "core/types.hpp"

#include <string>
#include <vector>

namespace helios {

// Deterministic multi-octave ridged fBM + valley basin terrain height generator
// (or grayscale heightmap loader when terrain.heightmapPath is set).
void generateTerrainHeights(TerrainComponent& terrain);

// Bilinear height and normal sampling in world space matching both the rendered
// terrain mesh and Jolt HeightFieldShape collider.
float sampleTerrainHeight(const TerrainComponent& terrain, const glm::vec3& worldOrigin, float wx, float wz);
glm::vec3 sampleTerrainNormal(const TerrainComponent& terrain, const glm::vec3& worldOrigin, float wx, float wz);

// Generates a smooth, tangent-equipped MeshData directly from TerrainComponent.
MeshData buildTerrainMesh(const TerrainComponent& terrain, const std::string& meshName = "ValleyTerrain");

// Deterministically scatters instanced foliage transforms across the first
// TerrainComponent in the registry (or flat y=0 if no terrain exists).
void scatterFoliage(FoliageComponent& foliage, const Registry& registry);

// Procedural botanical PBR texture sets (512^2):
// - MediterraneanBark (opaque seamless fissured bark)
// - OliveLeafCard / CypressLeafCard / GrassTuftCard / WildflowerCard / FernCard (RGBA alpha-cutout with RGB bleed)
void generateBarkTextures(std::vector<TextureData>& out);
void generateOliveLeafCardTextures(std::vector<TextureData>& out);
void generateCypressLeafCardTextures(std::vector<TextureData>& out);
void generateGrassTuftCardTextures(std::vector<TextureData>& out);
void generateWildflowerCardTextures(std::vector<TextureData>& out);
void generateFernCardTextures(std::vector<TextureData>& out);

// Procedural botanical & architectural accent meshes used in the Sunlit Valley demo.
MeshData createGrassTuftMesh();
MeshData createWildflowerTuftMesh();
MeshData createFernClumpMesh();
MeshData createCypressTrunkMesh();
MeshData createCypressLeavesMesh();
MeshData createCypressTreeMesh(); // Combined fallback mesh
MeshData createOliveTrunkMesh();
MeshData createOliveLeavesMesh();
MeshData createOliveTreeMesh();   // Combined fallback mesh
MeshData createShrubMesh();
MeshData createSteppingStoneMesh();
MeshData createStoneLanternMesh();
MeshData createLanternCoreMesh();

} // namespace helios
