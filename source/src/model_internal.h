// 3D Model Preview - helpers shared between the format loaders (not part of the public API).
#pragma once
#include "model.h"

#include <cmath>
#include <map>
#include <string>
#include <vector>

static const size_t kMaxTriangles = 30u * 1000u * 1000u;

// Paths (UTF-8, either slash direction)
bool FileExists(const std::string& path);
std::string NormSlashes(std::string s);
std::string DirName(const std::string& p);
std::string BaseName(const std::string& p);
std::string StripExt(const std::string& name);
std::string Lower(std::string s);
bool IsAbsolute(const std::string& p);
std::string Join(const std::string& a, const std::string& b);
std::string UriDecode(const std::string& s);  // %20 -> ' ' etc.

inline bool Finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Finds and decodes textures: embedded bytes first, then the referenced paths, then a search by file
// name through common texture folders (with alternate extensions). Results are cached per key.
struct TextureLoader {
    const LoadOptions& opt;
    Model& model;
    std::string modelDir, modelStem;
    std::map<std::string, int> cache;  // key -> texture index (-1 = failed)

    TextureLoader(const LoadOptions& o, Model& m);
    int Add(Texture&& t);
    bool TryFile(const std::string& path, Texture& out);
    bool Search(const std::vector<std::string>& refs, Texture& out);
    // Returns a texture index or -1. `embedded` may be null.
    int Load(const std::string& key, const uint8_t* embedded, size_t embeddedSize, const std::vector<std::string>& refs);
};

// One triangle corner before de-duplication.
struct Corner {
    float p[3];
    float n[3];
    float t[2];
    float c[4];  // linear RGBA vertex colour (1,1,1,1 when absent)
};

// Appends a triangle soup (3 corners per triangle, `triMat` = material per triangle) to the model,
// transformed by the column-major 4x4 matrix `M` (may be null for identity).
// If `hasNormals` is false, smooth normals are generated. Returns false if the triangle limit was hit.
bool AppendSoup(Model& m, std::vector<Corner>& corners, const std::vector<uint16_t>& triMat, const double* M, bool hasNormals,
                bool hasUV, bool hasColor = false);

// Loaders implemented in their own files
bool LoadGltf(const uint8_t* data, size_t size, const LoadOptions& opt, Model& m, std::string& err);
bool LoadCollada(const uint8_t* data, size_t size, const LoadOptions& opt, Model& m, std::string& err);
