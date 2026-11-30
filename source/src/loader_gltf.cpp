// 3D Model Preview - glTF 2.0 (.gltf / .glb) loader built on cgltf.
#include "model_internal.h"

#include <algorithm>
#include <cstring>
#include <set>

#define CGLTF_IMPLEMENTATION
#include "thirdparty/cgltf.h"

namespace {

// File reads go through our UTF-8 aware reader (cgltf's default uses fopen, which fails on non-ASCII
// Windows paths).
cgltf_result ReadFileCb(const cgltf_memory_options*, const cgltf_file_options*, const char* path, cgltf_size* size, void** data) {
    std::vector<uint8_t> bytes;
    if (!path || !ReadWholeFile(UriDecode(path), bytes, (size_t)2 << 30) || bytes.empty()) return cgltf_result_file_not_found;
    void* p = malloc(bytes.size());
    if (!p) return cgltf_result_out_of_memory;
    memcpy(p, bytes.data(), bytes.size());
    *size = bytes.size();
    *data = p;
    return cgltf_result_success;
}
void ReleaseFileCb(const cgltf_memory_options*, const cgltf_file_options*, void* data, cgltf_size) { free(data); }

std::vector<uint8_t> Base64Decode(const char* s, size_t n) {
    static int8_t table[256];
    static bool init = false;
    if (!init) {
        memset(table, -1, sizeof(table));
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; i++) table[(uint8_t)a[i]] = (int8_t)i;
        table[(uint8_t)'-'] = 62;
        table[(uint8_t)'_'] = 63;
        init = true;
    }
    std::vector<uint8_t> out;
    out.reserve(n * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int8_t v = table[(uint8_t)s[i]];
        if (v < 0) continue;  // skips '=', whitespace
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)(acc >> bits));
        }
    }
    return out;
}

bool HasExtension(char** list, cgltf_size count, const char* name) {
    for (cgltf_size i = 0; i < count; i++)
        if (list[i] && strcmp(list[i], name) == 0) return true;
    return false;
}

struct Ctx {
    const LoadOptions& opt;
    Model& m;
    cgltf_data* data;
    TextureLoader tex;
    std::vector<int> matMap;  // cgltf material index -> our material index
    std::set<const cgltf_skin*> skinsUsed;
    size_t dracoPrims = 0, skippedPrims = 0, meshes = 0;
    bool truncated = false;
    std::vector<uint8_t> decoded;  // scratch for data: URI images

    Ctx(const LoadOptions& o, Model& model, cgltf_data* d) : opt(o), m(model), data(d), tex(o, model) {}

    int TextureIndex(const cgltf_texture* t) {
        if (!t) return -1;
        const cgltf_image* img = t->image;
        if (!img) img = t->webp_image;  // will fail to decode, but try
        if (!img) return -1;
        std::string key = "gltf-image-" + std::to_string((size_t)(img - data->images));
        if (img->buffer_view && img->buffer_view->buffer && img->buffer_view->buffer->data) {
            const cgltf_buffer_view* bv = img->buffer_view;
            if (bv->offset + bv->size > bv->buffer->size) return -1;
            return tex.Load(key, (const uint8_t*)bv->buffer->data + bv->offset, bv->size, {});
        }
        if (img->uri) {
            if (strncmp(img->uri, "data:", 5) == 0) {
                const char* comma = strchr(img->uri, ',');
                if (!comma) return -1;
                std::vector<uint8_t> bytes = Base64Decode(comma + 1, strlen(comma + 1));
                return tex.Load(key, bytes.data(), bytes.size(), {});
            }
            return tex.Load(key, nullptr, 0, {UriDecode(img->uri)});
        }
        return -1;
    }

    int MaterialIndex(const cgltf_material* mat, int* uvSet, const cgltf_texture_transform** xf) {
        *uvSet = 0;
        *xf = nullptr;
        if (!mat) return 0;
        size_t mi = (size_t)(mat - data->materials);
        const cgltf_texture_view* tv = nullptr;
        if (mat->has_pbr_metallic_roughness) tv = &mat->pbr_metallic_roughness.base_color_texture;
        else if (mat->has_pbr_specular_glossiness) tv = &mat->pbr_specular_glossiness.diffuse_texture;
        if (tv && tv->texture) {
            *uvSet = tv->texcoord;
            if (tv->has_transform) {
                *xf = &tv->transform;
                if (tv->transform.has_texcoord) *uvSet = tv->transform.texcoord;
            }
        }
        if (mi < matMap.size() && matMap[mi] >= 0) return matMap[mi];

        Material out;
        const float* f = nullptr;
        if (mat->has_pbr_metallic_roughness) f = mat->pbr_metallic_roughness.base_color_factor;
        else if (mat->has_pbr_specular_glossiness) f = mat->pbr_specular_glossiness.diffuse_factor;
        if (f) {
            // glTF factors are linear; materials store sRGB-ish values for display.
            out.r = std::sqrt(std::max(0.0f, std::min(1.0f, f[0])));
            out.g = std::sqrt(std::max(0.0f, std::min(1.0f, f[1])));
            out.b = std::sqrt(std::max(0.0f, std::min(1.0f, f[2])));
        }
        if (tv && tv->texture) {
            m.numTextures++;
            out.texture = TextureIndex(tv->texture);
            if (out.texture >= 0) {
                m.numTexturesFound++;
                if (mat->alpha_mode == cgltf_alpha_mode_mask && m.textures[out.texture].hasAlpha) out.alphaTest = true;
            }
        }
        int idx = (int)m.materials.size();
        if (idx >= 65535) return 0;
        m.materials.push_back(out);
        if (mi < matMap.size()) matMap[mi] = idx;
        return idx;
    }

    static void ApplyUvTransform(const cgltf_texture_transform* xf, float& u, float& v) {
        if (!xf) return;
        // KHR_texture_transform: uv' = T * R * S * uv
        float su = u * xf->scale[0], sv = v * xf->scale[1];
        float c = std::cos(xf->rotation), s = std::sin(xf->rotation);
        float ru = c * su + s * sv, rv = -s * su + c * sv;
        u = ru + xf->offset[0];
        v = rv + xf->offset[1];
    }

    void AddPrimitive(const cgltf_primitive& prim, const float* world, const cgltf_skin* skin) {
        if (truncated) return;
        if (prim.has_draco_mesh_compression) { dracoPrims++; return; }
        if (prim.type != cgltf_primitive_type_triangles && prim.type != cgltf_primitive_type_triangle_strip &&
            prim.type != cgltf_primitive_type_triangle_fan) {
            skippedPrims++;
            return;
        }
        const cgltf_accessor *pos = nullptr, *nrm = nullptr, *joints = nullptr, *weights = nullptr, *color = nullptr;
        const cgltf_accessor* uvs[4] = {nullptr, nullptr, nullptr, nullptr};
        for (cgltf_size i = 0; i < prim.attributes_count; i++) {
            const cgltf_attribute& a = prim.attributes[i];
            switch (a.type) {
                case cgltf_attribute_type_position: if (a.index == 0) pos = a.data; break;
                case cgltf_attribute_type_normal: if (a.index == 0) nrm = a.data; break;
                case cgltf_attribute_type_texcoord: if (a.index >= 0 && a.index < 4) uvs[a.index] = a.data; break;
                case cgltf_attribute_type_joints: if (a.index == 0) joints = a.data; break;
                case cgltf_attribute_type_weights: if (a.index == 0) weights = a.data; break;
                case cgltf_attribute_type_color: if (a.index == 0) color = a.data; break;
                default: break;
            }
        }
        if (!pos || pos->count == 0 || !pos->buffer_view) { skippedPrims++; return; }
        if (nrm && (nrm->count != pos->count || !nrm->buffer_view)) nrm = nullptr;
        if (color && (color->count != pos->count || !color->buffer_view)) color = nullptr;

        int uvSet = 0;
        const cgltf_texture_transform* xf = nullptr;
        int matIdx = MaterialIndex(prim.material, &uvSet, &xf);
        const cgltf_accessor* uv = (uvSet >= 0 && uvSet < 4) ? uvs[uvSet] : nullptr;
        if (!uv) uv = uvs[0];
        if (uv && (uv->count != pos->count || !uv->buffer_view)) uv = nullptr;

        // Per-vertex data
        size_t nv = pos->count;
        std::vector<Corner> verts(nv);
        for (size_t i = 0; i < nv; i++) {
            Corner& c = verts[i];
            cgltf_accessor_read_float(pos, i, c.p, 3);
            if (nrm) cgltf_accessor_read_float(nrm, i, c.n, 3); else c.n[0] = c.n[1] = c.n[2] = 0;
            c.t[0] = c.t[1] = 0;
            if (uv) {
                cgltf_accessor_read_float(uv, i, c.t, 2);
                ApplyUvTransform(xf, c.t[0], c.t[1]);
                c.t[1] = 1.0f - c.t[1];  // glTF UV origin is top-left; the renderer expects bottom-left
            }
            c.c[0] = c.c[1] = c.c[2] = c.c[3] = 1;
            if (color) {
                float tmp[4] = {1, 1, 1, 1};
                cgltf_accessor_read_float(color, i, tmp, cgltf_num_components(color->type) >= 4 ? 4 : 3);
                c.c[0] = tmp[0]; c.c[1] = tmp[1]; c.c[2] = tmp[2];
            }
        }

        // Skinning (rest pose): v' = sum_k w_k * (world(joint_k) * inverseBind_k) * v
        bool skinned = false;
        if (skin && joints && weights && joints->count == nv && weights->count == nv && skin->joints_count > 0) {
            std::vector<float> jm(skin->joints_count * 16);
            for (cgltf_size j = 0; j < skin->joints_count; j++) {
                float w[16], ib[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                cgltf_node_transform_world(skin->joints[j], w);
                if (skin->inverse_bind_matrices) cgltf_accessor_read_float(skin->inverse_bind_matrices, j, ib, 16);
                float* o = &jm[j * 16];
                for (int col = 0; col < 4; col++)
                    for (int row = 0; row < 4; row++) {
                        float s = 0;
                        for (int k = 0; k < 4; k++) s += w[k * 4 + row] * ib[col * 4 + k];
                        o[col * 4 + row] = s;
                    }
            }
            for (size_t i = 0; i < nv; i++) {
                cgltf_uint ji[4] = {0, 0, 0, 0};
                float wi[4] = {0, 0, 0, 0};
                cgltf_accessor_read_uint(joints, i, ji, 4);
                cgltf_accessor_read_float(weights, i, wi, 4);
                float M[16] = {0};
                float wsum = 0;
                for (int k = 0; k < 4; k++) {
                    if (wi[k] <= 0 || ji[k] >= skin->joints_count) continue;
                    const float* J = &jm[ji[k] * 16];
                    for (int e = 0; e < 16; e++) M[e] += wi[k] * J[e];
                    wsum += wi[k];
                }
                if (wsum <= 1e-6f) continue;
                for (int e = 0; e < 16; e++) M[e] /= wsum;
                Corner& c = verts[i];
                float x = c.p[0], y = c.p[1], z = c.p[2];
                c.p[0] = M[0] * x + M[4] * y + M[8] * z + M[12];
                c.p[1] = M[1] * x + M[5] * y + M[9] * z + M[13];
                c.p[2] = M[2] * x + M[6] * y + M[10] * z + M[14];
                if (nrm) {
                    float nx = c.n[0], ny = c.n[1], nz = c.n[2];
                    float ox = M[0] * nx + M[4] * ny + M[8] * nz, oy = M[1] * nx + M[5] * ny + M[9] * nz, oz = M[2] * nx + M[6] * ny + M[10] * nz;
                    float l = std::sqrt(ox * ox + oy * oy + oz * oz);
                    if (l > 1e-20f) { c.n[0] = ox / l; c.n[1] = oy / l; c.n[2] = oz / l; }
                }
            }
            skinned = true;
            skinsUsed.insert(skin);
        }

        // Triangle list
        std::vector<uint32_t> ix;
        size_t ni = prim.indices ? prim.indices->count : nv;
        auto index = [&](size_t i) -> uint32_t { return prim.indices ? (uint32_t)cgltf_accessor_read_index(prim.indices, i) : (uint32_t)i; };
        if (prim.type == cgltf_primitive_type_triangles) {
            for (size_t i = 0; i + 2 < ni; i += 3) { ix.push_back(index(i)); ix.push_back(index(i + 1)); ix.push_back(index(i + 2)); }
        } else if (prim.type == cgltf_primitive_type_triangle_strip) {
            for (size_t i = 0; i + 2 < ni; i++) {
                uint32_t a = index(i), b = index(i + 1), c = index(i + 2);
                if (i & 1) std::swap(a, b);
                ix.push_back(a); ix.push_back(b); ix.push_back(c);
            }
        } else {
            for (size_t i = 1; i + 1 < ni; i++) { ix.push_back(index(0)); ix.push_back(index(i)); ix.push_back(index(i + 1)); }
        }
        std::vector<Corner> corners;
        corners.reserve(ix.size());
        for (size_t i = 0; i + 2 < ix.size(); i += 3) {
            if (ix[i] >= nv || ix[i + 1] >= nv || ix[i + 2] >= nv) continue;
            corners.push_back(verts[ix[i]]);
            corners.push_back(verts[ix[i + 1]]);
            corners.push_back(verts[ix[i + 2]]);
        }
        std::vector<uint16_t> tm(corners.size() / 3, (uint16_t)matIdx);
        double W[16];
        for (int e = 0; e < 16; e++) W[e] = world[e];
        // Skinned meshes are placed by their joints; the mesh node's own transform is ignored (glTF spec).
        if (!AppendSoup(m, corners, tm, skinned ? nullptr : W, nrm != nullptr, uv != nullptr, color != nullptr)) truncated = true;
    }

    void VisitNode(const cgltf_node* node, int depth, std::set<const cgltf_node*>& visited) {
        if (!node || depth > 256 || truncated || !visited.insert(node).second) return;
        if (node->mesh) {
            meshes++;
            float world[16];
            cgltf_node_transform_world(node, world);
            for (cgltf_size p = 0; p < node->mesh->primitives_count; p++) AddPrimitive(node->mesh->primitives[p], world, node->skin);
        }
        for (cgltf_size c = 0; c < node->children_count; c++) VisitNode(node->children[c], depth + 1, visited);
    }
};

}  // namespace

bool LoadGltf(const uint8_t* bytes, size_t size, const LoadOptions& opt, Model& m, std::string& err) {
    cgltf_options o = {};
    o.file.read = ReadFileCb;
    o.file.release = ReleaseFileCb;
    cgltf_data* data = nullptr;
    cgltf_result r = cgltf_parse(&o, bytes, size, &data);
    if (r != cgltf_result_success || !data) {
        // Sniff for glTF 1.0, which cgltf (and most tools today) do not support.
        std::string head((const char*)bytes, std::min<size_t>(size, 4096));
        if (head.find("\"version\"") != std::string::npos && head.find("\"1.0\"") != std::string::npos)
            err = "This is a glTF 1.0 file; only glTF 2.0 is supported.";
        else
            err = "Could not parse the glTF file (error " + std::to_string((int)r) + ").";
        return false;
    }
    struct Free { cgltf_data* d; ~Free() { cgltf_free(d); } } guard{data};

    bool glb = size >= 4 && memcmp(bytes, "glTF", 4) == 0;
    m.format = glb ? "glTF 2.0 binary (GLB)" : "glTF 2.0";
    m.unitScale = 1.0f;
    if (data->asset.generator) {
        m.creator = data->asset.generator;
        if (m.creator.size() > 60) m.creator = m.creator.substr(0, 60) + "...";
    }
    m.numAnims = data->animations_count;
    m.numMaterials = data->materials_count;

    if (HasExtension(data->extensions_required, data->extensions_required_count, "EXT_meshopt_compression")) {
        err = "This file uses meshoptimizer compression (EXT_meshopt_compression), which isn't supported.";
        return false;
    }

    // External buffers (.bin) are resolved relative to the file; data: URIs and GLB chunks need no path.
    std::string basePath = opt.path.empty() ? std::string("model.gltf") : opt.path;
    r = cgltf_load_buffers(&o, data, basePath.c_str());
    if (r != cgltf_result_success) {
        if (opt.path.empty())
            err = "This .gltf references external .bin files, which can't be located from here.";
        else
            err = "A buffer referenced by this .gltf could not be loaded (missing .bin file?).";
        return false;
    }
    if (cgltf_validate(data) != cgltf_result_success) {
        err = "The glTF file is malformed (failed validation).";
        return false;
    }

    m.materials.clear();
    m.materials.push_back(Material());
    Ctx ctx(opt, m, data);
    ctx.matMap.assign(data->materials_count, -1);

    std::set<const cgltf_node*> visited;
    const cgltf_scene* scene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
    if (scene) {
        for (cgltf_size i = 0; i < scene->nodes_count; i++) ctx.VisitNode(scene->nodes[i], 0, visited);
    }
    if (m.idx.empty()) {
        // No scene, or an empty one: draw every root node.
        for (cgltf_size i = 0; i < data->nodes_count; i++)
            if (!data->nodes[i].parent) ctx.VisitNode(&data->nodes[i], 0, visited);
    }
    if (m.idx.empty() && data->nodes_count == 0) {
        // Meshes without any nodes
        float I[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        for (cgltf_size i = 0; i < data->meshes_count; i++)
            for (cgltf_size p = 0; p < data->meshes[i].primitives_count; p++) ctx.AddPrimitive(data->meshes[i].primitives[p], I, nullptr);
    }
    m.numMeshes = ctx.meshes;
    for (const cgltf_skin* s : ctx.skinsUsed) m.numBones += s->joints_count;
    if (!m.numBones)
        for (cgltf_size i = 0; i < data->skins_count; i++) m.numBones = std::max<size_t>(m.numBones, data->skins[i].joints_count);
    m.numSourceVerts = m.pos.size();

    if (m.idx.empty()) {
        if (ctx.dracoPrims) err = "This file uses Draco mesh compression (KHR_draco_mesh_compression), which isn't supported.";
        else if (data->meshes_count == 0) err = "This glTF file contains no meshes.";
        else err = "This glTF file contains no triangle geometry.";
        return false;
    }
    if (ctx.dracoPrims) m.format += " (some Draco meshes skipped)";
    return true;
}
