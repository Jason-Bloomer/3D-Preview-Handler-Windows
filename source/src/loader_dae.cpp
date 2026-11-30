// 3D Model Preview - COLLADA (.dae) loader built on pugixml.
//
// Supports: <triangles>, <polylist>, <polygons>, <tristrips>, <trifans>; node hierarchies with
// <matrix>/<translate>/<rotate>/<scale>; <instance_node>; skin/morph controllers (shown in bind pose);
// profile_COMMON materials (diffuse colour or texture, 1.4 and 1.5 texture binding styles);
// <unit> and <up_axis>.
#include "model_internal.h"

#include <cstring>
#include <unordered_map>

#ifndef PUGIXML_NO_XPATH
#define PUGIXML_NO_XPATH
#endif
#ifndef PUGIXML_NO_EXCEPTIONS
#define PUGIXML_NO_EXCEPTIONS
#endif
#ifndef PUGIXML_NO_STL
#define PUGIXML_NO_STL
#endif
#include "thirdparty/pugixml.hpp"

namespace {

using pugi::xml_node;

struct Mat4 {
    double m[16];  // column-major
    static Mat4 Identity() {
        Mat4 r;
        for (int i = 0; i < 16; i++) r.m[i] = (i % 5 == 0) ? 1.0 : 0.0;
        return r;
    }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r;
        for (int c = 0; c < 4; c++)
            for (int rr = 0; rr < 4; rr++) {
                double s = 0;
                for (int k = 0; k < 4; k++) s += m[k * 4 + rr] * b.m[c * 4 + k];
                r.m[c * 4 + rr] = s;
            }
        return r;
    }
};

const char* SkipWs(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

void ParseFloats(const char* s, std::vector<float>& out, size_t expected) {
    out.clear();
    if (!s) return;
    out.reserve(expected);
    const char* p = s;
    while (true) {
        p = SkipWs(p);
        if (!*p) break;
        char* end = nullptr;
        float v = strtof(p, &end);
        if (end == p) {  // garbage token: skip it
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
            continue;
        }
        out.push_back(v);
        p = end;
    }
}

void ParseInts(const char* s, std::vector<int>& out) {
    out.clear();
    if (!s) return;
    const char* p = s;
    while (true) {
        p = SkipWs(p);
        if (!*p) break;
        char* end = nullptr;
        long v = strtol(p, &end, 10);
        if (end == p) {
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
            continue;
        }
        out.push_back((int)v);
        p = end;
    }
}

std::string UrlId(const char* url) {
    if (!url) return std::string();
    return url[0] == '#' ? std::string(url + 1) : std::string(url);
}

// Triangulates a planar (possibly concave) polygon by ear clipping. Returns local vertex index triplets.
// Falls back to a fan for degenerate input or very large polygons.
void TriangulatePolygon(const std::vector<double>& pts3, std::vector<int>& tris) {
    tris.clear();
    int n = (int)(pts3.size() / 3);
    auto fan = [&]() { for (int k = 1; k + 1 < n; k++) { tris.push_back(0); tris.push_back(k); tris.push_back(k + 1); } };
    if (n < 3) return;
    if (n == 3 || n > 256) { fan(); return; }
    // Newell normal -> projection plane
    double nx = 0, ny = 0, nz = 0;
    for (int i = 0; i < n; i++) {
        const double* a = &pts3[i * 3];
        const double* b = &pts3[((i + 1) % n) * 3];
        nx += (a[1] - b[1]) * (a[2] + b[2]);
        ny += (a[2] - b[2]) * (a[0] + b[0]);
        nz += (a[0] - b[0]) * (a[1] + b[1]);
    }
    double ax = std::fabs(nx), ay = std::fabs(ny), az = std::fabs(nz);
    if (ax + ay + az < 1e-30) { fan(); return; }
    int u = 0, v = 1;
    double sign = nz;
    if (ax >= ay && ax >= az) { u = 1; v = 2; sign = nx; }
    else if (ay >= ax && ay >= az) { u = 2; v = 0; sign = ny; }
    std::vector<double> x(n), y(n);
    for (int i = 0; i < n; i++) { x[i] = pts3[i * 3 + u]; y[i] = pts3[i * 3 + v]; }
    double orient = sign > 0 ? 1.0 : -1.0;  // counter-clockwise in the projected plane
    auto cross = [&](int a, int b, int c) { return ((x[b] - x[a]) * (y[c] - y[a]) - (y[b] - y[a]) * (x[c] - x[a])) * orient; };
    auto inside = [&](int p, int a, int b, int c) {
        double d1 = ((x[b] - x[a]) * (y[p] - y[a]) - (y[b] - y[a]) * (x[p] - x[a])) * orient;
        double d2 = ((x[c] - x[b]) * (y[p] - y[b]) - (y[c] - y[b]) * (x[p] - x[b])) * orient;
        double d3 = ((x[a] - x[c]) * (y[p] - y[c]) - (y[a] - y[c]) * (x[p] - x[c])) * orient;
        return d1 >= 0 && d2 >= 0 && d3 >= 0;
    };
    std::vector<int> ring(n);
    for (int i = 0; i < n; i++) ring[i] = i;
    int guard = 0;
    while (ring.size() > 3 && guard++ < n * n) {
        bool clipped = false;
        int m = (int)ring.size();
        for (int i = 0; i < m; i++) {
            int a = ring[(i + m - 1) % m], b = ring[i], c = ring[(i + 1) % m];
            if (cross(a, b, c) <= 0) continue;  // reflex vertex
            bool ear = true;
            auto same = [&](int p, int q) { return x[p] == x[q] && y[p] == y[q]; };
            for (int k : ring) {
                if (k == a || k == b || k == c) continue;
                if (same(k, a) || same(k, b) || same(k, c)) continue;  // keyhole bridge duplicates
                if (inside(k, a, b, c)) { ear = false; break; }
            }
            if (!ear) continue;
            tris.push_back(a); tris.push_back(b); tris.push_back(c);
            ring.erase(ring.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped) break;
    }
    if (ring.size() == 3) {
        tris.push_back(ring[0]); tris.push_back(ring[1]); tris.push_back(ring[2]);
    } else if (ring.size() > 3) {  // self-intersecting or degenerate remainder: fan it
        for (size_t k = 1; k + 1 < ring.size(); k++) { tris.push_back(ring[0]); tris.push_back(ring[k]); tris.push_back(ring[k + 1]); }
    }
}

struct Source {
    std::vector<float> data;
    int stride = 1, offset = 0;
    size_t count = 0;
    bool Get(size_t i, int comp, float& v) const {
        size_t k = (size_t)offset + i * (size_t)stride + (size_t)comp;
        if (i >= count || comp >= stride || k >= data.size()) return false;
        v = data[k];
        return true;
    }
};

struct Input {
    std::string semantic;
    const Source* src = nullptr;
    int offset = 0, set = 0;
};

struct Dae {
    const LoadOptions& opt;
    Model& m;
    TextureLoader tex;
    std::unordered_map<std::string, xml_node> ids;
    std::unordered_map<std::string, Source> sources;
    std::unordered_map<std::string, int> materialCache;  // material id -> index
    size_t instances = 0, geometries = 0, unsupported = 0;
    bool truncated = false;
    std::vector<float> ftmp;
    std::vector<int> itmp, vcount;

    Dae(const LoadOptions& o, Model& model) : opt(o), m(model), tex(o, model) {}

    void IndexIds(xml_node root) {
        // Iterative walk (deep documents must not overflow the stack)
        std::vector<xml_node> stack{root};
        while (!stack.empty()) {
            xml_node n = stack.back();
            stack.pop_back();
            if (const char* id = n.attribute("id").value(); id && *id) ids.emplace(id, n);
            for (xml_node c = n.last_child(); c; c = c.previous_sibling())
                if (c.type() == pugi::node_element) stack.push_back(c);
        }
    }
    xml_node ById(const std::string& id) {
        auto it = ids.find(id);
        return it == ids.end() ? xml_node() : it->second;
    }

    const Source* GetSource(const std::string& id) {
        auto it = sources.find(id);
        if (it != sources.end()) return &it->second;
        xml_node s = ById(id);
        if (!s || strcmp(s.name(), "source") != 0) return nullptr;
        Source src;
        xml_node fa = s.child("float_array");
        xml_node acc = s.child("technique_common").child("accessor");
        if (!fa) return nullptr;
        size_t declared = fa.attribute("count").as_ullong(0);
        ParseFloats(fa.child_value(), src.data, declared);
        if (acc) {
            src.stride = std::max(1, acc.attribute("stride").as_int(1));
            src.offset = std::max(0, acc.attribute("offset").as_int(0));
            src.count = acc.attribute("count").as_ullong(0);
        }
        if (!src.count) src.count = src.data.size() / (size_t)src.stride;
        return &sources.emplace(id, std::move(src)).first->second;
    }

    // ------------------------------------------------------------------------------------------
    // Materials
    // ------------------------------------------------------------------------------------------

    static xml_node FindParam(xml_node scope, const char* sid) {
        for (xml_node np : scope.children("newparam"))
            if (strcmp(np.attribute("sid").value(), sid) == 0) return np;
        return xml_node();
    }

    std::string ImagePath(xml_node image) {
        xml_node init = image.child("init_from");
        if (!init) return std::string();
        if (xml_node ref = init.child("ref")) return ref.child_value();  // COLLADA 1.5
        return init.child_value();
    }

    int ResolveTexture(xml_node effect, xml_node profile, const char* texAttr) {
        if (!texAttr || !*texAttr) return -1;
        xml_node image;
        // 1.4: sampler2D newparam -> source (surface sid) -> surface init_from (image id)
        xml_node sampler = FindParam(profile, texAttr);
        if (!sampler) sampler = FindParam(effect, texAttr);
        if (sampler) {
            xml_node s2 = sampler.child("sampler2D");
            if (xml_node inst = s2.child("instance_image")) image = ById(UrlId(inst.attribute("url").value()));  // 1.5
            if (!image) {
                std::string surfSid = s2.child("source").child_value();
                xml_node surf = FindParam(profile, surfSid.c_str());
                if (!surf) surf = FindParam(effect, surfSid.c_str());
                if (surf) image = ById(surf.child("surface").child("init_from").child_value());
            }
        }
        if (!image) image = ById(texAttr);  // many exporters reference the image id directly
        if (!image || strcmp(image.name(), "image") != 0) return -1;
        std::string path = UriDecode(ImagePath(image));
        if (path.empty()) return -1;
        m.numTextures++;
        int r = tex.Load("dae:" + path, nullptr, 0, {path});
        if (r >= 0) m.numTexturesFound++;
        return r;
    }

    int MaterialFor(const std::string& matId) {
        if (matId.empty()) return 0;
        auto it = materialCache.find(matId);
        if (it != materialCache.end()) return it->second;
        Material out;
        xml_node mat = ById(matId);
        xml_node effect = mat ? ById(UrlId(mat.child("instance_effect").attribute("url").value())) : xml_node();
        if (effect) {
            xml_node profile = effect.child("profile_COMMON");
            xml_node tech = profile.child("technique");
            xml_node shade;
            for (const char* t : {"phong", "blinn", "lambert", "constant"})
                if ((shade = tech.child(t))) break;
            xml_node diffuse = shade.child("diffuse");
            if (!diffuse && shade && strcmp(shade.name(), "constant") == 0) diffuse = shade.child("emission");
            if (xml_node c = diffuse.child("color")) {
                ParseFloats(c.child_value(), ftmp, 4);
                if (ftmp.size() >= 3) {
                    out.r = std::sqrt(std::max(0.0f, std::min(1.0f, ftmp[0])));
                    out.g = std::sqrt(std::max(0.0f, std::min(1.0f, ftmp[1])));
                    out.b = std::sqrt(std::max(0.0f, std::min(1.0f, ftmp[2])));
                }
            }
            if (xml_node t = diffuse.child("texture")) {
                out.texture = ResolveTexture(effect, profile, t.attribute("texture").value());
                if (out.texture >= 0 && shade.child("transparent").child("texture") && m.textures[out.texture].hasAlpha)
                    out.alphaTest = true;
            }
            float lum = 0.3f * out.r + 0.59f * out.g + 0.11f * out.b;
            if (out.texture < 0 && lum < 0.03f) { Material def; out.r = def.r; out.g = def.g; out.b = def.b; }
        }
        int idx = (int)m.materials.size();
        if (idx >= 65535) idx = 0; else m.materials.push_back(out);
        materialCache[matId] = idx;
        return idx;
    }

    // ------------------------------------------------------------------------------------------
    // Geometry
    // ------------------------------------------------------------------------------------------

    void EmitGeometry(xml_node geom, const Mat4& world, const std::unordered_map<std::string, std::string>& symbolToMat) {
        xml_node mesh = geom.child("mesh");
        if (!mesh) { unsupported++; return; }
        geometries++;
        // <vertices> inputs (usually just POSITION)
        std::vector<Input> vertInputs;
        xml_node vertices = mesh.child("vertices");
        for (xml_node in : vertices.children("input")) {
            Input i;
            i.semantic = in.attribute("semantic").value();
            i.src = GetSource(UrlId(in.attribute("source").value()));
            if (i.src) vertInputs.push_back(i);
        }
        std::string verticesId = vertices.attribute("id").value();

        std::vector<Corner> corners;
        std::vector<uint16_t> triMat;
        bool anyNormals = true, anyUV = false;

        for (xml_node prim : mesh.children()) {
            std::string kind = prim.name();
            if (kind != "triangles" && kind != "polylist" && kind != "polygons" && kind != "tristrips" && kind != "trifans") continue;
            // Inputs
            const Source *pos = nullptr, *nrm = nullptr, *uv = nullptr;
            int posOff = -1, nrmOff = -1, uvOff = -1, uvSet = 1 << 30, maxOff = 0;
            for (xml_node in : prim.children("input")) {
                std::string sem = in.attribute("semantic").value();
                int off = in.attribute("offset").as_int(0);
                maxOff = std::max(maxOff, off);
                std::string src = UrlId(in.attribute("source").value());
                if (sem == "VERTEX" || src == verticesId) {
                    for (const Input& vi : vertInputs) {
                        if (vi.semantic == "POSITION") { pos = vi.src; posOff = off; }
                        else if (vi.semantic == "NORMAL" && !nrm) { nrm = vi.src; nrmOff = off; }
                        else if (vi.semantic == "TEXCOORD" && !uv) { uv = vi.src; uvOff = off; }
                    }
                } else if (sem == "NORMAL" && !nrm) {
                    nrm = GetSource(src); nrmOff = off;
                } else if (sem == "TEXCOORD") {
                    int set = in.attribute("set").as_int(0);
                    if (set < uvSet) { const Source* s = GetSource(src); if (s) { uv = s; uvOff = off; uvSet = set; } }
                }
            }
            if (!pos) continue;
            int stride = maxOff + 1;
            std::string sym = prim.attribute("material").value();
            auto sm = symbolToMat.find(sym);
            int mat = MaterialFor(sm != symbolToMat.end() ? sm->second : sym);
            if (!nrm) anyNormals = false;
            if (uv) anyUV = true;

            auto corner = [&](const int* idx, Corner& c) -> bool {
                for (int k = 0; k < 3; k++) if (!pos->Get((size_t)idx[posOff], k, c.p[k])) return false;
                if (nrm && nrmOff >= 0) {
                    for (int k = 0; k < 3; k++) if (!nrm->Get((size_t)idx[nrmOff], k, c.n[k])) c.n[k] = 0;
                } else {
                    c.n[0] = c.n[1] = c.n[2] = 0;
                }
                c.t[0] = c.t[1] = 0;
                if (uv && uvOff >= 0) { uv->Get((size_t)idx[uvOff], 0, c.t[0]); uv->Get((size_t)idx[uvOff], 1, c.t[1]); }
                c.c[0] = c.c[1] = c.c[2] = c.c[3] = 1;
                return true;
            };
            auto addTri = [&](const int* a, const int* b, const int* c) {
                Corner ca, cb, cc;
                if (!corner(a, ca) || !corner(b, cb) || !corner(c, cc)) return;
                corners.push_back(ca); corners.push_back(cb); corners.push_back(cc);
                triMat.push_back((uint16_t)mat);
            };
            std::vector<double> polyPts;
            std::vector<int> polyTris;
            auto addPolygon = [&](const int* first, int nverts) {
                if (nverts == 3) { addTri(first, first + stride, first + 2 * stride); return; }
                polyPts.assign((size_t)nverts * 3, 0.0);
                for (int k = 0; k < nverts; k++)
                    for (int c = 0; c < 3; c++) {
                        float f = 0;
                        pos->Get((size_t)first[k * stride + posOff], c, f);
                        polyPts[k * 3 + c] = f;
                    }
                TriangulatePolygon(polyPts, polyTris);
                for (size_t t = 0; t + 2 < polyTris.size(); t += 3)
                    addTri(first + polyTris[t] * stride, first + polyTris[t + 1] * stride, first + polyTris[t + 2] * stride);
            };
            auto addStrip = [&](const int* first, int nverts) {
                for (int k = 0; k + 2 < nverts; k++) {
                    const int *a = first + k * stride, *b = first + (k + 1) * stride, *c = first + (k + 2) * stride;
                    if (k & 1) std::swap(a, b);
                    addTri(a, b, c);
                }
            };
            auto validIndices = [&](const std::vector<int>& v) {
                for (int x : v) if (x < 0) return false;
                return true;
            };

            if (kind == "triangles") {
                ParseInts(prim.child("p").child_value(), itmp);
                if (!validIndices(itmp)) continue;
                size_t n = itmp.size() / (size_t)(stride * 3);
                for (size_t t = 0; t < n; t++) {
                    const int* b = &itmp[t * stride * 3];
                    addTri(b, b + stride, b + 2 * stride);
                }
            } else if (kind == "polylist") {
                ParseInts(prim.child("vcount").child_value(), vcount);
                ParseInts(prim.child("p").child_value(), itmp);
                if (!validIndices(itmp)) continue;
                size_t at = 0;
                for (int vc : vcount) {
                    if (vc < 0 || at + (size_t)vc * stride > itmp.size()) break;
                    if (vc >= 3) addPolygon(&itmp[at], vc);
                    at += (size_t)vc * stride;
                }
            } else {
                // <polygons> / <tristrips> / <trifans>: one <p> per polygon / strip / fan
                auto handle = [&](xml_node p) {
                    ParseInts(p.child_value(), itmp);
                    if (!validIndices(itmp)) return;
                    int nverts = (int)(itmp.size() / (size_t)stride);
                    if (nverts < 3) return;
                    if (kind == "tristrips") addStrip(itmp.data(), nverts);
                    else addPolygon(itmp.data(), nverts);
                };
                for (xml_node p : prim.children("p")) handle(p);
                for (xml_node ph : prim.children("ph")) handle(ph.child("p"));  // polygon with holes: outer ring
            }
            if (m.triCount() + corners.size() / 3 > kMaxTriangles) break;
        }
        if (corners.empty()) return;
        if (!AppendSoup(m, corners, triMat, world.m, anyNormals, anyUV)) truncated = true;
    }

    // Resolves a controller (skin / morph, possibly chained) to its base geometry.
    xml_node ControllerGeometry(xml_node ctrl, Mat4* bindShape, int depth = 0) {
        if (!ctrl || depth > 8) return xml_node();
        if (xml_node skin = ctrl.child("skin")) {
            if (xml_node bsm = skin.child("bind_shape_matrix")) {
                ParseFloats(bsm.child_value(), ftmp, 16);
                if (ftmp.size() >= 16) {
                    Mat4 b;
                    for (int r = 0; r < 4; r++)
                        for (int c = 0; c < 4; c++) b.m[c * 4 + r] = ftmp[r * 4 + c];  // row-major in the file
                    *bindShape = *bindShape * b;
                }
            }
            xml_node src = ById(UrlId(skin.attribute("source").value()));
            if (src && strcmp(src.name(), "controller") == 0) return ControllerGeometry(src, bindShape, depth + 1);
            return src;
        }
        if (xml_node morph = ctrl.child("morph")) {
            xml_node src = ById(UrlId(morph.attribute("source").value()));
            if (src && strcmp(src.name(), "controller") == 0) return ControllerGeometry(src, bindShape, depth + 1);
            return src;
        }
        return xml_node();
    }

    static std::unordered_map<std::string, std::string> BindMaterials(xml_node inst) {
        std::unordered_map<std::string, std::string> map;
        for (xml_node im : inst.child("bind_material").child("technique_common").children("instance_material"))
            map[im.attribute("symbol").value()] = UrlId(im.attribute("target").value());
        return map;
    }

    Mat4 LocalTransform(xml_node node) {
        Mat4 r = Mat4::Identity();
        for (xml_node t : node.children()) {
            std::string n = t.name();
            if (n != "matrix" && n != "translate" && n != "rotate" && n != "scale") continue;
            ParseFloats(t.child_value(), ftmp, 16);
            Mat4 x = Mat4::Identity();
            if (n == "matrix" && ftmp.size() >= 16) {
                for (int rr = 0; rr < 4; rr++)
                    for (int c = 0; c < 4; c++) x.m[c * 4 + rr] = ftmp[rr * 4 + c];
            } else if (n == "translate" && ftmp.size() >= 3) {
                x.m[12] = ftmp[0]; x.m[13] = ftmp[1]; x.m[14] = ftmp[2];
            } else if (n == "scale" && ftmp.size() >= 3) {
                x.m[0] = ftmp[0]; x.m[5] = ftmp[1]; x.m[10] = ftmp[2];
            } else if (n == "rotate" && ftmp.size() >= 4) {
                double ax = ftmp[0], ay = ftmp[1], az = ftmp[2], a = ftmp[3] * 3.14159265358979 / 180.0;
                double l = std::sqrt(ax * ax + ay * ay + az * az);
                if (l < 1e-12) continue;
                ax /= l; ay /= l; az /= l;
                double c = std::cos(a), s = std::sin(a), t1 = 1 - c;
                x.m[0] = t1 * ax * ax + c;      x.m[4] = t1 * ax * ay - s * az; x.m[8] = t1 * ax * az + s * ay;
                x.m[1] = t1 * ax * ay + s * az; x.m[5] = t1 * ay * ay + c;      x.m[9] = t1 * ay * az - s * ax;
                x.m[2] = t1 * ax * az - s * ay; x.m[6] = t1 * ay * az + s * ax; x.m[10] = t1 * az * az + c;
            } else {
                continue;
            }
            r = r * x;
        }
        return r;
    }

    void VisitNode(xml_node node, const Mat4& parent, int depth) {
        if (!node || depth > 1000 || truncated || instances > 200000) return;
        if (strcmp(node.attribute("type").value(), "JOINT") == 0) m.numBones++;
        Mat4 world = parent * LocalTransform(node);
        for (xml_node c : node.children()) {
            std::string n = c.name();
            if (n == "node") {
                VisitNode(c, world, depth + 1);
            } else if (n == "instance_node") {
                instances++;
                VisitNode(ById(UrlId(c.attribute("url").value())), world, depth + 1);
            } else if (n == "instance_geometry") {
                instances++;
                xml_node g = ById(UrlId(c.attribute("url").value()));
                if (g) EmitGeometry(g, world, BindMaterials(c));
            } else if (n == "instance_controller") {
                instances++;
                Mat4 bsm = Mat4::Identity();
                xml_node g = ControllerGeometry(ById(UrlId(c.attribute("url").value())), &bsm);
                if (g) EmitGeometry(g, world * bsm, BindMaterials(c));
            }
        }
    }
};

}  // namespace

bool LoadCollada(const uint8_t* data, size_t size, const LoadOptions& opt, Model& m, std::string& err) {
    pugi::xml_document doc;
    pugi::xml_parse_result pr = doc.load_buffer(data, size, pugi::parse_default, pugi::encoding_auto);
    if (!pr) {
        err = std::string("Could not parse the COLLADA file: ") + pr.description();
        return false;
    }
    xml_node root = doc.child("COLLADA");
    if (!root) { err = "Not a COLLADA document."; return false; }

    Dae d(opt, m);
    d.IndexIds(root);
    m.format = std::string("COLLADA ") + (root.attribute("version").value()[0] ? root.attribute("version").value() : "");
    xml_node asset = root.child("asset");
    for (xml_node c : asset.children("contributor")) {
        std::string tool = c.child("authoring_tool").child_value();
        if (!tool.empty()) { m.creator = tool; break; }
    }
    if (m.creator.size() > 60) m.creator = m.creator.substr(0, 60) + "...";

    // Root transform: units to metres and the file's up axis to +Y
    double meter = asset.child("unit").attribute("meter").as_double(1.0);
    if (!(meter > 0) || !std::isfinite(meter)) meter = 1.0;
    std::string up = asset.child("up_axis").child_value();
    Mat4 rootM = Mat4::Identity();
    if (up == "Z_UP") {  // (x, y, z) -> (x, z, -y)
        rootM.m[5] = 0; rootM.m[9] = 1; rootM.m[6] = -1; rootM.m[10] = 0;
    } else if (up == "X_UP") {  // (x, y, z) -> (-y, x, z)
        rootM.m[0] = 0; rootM.m[4] = -1; rootM.m[1] = 1; rootM.m[5] = 0;
    }
    for (int i = 0; i < 12; i++) rootM.m[i] *= meter;
    m.unitScale = 1.0f;

    m.materials.clear();
    m.materials.push_back(Material());
    m.numMaterials = 0;
    for (xml_node lm : root.children("library_materials")) for (xml_node mm : lm.children("material")) { (void)mm; m.numMaterials++; }
    for (xml_node la : root.children("library_animations")) if (la.child("animation")) { m.numAnims = 1; break; }
    size_t clips = 0;
    for (xml_node lc : root.children("library_animation_clips")) for (xml_node c : lc.children("animation_clip")) { (void)c; clips++; }
    if (clips) m.numAnims = clips;

    // Scene: <scene><instance_visual_scene url=...>, else the first visual scene
    xml_node vs = d.ById(UrlId(root.child("scene").child("instance_visual_scene").attribute("url").value()));
    if (!vs) vs = root.child("library_visual_scenes").child("visual_scene");
    if (vs) {
        for (xml_node n : vs.children("node")) d.VisitNode(n, rootM, 0);
    }
    if (m.idx.empty()) {
        // No usable scene graph: show every geometry once, untransformed.
        for (xml_node lg : root.children("library_geometries"))
            for (xml_node g : lg.children("geometry")) d.EmitGeometry(g, rootM, {});
    }
    m.numMeshes = d.geometries;
    m.numSourceVerts = m.pos.size();
    if (m.idx.empty()) {
        err = d.unsupported ? "This COLLADA file only contains unsupported geometry types (splines/convex meshes)."
                            : "This COLLADA file contains no mesh geometry.";
        return false;
    }
    return true;
}
