// 3D Model Preview for Windows Explorer - model loading (FBX / OBJ via ufbx, STL native).
#include "model.h"
#include "model_internal.h"
#include "thirdparty/ufbx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_GIF
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_FAILURE_USERMSG
#include "thirdparty/stb_image.h"

#define BCDEC_IMPLEMENTATION
#include "thirdparty/bcdec.h"


// ---------------------------------------------------------------------------------------------
// File helpers
// ---------------------------------------------------------------------------------------------

static FILE* OpenUtf8(const std::string& path) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), (int)path.size(), nullptr, 0);
    if (n <= 0) return nullptr;
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), (int)path.size(), &w[0], n);
    for (auto& c : w) if (c == L'/') c = L'\\';
    return _wfopen(w.c_str(), L"rb");
#else
    std::string p = path;
    for (auto& c : p) if (c == '\\') c = '/';
    return fopen(p.c_str(), "rb");
#endif
}

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out, size_t maxSize) {
    FILE* f = OpenUtf8(path);
    if (!f) return false;
    out.clear();
    uint8_t buf[1 << 16];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.insert(out.end(), buf, buf + n);
        if (out.size() > maxSize) { fclose(f); return false; }
    }
    fclose(f);
    return true;
}

bool FileExists(const std::string& path) {
    FILE* f = OpenUtf8(path);
    if (!f) return false;
    fclose(f);
    return true;
}

std::string NormSlashes(std::string s) {
    for (auto& c : s) if (c == '\\') c = '/';
    return s;
}
std::string DirName(const std::string& p) {
    std::string s = NormSlashes(p);
    size_t k = s.find_last_of('/');
    return k == std::string::npos ? std::string() : s.substr(0, k);
}
std::string BaseName(const std::string& p) {
    std::string s = NormSlashes(p);
    size_t k = s.find_last_of('/');
    return k == std::string::npos ? s : s.substr(k + 1);
}
std::string StripExt(const std::string& name) {
    size_t k = name.find_last_of('.');
    return k == std::string::npos ? name : name.substr(0, k);
}
std::string Lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static int strncasecmp_portable(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]), cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
    return 0;
}
bool IsAbsolute(const std::string& p) {
    if (p.size() >= 2 && p[1] == ':') return true;
    if (!p.empty() && (p[0] == '/' || p[0] == '\\')) return true;
    return false;
}
std::string Join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    return a + "/" + b;
}
std::string UriDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// ---------------------------------------------------------------------------------------------
// Image decoding
// ---------------------------------------------------------------------------------------------

static void BuildMips(Texture& t) {
    while (true) {
        const Texture::Level& src = t.levels.back();
        if (src.w == 1 && src.h == 1) break;
        Texture::Level dst;
        dst.w = std::max(1, src.w / 2);
        dst.h = std::max(1, src.h / 2);
        dst.px.resize((size_t)dst.w * dst.h);
        for (int y = 0; y < dst.h; y++) {
            int y0 = std::min(src.h - 1, y * 2), y1 = std::min(src.h - 1, y * 2 + 1);
            for (int x = 0; x < dst.w; x++) {
                int x0 = std::min(src.w - 1, x * 2), x1 = std::min(src.w - 1, x * 2 + 1);
                uint32_t p[4] = {src.px[(size_t)y0 * src.w + x0], src.px[(size_t)y0 * src.w + x1],
                                 src.px[(size_t)y1 * src.w + x0], src.px[(size_t)y1 * src.w + x1]};
                uint32_t out = 0;
                for (int c = 0; c < 4; c++) {
                    uint32_t s = 0;
                    for (int i = 0; i < 4; i++) s += (p[i] >> (8 * c)) & 255;
                    out |= ((s + 2) / 4) << (8 * c);
                }
                dst.px[(size_t)y * dst.w + x] = out;
            }
        }
        t.levels.push_back(std::move(dst));
    }
}

static bool FinishTexture(const uint8_t* rgba, int w, int h, int maxSize, Texture& out) {
    if (w <= 0 || h <= 0) return false;
    out.levels.clear();
    Texture::Level l0;
    l0.w = w; l0.h = h;
    l0.px.resize((size_t)w * h);
    memcpy(l0.px.data(), rgba, (size_t)w * h * 4);
    out.hasAlpha = false;
    for (uint32_t p : l0.px) if ((p >> 24) < 250) { out.hasAlpha = true; break; }
    out.levels.push_back(std::move(l0));
    BuildMips(out);
    // Drop levels above the size limit
    while (out.levels.size() > 1 && std::max(out.levels[0].w, out.levels[0].h) > maxSize)
        out.levels.erase(out.levels.begin());
    return true;
}

static uint32_t RD32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool DecodeDDS(const uint8_t* d, size_t size, int maxSize, Texture& out) {
    if (size < 128 || memcmp(d, "DDS ", 4) != 0) return false;
    int h = (int)RD32(d + 12), w = (int)RD32(d + 16);
    uint32_t pfFlags = RD32(d + 80), fourCC = RD32(d + 84), bits = RD32(d + 88);
    uint32_t rm = RD32(d + 92), gm = RD32(d + 96), bm = RD32(d + 100), am = RD32(d + 104);
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return false;
    size_t off = 128;
    auto FCC = [](const char* s) { return (uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 24); };
    int bc = 0;  // 1..7 block compression, 0 = uncompressed
    bool bgra = false, rgba = false;
    if (pfFlags & 4) {  // DDPF_FOURCC
        if (fourCC == FCC("DXT1")) bc = 1;
        else if (fourCC == FCC("DXT2") || fourCC == FCC("DXT3")) bc = 2;
        else if (fourCC == FCC("DXT4") || fourCC == FCC("DXT5")) bc = 3;
        else if (fourCC == FCC("ATI1") || fourCC == FCC("BC4U")) bc = 4;
        else if (fourCC == FCC("ATI2") || fourCC == FCC("BC5U")) bc = 5;
        else if (fourCC == FCC("DX10")) {
            if (size < 148) return false;
            uint32_t fmt = RD32(d + 128);
            off = 148;
            switch (fmt) {
                case 70: case 71: case 72: bc = 1; break;
                case 73: case 74: case 75: bc = 2; break;
                case 76: case 77: case 78: bc = 3; break;
                case 79: case 80: case 81: bc = 4; break;
                case 82: case 83: case 84: bc = 5; break;
                case 97: case 98: case 99: bc = 7; break;
                case 27: case 28: case 29: rgba = true; break;
                case 87: case 88: case 90: case 91: case 92: case 93: bgra = true; break;
                default: return false;
            }
        } else return false;
    } else if (bits == 32 || bits == 24) {
        // Uncompressed: decode generically using masks below
    } else return false;

    std::vector<uint8_t> img((size_t)w * h * 4, 255);
    if (bc) {
        int bw = (w + 3) / 4, bh = (h + 3) / 4;
        size_t blockSize = (bc == 1 || bc == 4) ? 8 : 16;
        if (off + (size_t)bw * bh * blockSize > size) return false;
        const uint8_t* src = d + off;
        uint8_t block[4 * 4 * 4];
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++, src += blockSize) {
                uint8_t tmp[16 * 2];
                switch (bc) {
                    case 1: bcdec_bc1(src, block, 16); break;
                    case 2: bcdec_bc2(src, block, 16); break;
                    case 3: bcdec_bc3(src, block, 16); break;
                    case 7: bcdec_bc7(src, block, 16); break;
                    case 4:
                        bcdec_bc4(src, tmp, 4);
                        for (int i = 0; i < 16; i++) { block[i * 4] = block[i * 4 + 1] = block[i * 4 + 2] = tmp[i]; block[i * 4 + 3] = 255; }
                        break;
                    case 5:
                        bcdec_bc5(src, tmp, 8);
                        for (int i = 0; i < 16; i++) { block[i * 4] = tmp[i * 2]; block[i * 4 + 1] = tmp[i * 2 + 1]; block[i * 4 + 2] = 255; block[i * 4 + 3] = 255; }
                        break;
                }
                for (int py = 0; py < 4; py++) {
                    int y = by * 4 + py;
                    if (y >= h) break;
                    for (int px = 0; px < 4; px++) {
                        int x = bx * 4 + px;
                        if (x >= w) break;
                        memcpy(&img[((size_t)y * w + x) * 4], &block[(py * 4 + px) * 4], 4);
                    }
                }
            }
        }
    } else {
        int bpp = rgba || bgra ? 4 : (int)bits / 8;
        if (rgba) { rm = 0xff; gm = 0xff00; bm = 0xff0000; am = 0xff000000; }
        if (bgra) { rm = 0xff0000; gm = 0xff00; bm = 0xff; am = 0xff000000; }
        if (off + (size_t)w * h * bpp > size) return false;
        auto ext = [](uint32_t v, uint32_t m) -> uint8_t {
            if (!m) return 255;
            int sh = 0;
            while (!((m >> sh) & 1)) sh++;
            uint32_t mm = m >> sh;
            return (uint8_t)(((v >> sh) & mm) * 255 / mm);
        };
        bool hasA = (pfFlags & 1) || rgba || bgra;
        const uint8_t* s = d + off;
        for (size_t i = 0; i < (size_t)w * h; i++, s += bpp) {
            uint32_t v = s[0] | (s[1] << 8) | (s[2] << 16) | (bpp == 4 ? ((uint32_t)s[3] << 24) : 0);
            img[i * 4 + 0] = ext(v, rm);
            img[i * 4 + 1] = ext(v, gm);
            img[i * 4 + 2] = ext(v, bm);
            img[i * 4 + 3] = hasA ? ext(v, am) : 255;
        }
    }
    return FinishTexture(img.data(), w, h, maxSize, out);
}

bool DecodeImage(const uint8_t* data, size_t size, int maxSize, Texture& out) {
    if (!data || size < 8 || size > 0x7fffffff) return false;
    if (memcmp(data, "DDS ", 4) == 0) return DecodeDDS(data, size, maxSize, out);
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load_from_memory(data, (int)size, &w, &h, &n, 4);
    if (!px) return false;
    bool ok = FinishTexture(px, w, h, maxSize, out);
    stbi_image_free(px);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Format detection
// ---------------------------------------------------------------------------------------------

enum class Fmt { Unknown, FbxBinary, FbxAscii, Obj, StlBinary, StlAscii, Gltf, Dae };

static bool ContainsWide(const uint8_t* d, size_t n, const char* ascii, bool bigEndian) {
    size_t L = strlen(ascii);
    for (size_t i = 0; i + 2 * L <= n; i++) {
        bool ok = true;
        for (size_t k = 0; k < L && ok; k++) {
            uint8_t lo = d[i + 2 * k + (bigEndian ? 1 : 0)], hi = d[i + 2 * k + (bigEndian ? 0 : 1)];
            ok = hi == 0 && lo == (uint8_t)ascii[k];
        }
        if (ok) return true;
    }
    return false;
}

static Fmt DetectFormat(const uint8_t* d, size_t n) {
    if (n >= 18 && memcmp(d, "Kaydara FBX Binary", 18) == 0) return Fmt::FbxBinary;
    if (n >= 12 && memcmp(d, "glTF", 4) == 0) return Fmt::Gltf;
    size_t head = std::min<size_t>(n, 8192);
    std::string s((const char*)d, head);
    {
        size_t i = 0;
        if (head >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) i = 3;
        while (i < head && isspace(d[i])) i++;
        if (i < head && d[i] == '{' && s.find("\"asset\"") != std::string::npos) return Fmt::Gltf;
        if (s.find("<COLLADA") != std::string::npos) return Fmt::Dae;
        if (head >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF)))
            if (ContainsWide(d, head, "<COLLADA", d[0] == 0xFE)) return Fmt::Dae;
    }
    if (s.find("FBXHeaderExtension") != std::string::npos || s.compare(0, 5, "; FBX") == 0) return Fmt::FbxAscii;

    // STL: binary size test first (binary files may also begin with "solid")
    if (n >= 84) {
        uint32_t tris = RD32(d + 80);
        if ((uint64_t)84 + (uint64_t)tris * 50 == n && tris > 0) return Fmt::StlBinary;
    }
    {
        size_t i = 0;
        while (i < head && isspace(d[i])) i++;
        if (head - i >= 5 && Lower(std::string((const char*)d + i, 5)) == "solid") {
            std::string low = Lower(s);
            if (low.find("facet") != std::string::npos || low.find("endsolid") != std::string::npos) return Fmt::StlAscii;
            if (n >= 84) return Fmt::StlBinary;
        }
    }
    // Binary STL with trailing junk
    if (n >= 84) {
        uint32_t tris = RD32(d + 80);
        if (tris > 0 && (uint64_t)84 + (uint64_t)tris * 50 <= n && (uint64_t)84 + (uint64_t)tris * 50 + 4096 >= n) {
            // Make sure this isn't obviously text
            size_t bin = 0;
            for (size_t i = 0; i < head; i++) if (d[i] == 0 || d[i] > 127) bin++;
            if (bin > 0) return Fmt::StlBinary;
        }
    }

    // OBJ: text, with lines starting with v / f / o / g / mtllib
    size_t nonText = 0;
    for (size_t i = 0; i < head; i++) {
        uint8_t c = d[i];
        if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t' && c != 12)) nonText++;
    }
    if (nonText * 100 <= head) {  // tolerate a few stray bytes (e.g. trailing NUL from ZBrush)
        size_t pos = 0;
        while (pos < head) {
            size_t e = s.find('\n', pos);
            if (e == std::string::npos) e = head;
            std::string line = s.substr(pos, e - pos);
            size_t k = 0;
            while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) k++;
            line = line.substr(k);
            if (line.compare(0, 2, "v ") == 0 || line.compare(0, 2, "v\t") == 0 || line.compare(0, 3, "vn ") == 0 ||
                line.compare(0, 3, "vt ") == 0 || line.compare(0, 2, "f ") == 0 || line.compare(0, 7, "mtllib ") == 0 ||
                line.compare(0, 2, "o ") == 0 || line.compare(0, 2, "g ") == 0)
                return Fmt::Obj;
            pos = e + 1;
        }
    }
    return Fmt::Unknown;
}

// ---------------------------------------------------------------------------------------------
// Shared post-processing
// ---------------------------------------------------------------------------------------------

static void ComputeBounds(Model& m) {
    if (m.pos.empty()) { m.bmin = m.bmax = {0, 0, 0}; return; }
    Vec3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
    for (const Vec3& p : m.pos) {
        mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y); mn.z = std::min(mn.z, p.z);
        mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y); mx.z = std::max(mx.z, p.z);
    }
    m.bmin = mn; m.bmax = mx;
}


// ---------------------------------------------------------------------------------------------
// STL
// ---------------------------------------------------------------------------------------------

struct PosHash {
    size_t operator()(const Vec3& v) const {
        uint32_t a, b, c;
        memcpy(&a, &v.x, 4); memcpy(&b, &v.y, 4); memcpy(&c, &v.z, 4);
        return (size_t)(a * 73856093u) ^ (size_t)(b * 19349663u) ^ (size_t)(c * 83492791u);
    }
};
struct PosEq {
    bool operator()(const Vec3& a, const Vec3& b) const { return a.x == b.x && a.y == b.y && a.z == b.z; }
};
using PosMap = std::unordered_map<Vec3, uint32_t, PosHash, PosEq>;

static void AddFlatTri(Model& m, PosMap& map, Vec3 a, Vec3 b, Vec3 c) {
    // STL is conventionally Z-up; convert to Y-up.
    auto conv = [](Vec3 v) { return Vec3{v.x, v.z, -v.y}; };
    a = conv(a); b = conv(b); c = conv(c);
    if (!Finite(a) || !Finite(b) || !Finite(c)) return;
    uint32_t ix[3];
    const Vec3* vs[3] = {&a, &b, &c};
    for (int k = 0; k < 3; k++) {
        auto it = map.find(*vs[k]);
        if (it != map.end()) ix[k] = it->second;
        else {
            ix[k] = (uint32_t)m.pos.size();
            m.pos.push_back(*vs[k]);
            map.emplace(*vs[k], ix[k]);
        }
    }
    if (ix[0] == ix[1] || ix[1] == ix[2] || ix[0] == ix[2]) return;  // degenerate
    m.idx.push_back(ix[0]); m.idx.push_back(ix[1]); m.idx.push_back(ix[2]);
    m.triMat.push_back(0);
}

static bool LoadStl(const uint8_t* d, size_t n, bool binary, Model& m, std::string& err) {
    m.materials.assign(1, Material());
    m.materials[0] = Material{0.62f, 0.66f, 0.72f, -1, false};
    m.unitScale = 0;  // unknown units
    m.numMeshes = 1;
    PosMap map;
    if (binary) {
        uint32_t tris = RD32(d + 80);
        if ((uint64_t)84 + (uint64_t)tris * 50 > n) tris = (uint32_t)((n - 84) / 50);
        tris = (uint32_t)std::min<size_t>(tris, kMaxTriangles);
        m.format = "STL (binary)";
        m.pos.reserve((size_t)tris / 2 + 16);
        map.reserve((size_t)tris / 2 + 16);
        m.idx.reserve((size_t)tris * 3);
        m.triMat.reserve(tris);
        const uint8_t* p = d + 84;
        for (uint32_t i = 0; i < tris; i++, p += 50) {
            float f[12];
            memcpy(f, p, 48);
            AddFlatTri(m, map, {f[3], f[4], f[5]}, {f[6], f[7], f[8]}, {f[9], f[10], f[11]});
        }
    } else {
        m.format = "STL (ASCII)";
        const char* s = (const char*)d;
        const char* end = s + n;
        Vec3 v[3];
        int k = 0;
        while (s < end) {
            while (s < end && isspace((unsigned char)*s)) s++;
            const char* w = s;
            while (s < end && !isspace((unsigned char)*s)) s++;
            size_t len = (size_t)(s - w);
            if (len == 6 && strncasecmp_portable(w, "vertex", 6) == 0) {
                float c[3] = {0, 0, 0};
                for (int i = 0; i < 3; i++) {
                    while (s < end && isspace((unsigned char)*s)) s++;
                    char buf[64];
                    size_t j = 0;
                    while (s < end && !isspace((unsigned char)*s) && j < 63) buf[j++] = *s++;
                    buf[j] = 0;
                    c[i] = strtof(buf, nullptr);
                }
                if (k < 3) v[k++] = {c[0], c[1], c[2]};
            } else if (len == 7 && strncasecmp_portable(w, "endloop", 7) == 0) {
                if (k == 3) AddFlatTri(m, map, v[0], v[1], v[2]);
                k = 0;
                if (m.triCount() >= kMaxTriangles) break;
            }
        }
    }
    m.numSourceVerts = m.pos.size();
    if (m.idx.empty()) { err = "The STL file contains no triangles."; return false; }
    return true;
}

// ---------------------------------------------------------------------------------------------
// FBX / OBJ via ufbx
// ---------------------------------------------------------------------------------------------

static std::string UStr(const ufbx_string& s) { return std::string(s.data ? s.data : "", s.length); }

static bool NameIsCollision(const std::string& name) {
    std::string l = Lower(name);
    static const char* pre[] = {"ucx_", "ubx_", "usp_", "ucp_", "mcdcx_"};
    for (const char* p : pre) if (l.compare(0, strlen(p), p) == 0) return true;
    auto ends = [&](const char* suf) { size_t n = strlen(suf); return l.size() >= n && l.compare(l.size() - n, n, suf) == 0; };
    return ends("_collision") || ends("_collider") || ends("-col") || ends("_coll");
}

// Returns LOD number from a name suffix such as "_LOD1" / "_LOD_02", or -1.
static int NameLodLevel(const std::string& name) {
    std::string l = Lower(name);
    size_t k = l.rfind("lod");
    if (k == std::string::npos || k == 0) return -1;
    char before = l[k - 1];
    if (before != '_' && before != '-' && before != ' ' && before != '.') return -1;
    size_t i = k + 3;
    if (i < l.size() && (l[i] == '_' || l[i] == '-')) i++;
    if (i >= l.size()) return -1;
    int v = 0;
    size_t j = i;
    while (j < l.size() && isdigit((unsigned char)l[j])) v = v * 10 + (l[j++] - '0');
    if (j == i || j != l.size()) return -1;
    return v;
}

static ufbx_texture* ResolveTex(ufbx_texture* t) {
    int guard = 0;
    while (t && t->type == UFBX_TEXTURE_LAYERED && t->layers.count > 0 && guard++ < 8) t = t->layers.data[0].texture;
    if (t && t->type != UFBX_TEXTURE_FILE) return nullptr;
    return t;
}

TextureLoader::TextureLoader(const LoadOptions& o, Model& m) : opt(o), model(m) {
    modelDir = DirName(o.path);
    if (modelDir.empty() && !o.path.empty()) modelDir = ".";
    modelStem = StripExt(BaseName(o.path));
}

int TextureLoader::Add(Texture&& t) {
    model.textures.push_back(std::move(t));
    return (int)model.textures.size() - 1;
}

bool TextureLoader::TryFile(const std::string& path, Texture& out) {
    if (path.empty()) return false;
    std::vector<uint8_t> bytes;
    if (!ReadWholeFile(path, bytes, (size_t)512 << 20)) return false;
    return DecodeImage(bytes.data(), bytes.size(), opt.maxTextureSize, out);
}

bool TextureLoader::Search(const std::vector<std::string>& refs, Texture& out) {
    std::vector<std::string> direct;
    for (const std::string& r0 : refs) {
        if (r0.empty()) continue;
        std::string r = NormSlashes(r0);
        if (r.compare(0, 8, "file:///") == 0) r = r.substr(8);
        else if (r.compare(0, 7, "file://") == 0) r = r.substr(7);
        if (IsAbsolute(r)) direct.push_back(r);
        else if (!modelDir.empty()) direct.push_back(Join(modelDir, r));
    }
    for (const std::string& p : direct)
        if (FileExists(p) && TryFile(p, out)) return true;
    if (modelDir.empty()) return false;

    // Search by file name in common texture folders, also with alternate extensions.
    std::vector<std::string> names;
    for (const std::string& r : refs) {
        std::string b = BaseName(r);
        if (!b.empty() && std::find(names.begin(), names.end(), b) == names.end()) names.push_back(b);
    }
    static const char* dirs[] = {"", "textures", "Textures", "texture", "Texture", "tex", "Tex", "images", "Images",
                                 "../textures", "../Textures", "../texture", "../Texture", "../tex", "../images",
                                 "..", "../Materials/Textures", "maps", "Maps"};
    static const char* exts[] = {"", ".png", ".tga", ".jpg", ".jpeg", ".bmp", ".psd", ".dds", ".PNG", ".TGA", ".JPG"};
    std::vector<std::string> searchDirs;
    for (const char* d : dirs) searchDirs.push_back(d[0] ? Join(modelDir, d) : modelDir);
    if (!modelStem.empty()) searchDirs.push_back(Join(modelDir, modelStem + ".fbm"));
    for (const std::string& name : names) {
        std::string stem = StripExt(name);
        for (const std::string& dir : searchDirs) {
            for (const char* e : exts) {
                std::string p = Join(dir, e[0] ? stem + e : name);
                if (FileExists(p) && TryFile(p, out)) return true;
            }
        }
    }
    return false;
}

int TextureLoader::Load(const std::string& key, const uint8_t* embedded, size_t embeddedSize, const std::vector<std::string>& refs) {
    if (!opt.loadTextures) return -1;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    int result = -1;
    Texture tex;
    if (embedded && embeddedSize && DecodeImage(embedded, embeddedSize, opt.maxTextureSize, tex)) result = Add(std::move(tex));
    if (result < 0 && Search(refs, tex)) result = Add(std::move(tex));
    cache[key] = result;
    return result;
}

static int LoadUfbxTexture(TextureLoader& tl, ufbx_texture* t) {
    if (!t) return -1;
    std::string key = UStr(t->filename) + "|" + UStr(t->relative_filename) + "|" + std::to_string((uintptr_t)t->content.data);
    const ufbx_blob* blob = nullptr;
    if (t->content.size > 0) blob = &t->content;
    else if (t->video && t->video->content.size > 0) blob = &t->video->content;
    return tl.Load(key, blob ? (const uint8_t*)blob->data : nullptr, blob ? blob->size : 0,
                   {UStr(t->filename), UStr(t->relative_filename), UStr(t->absolute_filename)});
}

// ---------------------------------------------------------------------------------------------
// Shared mesh building
// ---------------------------------------------------------------------------------------------

bool AppendSoup(Model& m, std::vector<Corner>& corners, const std::vector<uint16_t>& triMat, const double* M, bool hasNormals,
                bool hasUV, bool hasColor) {
    size_t ntri = corners.size() / 3;
    if (ntri == 0) return true;
    if (m.triCount() + ntri > kMaxTriangles) return false;

    // Transform to world space first so generated normals are correct under any matrix.
    double I[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!M) M = I;
    // Normal matrix = inverse-transpose of the upper 3x3
    double a = M[0], b = M[4], c = M[8], d = M[1], e = M[5], f = M[9], g = M[2], h = M[6], k = M[10];
    double det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    double N[9];  // row-major inverse-transpose
    if (std::fabs(det) > 1e-30) {
        double id = 1.0 / det;
        N[0] = (e * k - f * h) * id; N[1] = -(d * k - f * g) * id; N[2] = (d * h - e * g) * id;
        N[3] = -(b * k - c * h) * id; N[4] = (a * k - c * g) * id; N[5] = -(a * h - b * g) * id;
        N[6] = (b * f - c * e) * id; N[7] = -(a * f - c * d) * id; N[8] = (a * e - b * d) * id;
    } else {
        N[0] = 1; N[1] = 0; N[2] = 0; N[3] = 0; N[4] = 1; N[5] = 0; N[6] = 0; N[7] = 0; N[8] = 1;
    }
    bool flip = det < 0;  // mirrored transforms reverse winding (we are two-sided, but keep normals consistent)
    (void)flip;
    for (Corner& cr : corners) {
        double x = cr.p[0], y = cr.p[1], z = cr.p[2];
        cr.p[0] = (float)(M[0] * x + M[4] * y + M[8] * z + M[12]);
        cr.p[1] = (float)(M[1] * x + M[5] * y + M[9] * z + M[13]);
        cr.p[2] = (float)(M[2] * x + M[6] * y + M[10] * z + M[14]);
        if (hasNormals) {
            double nx = cr.n[0], ny = cr.n[1], nz = cr.n[2];
            double ox = N[0] * nx + N[1] * ny + N[2] * nz, oy = N[3] * nx + N[4] * ny + N[5] * nz, oz = N[6] * nx + N[7] * ny + N[8] * nz;
            double l = std::sqrt(ox * ox + oy * oy + oz * oz);
            if (l > 1e-20) { ox /= l; oy /= l; oz /= l; }
            cr.n[0] = (float)ox; cr.n[1] = (float)oy; cr.n[2] = (float)oz;
        }
        if (!hasUV) cr.t[0] = cr.t[1] = 0;
        if (!hasColor) cr.c[0] = cr.c[1] = cr.c[2] = cr.c[3] = 1;
    }
    if (!hasNormals) {
        // Smooth normals: area-weighted face normals accumulated on identical positions.
        std::unordered_map<Vec3, uint32_t, PosHash, PosEq> posIndex;
        std::vector<double> acc;
        std::vector<uint32_t> cornerPos(corners.size());
        posIndex.reserve(corners.size() / 2 + 1);
        for (size_t i = 0; i < corners.size(); i++) {
            Vec3 v{corners[i].p[0], corners[i].p[1], corners[i].p[2]};
            auto it = posIndex.find(v);
            if (it == posIndex.end()) {
                it = posIndex.emplace(v, (uint32_t)(acc.size() / 3)).first;
                acc.push_back(0); acc.push_back(0); acc.push_back(0);
            }
            cornerPos[i] = it->second;
        }
        for (size_t t = 0; t < ntri; t++) {
            const float* p0 = corners[t * 3].p;
            const float* p1 = corners[t * 3 + 1].p;
            const float* p2 = corners[t * 3 + 2].p;
            double ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
            double vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
            double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            if (!std::isfinite(nx + ny + nz)) continue;
            for (int c = 0; c < 3; c++) {
                uint32_t pi = cornerPos[t * 3 + c];
                acc[pi * 3] += nx; acc[pi * 3 + 1] += ny; acc[pi * 3 + 2] += nz;
            }
        }
        for (size_t i = 0; i < corners.size(); i++) {
            uint32_t pi = cornerPos[i];
            double x = acc[pi * 3], y = acc[pi * 3 + 1], z = acc[pi * 3 + 2];
            double l = std::sqrt(x * x + y * y + z * z);
            if (l > 1e-30) { x /= l; y /= l; z /= l; } else { x = 0; y = 1; z = 0; }
            corners[i].n[0] = (float)x; corners[i].n[1] = (float)y; corners[i].n[2] = (float)z;
        }
    }

    std::vector<uint32_t> idx(corners.size());
    ufbx_vertex_stream stream = {corners.data(), corners.size(), sizeof(Corner)};
    ufbx_error gerr;
    size_t nv = ufbx_generate_indices(&stream, 1, idx.data(), idx.size(), nullptr, &gerr);
    if (nv == 0) {
        nv = corners.size();
        for (size_t i = 0; i < idx.size(); i++) idx[i] = (uint32_t)i;
    }
    // A model may mix meshes with and without UVs: keep the uv array either empty or full-length.
    bool needUV = hasUV || !m.uv.empty();
    if (needUV && m.uv.size() < m.pos.size() * 2) m.uv.resize(m.pos.size() * 2, 0.0f);
    bool needCol = hasColor || !m.col.empty();
    if (needCol && m.col.size() < m.pos.size()) m.col.resize(m.pos.size(), 0xFFFFFFFFu);
    uint32_t base = (uint32_t)m.pos.size();
    for (size_t i = 0; i < nv; i++) {
        const Corner& cr = corners[i];
        m.pos.push_back({cr.p[0], cr.p[1], cr.p[2]});
        m.nrm.push_back({cr.n[0], cr.n[1], cr.n[2]});
        if (needUV) { m.uv.push_back(cr.t[0]); m.uv.push_back(cr.t[1]); }
        if (needCol) {
            auto enc = [](float v) { return (uint32_t)std::lround(std::sqrt(std::min(1.0f, std::max(0.0f, v))) * 255.0f); };
            m.col.push_back(enc(cr.c[0]) | (enc(cr.c[1]) << 8) | (enc(cr.c[2]) << 16) | (255u << 24));
        }
    }
    for (size_t t = 0; t < ntri; t++) {
        uint32_t i0 = base + idx[t * 3], i1 = base + idx[t * 3 + 1], i2 = base + idx[t * 3 + 2];
        if (!Finite(m.pos[i0]) || !Finite(m.pos[i1]) || !Finite(m.pos[i2])) continue;
        m.idx.push_back(i0); m.idx.push_back(i1); m.idx.push_back(i2);
        m.triMat.push_back(t < triMat.size() ? triMat[t] : 0);
    }
    return true;
}

static bool LoadUfbx(const uint8_t* data, size_t size, Fmt fmt, const LoadOptions& opt, Model& m, std::string& err) {
    ufbx_load_opts o = {};
    o.target_axes = ufbx_axes_right_handed_y_up;
    o.generate_missing_normals = true;
    o.ignore_animation = true;
    o.load_external_files = false;
    o.evaluate_skinning = false;
    o.file_format = fmt == Fmt::Obj ? UFBX_FILE_FORMAT_OBJ : UFBX_FILE_FORMAT_FBX;
    if (fmt != Fmt::Obj) o.target_unit_meters = 1.0f;
    if (!opt.path.empty()) {
        o.filename.data = opt.path.c_str();
        o.filename.length = opt.path.size();
    }
    std::vector<uint8_t> mtl;
    if (fmt == Fmt::Obj && !opt.path.empty()) {
        // Find "mtllib name.mtl" and read it from next to the OBJ.
        const char* s = (const char*)data;
        size_t n = std::min<size_t>(size, 64u << 20);
        for (size_t i = 0; i + 7 < n; i++) {
            if ((i == 0 || s[i - 1] == '\n') && memcmp(s + i, "mtllib", 6) == 0 && (s[i + 6] == ' ' || s[i + 6] == '\t')) {
                size_t a = i + 7, b = a;
                while (b < n && s[b] != '\n' && s[b] != '\r') b++;
                std::string name(s + a, b - a);
                while (!name.empty() && isspace((unsigned char)name.back())) name.pop_back();
                while (!name.empty() && isspace((unsigned char)name.front())) name.erase(name.begin());
                std::string dir = DirName(opt.path);
                if (!ReadWholeFile(IsAbsolute(name) ? name : Join(dir, name), mtl, 64u << 20))
                    ReadWholeFile(Join(dir, StripExt(BaseName(opt.path)) + ".mtl"), mtl, 64u << 20);
                break;
            }
        }
        if (mtl.empty()) ReadWholeFile(Join(DirName(opt.path), StripExt(BaseName(opt.path)) + ".mtl"), mtl, 64u << 20);
        if (!mtl.empty()) { o.obj_mtl_data.data = mtl.data(); o.obj_mtl_data.size = mtl.size(); }
    }

    ufbx_error uerr;
    ufbx_scene* scene = ufbx_load_memory(data, size, &o, &uerr);
    if (!scene) {
        char buf[512];
        ufbx_format_error(buf, sizeof(buf), &uerr);
        err = std::string("Could not parse file: ") + UStr(uerr.description);
        return false;
    }

    // Overlay info
    if (fmt == Fmt::Obj) {
        m.format = "Wavefront OBJ";
        m.unitScale = 0;
    } else {
        char buf[64];
        uint32_t v = scene->metadata.version;
        snprintf(buf, sizeof(buf), "FBX %u.%u %s", v / 1000, (v / 100) % 10, scene->metadata.ascii ? "ASCII" : "binary");
        m.format = buf;
        m.unitScale = 1.0f;
    }
    std::string app = UStr(scene->metadata.latest_application.name);
    std::string appVer = UStr(scene->metadata.latest_application.version);
    if (!app.empty()) m.creator = app + (appVer.empty() ? "" : " " + appVer);
    else m.creator = UStr(scene->metadata.creator);
    if (m.creator.size() > 60) m.creator = m.creator.substr(0, 60) + "...";
    m.numBones = scene->bones.count;
    m.numAnims = scene->anim_stacks.count;
    m.numMaterials = scene->materials.count;

    // Decide which mesh instances to show.
    bool anyLod0Name = false;
    for (size_t i = 0; i < scene->nodes.count; i++)
        if (scene->nodes.data[i]->mesh && NameLodLevel(UStr(scene->nodes.data[i]->name)) == 0) anyLod0Name = true;

    enum Skip { Show = 0, Hidden = 1, Collision = 2, Lod = 3 };
    auto classify = [&](ufbx_node* node) -> int {
        std::string name = UStr(node->name);
        if (NameIsCollision(name)) return Collision;
        if (anyLod0Name && NameLodLevel(name) > 0) return Lod;
        // LOD groups: only the first child branch is shown
        for (ufbx_node* c = node; c && c->parent; c = c->parent) {
            if (c->parent->attrib_type == UFBX_ELEMENT_LOD_GROUP && c->parent->children.count > 1 &&
                c->parent->children.data[0] != c)
                return Lod;
        }
        for (ufbx_node* c = node; c; c = c->parent)
            if (!c->visible) return Hidden;
        return Show;
    };

    struct Inst { ufbx_mesh* mesh; ufbx_node* node; int cls; };
    std::vector<Inst> insts;
    bool anyShown = false, anyNonHiddenFiltered = false;
    for (size_t i = 0; i < scene->meshes.count; i++) {
        ufbx_mesh* mesh = scene->meshes.data[i];
        for (size_t j = 0; j < mesh->instances.count; j++) {
            int c = classify(mesh->instances.data[j]);
            insts.push_back({mesh, mesh->instances.data[j], c});
            if (c == Show) anyShown = true;
            if (c == Collision || c == Lod) anyNonHiddenFiltered = true;
        }
    }
    // Fallbacks so we never show an empty preview because of our filtering.
    if (!anyShown) {
        for (Inst& in : insts) if (in.cls == Hidden) { in.cls = Show; anyShown = true; }
        if (!anyShown) for (Inst& in : insts) in.cls = Show;
    }
    (void)anyNonHiddenFiltered;

    // Materials
    m.materials.clear();
    m.materials.push_back(Material());  // 0 = default
    std::unordered_map<uint32_t, int> matMap;
    TextureLoader texLoader(opt, m);
    auto matIndex = [&](ufbx_material* um) -> int {
        if (!um) return 0;
        auto it = matMap.find(um->typed_id);
        if (it != matMap.end()) return it->second;
        Material mat;
        ufbx_vec4 c = um->pbr.base_color.value_vec4;
        float f = um->pbr.base_factor.has_value ? (float)um->pbr.base_factor.value_real : 1.0f;
        if (um->pbr.base_color.has_value) {
            mat.r = (float)c.x * f; mat.g = (float)c.y * f; mat.b = (float)c.z * f;
        } else if (um->fbx.diffuse_color.has_value) {
            ufbx_vec3 dc = um->fbx.diffuse_color.value_vec3;
            mat.r = (float)dc.x; mat.g = (float)dc.y; mat.b = (float)dc.z;
        }
        // Gamma-encode linear material colours for display (FBX colours are linear).
        mat.r = std::sqrt(std::max(0.0f, std::min(1.0f, mat.r)));
        mat.g = std::sqrt(std::max(0.0f, std::min(1.0f, mat.g)));
        mat.b = std::sqrt(std::max(0.0f, std::min(1.0f, mat.b)));
        ufbx_texture* t = ResolveTex(um->pbr.base_color.texture);
        if (!t) t = ResolveTex(um->fbx.diffuse_color.texture);
        if (t) {
            m.numTextures++;
            mat.texture = LoadUfbxTexture(texLoader, t);
            if (mat.texture >= 0) {
                m.numTexturesFound++;
                ufbx_texture* op = ResolveTex(um->pbr.opacity.texture);
                if (!op) op = ResolveTex(um->fbx.transparency_factor.texture);
                if (op && m.textures[mat.texture].hasAlpha) mat.alphaTest = true;
            }
        }
        float lum = 0.3f * mat.r + 0.59f * mat.g + 0.11f * mat.b;
        if (mat.texture < 0 && lum < 0.03f) { Material def; mat.r = def.r; mat.g = def.g; mat.b = def.b; }
        int idx = (int)m.materials.size();
        if (idx >= 65535) idx = 0; else m.materials.push_back(mat);
        matMap[um->typed_id] = idx;
        return idx;
    };

    struct V { float p[3]; float n[3]; float t[2]; };
    std::vector<uint32_t> triIdx;
    std::vector<V> corners;
    std::vector<uint16_t> cornerMatLocal;  // local material slot per triangle
    std::vector<uint32_t> genIdx;
    std::vector<int> meshesUsed(scene->meshes.count, 0);
    bool truncated = false;

    // Process each mesh once, then instance it.
    for (size_t mi = 0; mi < scene->meshes.count && !truncated; mi++) {
        ufbx_mesh* mesh = scene->meshes.data[mi];
        bool anyInst = false;
        for (const Inst& in : insts) if (in.mesh == mesh && in.cls == Show) anyInst = true;
        for (const Inst& in : insts) if (in.mesh == mesh && in.cls == Collision) m.numHiddenCollision++;
        for (const Inst& in : insts) if (in.mesh == mesh && in.cls == Lod) m.numHiddenLods++;
        if (!anyInst || mesh->num_triangles == 0 || !mesh->vertex_position.exists) continue;

        corners.clear();
        cornerMatLocal.clear();
        triIdx.resize(mesh->max_face_triangles * 3);
        bool hasN = mesh->vertex_normal.exists, hasUV = mesh->vertex_uv.exists;
        for (size_t fi = 0; fi < mesh->faces.count; fi++) {
            ufbx_face face = mesh->faces.data[fi];
            if (face.num_indices < 3) continue;
            uint32_t nt = ufbx_triangulate_face(triIdx.data(), triIdx.size(), mesh, face);
            uint16_t slot = (mesh->face_material.count > fi) ? (uint16_t)std::min<uint32_t>(mesh->face_material.data[fi], 65534) : 0;
            for (uint32_t k = 0; k < nt * 3; k++) {
                uint32_t ix = triIdx[k];
                V v;
                ufbx_vec3 p = ufbx_get_vertex_vec3(&mesh->vertex_position, ix);
                v.p[0] = (float)p.x; v.p[1] = (float)p.y; v.p[2] = (float)p.z;
                if (hasN) {
                    ufbx_vec3 nn = ufbx_get_vertex_vec3(&mesh->vertex_normal, ix);
                    v.n[0] = (float)nn.x; v.n[1] = (float)nn.y; v.n[2] = (float)nn.z;
                } else { v.n[0] = v.n[2] = 0; v.n[1] = 1; }
                if (hasUV) {
                    ufbx_vec2 t = ufbx_get_vertex_vec2(&mesh->vertex_uv, ix);
                    v.t[0] = (float)t.x; v.t[1] = (float)t.y;
                } else { v.t[0] = v.t[1] = 0; }
                corners.push_back(v);
            }
            for (uint32_t k = 0; k < nt; k++) cornerMatLocal.push_back(slot);
        }
        if (corners.empty()) continue;
        genIdx.resize(corners.size());
        ufbx_vertex_stream stream = {corners.data(), corners.size(), sizeof(V)};
        ufbx_error gerr;
        size_t nv = ufbx_generate_indices(&stream, 1, genIdx.data(), genIdx.size(), nullptr, &gerr);
        if (nv == 0 && !corners.empty()) {  // fallback: no dedup
            nv = corners.size();
            for (size_t k = 0; k < genIdx.size(); k++) genIdx[k] = (uint32_t)k;
        }
        m.numSourceVerts += mesh->num_vertices;
        m.numMeshes++;

        for (const Inst& in : insts) {
            if (in.mesh != mesh || in.cls != Show) continue;
            if (m.triCount() + cornerMatLocal.size() > kMaxTriangles) { truncated = true; break; }
            ufbx_node* node = in.node;
            ufbx_matrix g = node->geometry_to_world;
            ufbx_matrix nmx = ufbx_matrix_for_normals(&g);
            uint32_t base = (uint32_t)m.pos.size();
            for (size_t k = 0; k < nv; k++) {
                const V& v = corners[k];
                ufbx_vec3 p = ufbx_transform_position(&g, ufbx_vec3{v.p[0], v.p[1], v.p[2]});
                ufbx_vec3 nn = ufbx_transform_direction(&nmx, ufbx_vec3{v.n[0], v.n[1], v.n[2]});
                double l = std::sqrt(nn.x * nn.x + nn.y * nn.y + nn.z * nn.z);
                if (l > 1e-20) { nn.x /= l; nn.y /= l; nn.z /= l; }
                m.pos.push_back({(float)p.x, (float)p.y, (float)p.z});
                m.nrm.push_back({(float)nn.x, (float)nn.y, (float)nn.z});
                if (hasUV || !m.uv.empty()) {
                    if (m.uv.size() < (size_t)base * 2) m.uv.resize((size_t)base * 2, 0.0f);
                    m.uv.push_back(v.t[0]);
                    m.uv.push_back(v.t[1]);
                }
            }
            // Material mapping for this instance
            std::vector<uint16_t> slotToMat;
            size_t slots = std::max(node->materials.count, mesh->materials.count);
            for (size_t s = 0; s < std::max<size_t>(slots, 1); s++) {
                ufbx_material* um = nullptr;
                if (s < node->materials.count) um = node->materials.data[s];
                else if (s < mesh->materials.count) um = mesh->materials.data[s];
                slotToMat.push_back((uint16_t)matIndex(um));
            }
            size_t ntri = cornerMatLocal.size();
            for (size_t t = 0; t < ntri; t++) {
                uint32_t a = base + genIdx[t * 3], b = base + genIdx[t * 3 + 1], c = base + genIdx[t * 3 + 2];
                if (!Finite(m.pos[a]) || !Finite(m.pos[b]) || !Finite(m.pos[c])) continue;
                m.idx.push_back(a); m.idx.push_back(b); m.idx.push_back(c);
                uint16_t slot = cornerMatLocal[t];
                m.triMat.push_back(slot < slotToMat.size() ? slotToMat[slot] : slotToMat[0]);
            }
        }
    }
    if (!m.uv.empty() && m.uv.size() < m.pos.size() * 2) m.uv.resize(m.pos.size() * 2, 0.0f);
    ufbx_free_scene(scene);

    if (m.idx.empty()) {
        err = "This file contains no mesh geometry";
        if (m.numBones || m.numAnims) err += " (it looks like an animation/skeleton-only file)";
        err += ".";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------

bool LoadModel(const uint8_t* data, size_t size, const LoadOptions& opt, Model& out, std::string& err) {
    out = Model();
    if (!data || size == 0) { err = "The file is empty."; return false; }
    Fmt f = DetectFormat(data, size);
    bool ok = false;
    try {
        switch (f) {
            case Fmt::FbxBinary:
            case Fmt::FbxAscii:
            case Fmt::Obj: ok = LoadUfbx(data, size, f, opt, out, err); break;
            case Fmt::StlBinary: ok = LoadStl(data, size, true, out, err); break;
            case Fmt::StlAscii: ok = LoadStl(data, size, false, out, err); break;
            case Fmt::Gltf: ok = LoadGltf(data, size, opt, out, err); break;
            case Fmt::Dae: ok = LoadCollada(data, size, opt, out, err); break;
            default:
                // Last resort: let ufbx try to auto-detect.
                ok = LoadUfbx(data, size, Fmt::FbxBinary, opt, out, err);
                if (!ok) err = "Not a recognised FBX, OBJ, STL, glTF/GLB or COLLADA file.";
                break;
        }
    } catch (const std::bad_alloc&) {
        err = "Out of memory while loading the model.";
        ok = false;
    } catch (...) {
        err = "Unexpected error while loading the model.";
        ok = false;
    }
    if (ok) {
        if (!out.nrm.empty() && out.nrm.size() != out.pos.size()) out.nrm.resize(out.pos.size(), Vec3{0, 1, 0});
        if (!out.uv.empty() && out.uv.size() != out.pos.size() * 2) out.uv.resize(out.pos.size() * 2, 0.0f);
        if (!out.col.empty() && out.col.size() != out.pos.size()) out.col.resize(out.pos.size(), 0xFFFFFFFFu);
        ComputeBounds(out);
    } else {
        out = Model();
    }
    return ok;
}
