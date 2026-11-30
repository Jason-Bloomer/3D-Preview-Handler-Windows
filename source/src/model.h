// 3D Model Preview for Windows Explorer - model representation and loading.
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

struct Vec3 { float x, y, z; };

// RGBA8 texture with a full mip chain. Pixels are packed as R | G<<8 | B<<16 | A<<24.
struct Texture {
    struct Level { int w = 0, h = 0; std::vector<uint32_t> px; };
    std::vector<Level> levels;
    bool hasAlpha = false;
};

struct Material {
    float r = 0.72f, g = 0.72f, b = 0.74f;  // sRGB base colour
    int texture = -1;                         // index into Model::textures, -1 = none
    bool alphaTest = false;                   // cut out pixels with alpha < 0.5
};

struct Model {
    // Indexed triangle mesh, already in world space (Y up, metres for FBX/OBJ).
    std::vector<Vec3> pos;
    std::vector<Vec3> nrm;          // per vertex; empty = flat shading (face normals)
    std::vector<float> uv;          // 2 floats per vertex (may be empty)
    std::vector<uint32_t> col;      // per-vertex colour multiplier, sRGB-encoded RGBA8 (may be empty)
    std::vector<uint32_t> idx;      // 3 per triangle
    std::vector<uint16_t> triMat;   // material per triangle
    std::vector<Material> materials;
    std::vector<Texture> textures;
    Vec3 bmin{0, 0, 0}, bmax{0, 0, 0};

    // Information shown in the preview overlay
    std::string format;             // e.g. "FBX 7.4 binary"
    std::string creator;            // e.g. "Blender 4.1"
    size_t numMeshes = 0, numMaterials = 0, numTextures = 0, numTexturesFound = 0;
    size_t numBones = 0, numAnims = 0, numSourceVerts = 0;
    size_t numHiddenCollision = 0, numHiddenLods = 0;
    float unitScale = 1.0f;         // metres per unit (for dimension display)

    size_t triCount() const { return idx.size() / 3; }
};

struct LoadOptions {
    std::string path;               // UTF-8 path of the file if known (used for external textures), may be empty
    bool loadTextures = true;
    int maxTextureSize = 2048;      // larger textures are downscaled on load
};

// Loads FBX (binary/ASCII), OBJ or STL from memory. Format is detected from the content.
bool LoadModel(const uint8_t* data, size_t size, const LoadOptions& opt, Model& out, std::string& err);

// Helpers (implemented in model.cpp)
bool ReadWholeFile(const std::string& utf8Path, std::vector<uint8_t>& out, size_t maxSize = (size_t)2 << 30);
bool DecodeImage(const uint8_t* data, size_t size, int maxSize, Texture& out);
