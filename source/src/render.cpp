// 3D Model Preview for Windows Explorer - CPU renderer.
//
// Visibility-buffer rasterizer: pass 1 rasterizes depth + triangle id (multithreaded by screen
// bands, fixed-point edge functions with a top-left fill rule), pass 2 shades every pixel once by
// intersecting the pixel ray with its triangle (exact, perspective-correct attributes).
#include "render.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace {

struct V3 { float x, y, z; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Norm(V3 a) { float l = Len(a); return l > 1e-30f ? a * (1.0f / l) : V3{0, 1, 0}; }
inline V3 FromVec(const Vec3& v) { return {v.x, v.y, v.z}; }

const uint32_t kEmpty = 0xFFFFFFFFu;

int ThreadCount(int requested) {
    if (requested > 0) return std::min(requested, 64);
    unsigned n = std::thread::hardware_concurrency();
    if (n == 0) n = 4;
    return (int)std::min(16u, n);
}

template <class F>
void RunThreads(int threads, F&& f) {
    if (threads <= 1) { f(0); return; }
    std::vector<std::thread> pool;
    int started = 1;
    try {
        for (int i = 1; i < threads; i++) { pool.emplace_back(f, i); started++; }
    } catch (...) {
    }
    f(0);
    for (auto& t : pool) t.join();
    // If some threads failed to start, do their work here (work is partitioned by index).
    for (int i = started; i < threads; i++) f(i);
}

struct View {
    V3 eye, r, u, f;
    float focal, cx, cy, nearZ, guard;
    int W, H;
};

View MakeView(const Camera& cam, int W, int H) {
    View v;
    float cp = std::cos(cam.pitch), sp = std::sin(cam.pitch);
    V3 dir{cp * std::sin(cam.yaw), sp, cp * std::cos(cam.yaw)};
    v.eye = FromVec(cam.target) + dir * cam.dist;
    v.f = dir * -1.0f;
    v.r = Norm(Cross(v.f, V3{0, 1, 0}));
    v.u = Cross(v.r, v.f);
    v.W = W; v.H = H;
    v.cx = W * 0.5f; v.cy = H * 0.5f;
    v.focal = (std::min(W, H) * 0.5f) / std::tan(cam.fov * 0.5f);
    v.nearZ = std::max(cam.radius * 1e-4f, cam.dist * 1e-4f);
    v.guard = (float)std::max(W, H);
    return v;
}

inline V3 ToView(const View& v, V3 p) {
    V3 d = p - v.eye;
    return {Dot(d, v.r), Dot(d, v.u), Dot(d, v.f)};
}

// Ray through pixel center (hi-res coords) in world space; z component along f is 1.
inline V3 PixelRay(const View& v, float px, float py) {
    float dx = (px - v.cx) / v.focal, dy = -(py - v.cy) / v.focal;
    return v.r * dx + v.u * dy + v.f;
}

struct Hit { float b0, b1, b2, t; bool ok; };

inline Hit RayTri(V3 o, V3 d, V3 p0, V3 p1, V3 p2) {
    V3 e1 = p1 - p0, e2 = p2 - p0;
    V3 pv = Cross(d, e2);
    float det = Dot(e1, pv);
    Hit h{1.0f / 3, 1.0f / 3, 1.0f / 3, 0, false};
    if (std::fabs(det) < 1e-30f) return h;
    float inv = 1.0f / det;
    V3 tv = o - p0;
    float u = Dot(tv, pv) * inv;
    V3 qv = Cross(tv, e1);
    float w = Dot(d, qv) * inv;
    float t = Dot(e2, qv) * inv;
    if (!std::isfinite(u) || !std::isfinite(w)) return h;
    u = std::min(1.0f, std::max(0.0f, u));
    w = std::min(1.0f, std::max(0.0f, w));
    if (u + w > 1.0f) { float s = 1.0f / (u + w); u *= s; w *= s; }
    h.b0 = 1.0f - u - w; h.b1 = u; h.b2 = w; h.t = t; h.ok = true;
    return h;
}

struct RGBA { float r, g, b, a; };

inline uint32_t Texel(const Texture::Level& L, int x, int y) { return L.px[(size_t)y * L.w + x]; }

RGBA SampleTex(const Texture& t, float u, float v, float lod) {
    int li = (int)std::lround(lod);
    li = std::max(0, std::min((int)t.levels.size() - 1, li));
    const Texture::Level& L = t.levels[li];
    if (!std::isfinite(u)) u = 0;
    if (!std::isfinite(v)) v = 0;
    u -= std::floor(u);
    v = 1.0f - v;
    v -= std::floor(v);
    float x = u * L.w - 0.5f, y = v * L.h - 0.5f;
    float fx0 = std::floor(x), fy0 = std::floor(y);
    float fx = x - fx0, fy = y - fy0;
    int x0 = ((int)fx0 % L.w + L.w) % L.w, y0 = ((int)fy0 % L.h + L.h) % L.h;
    int x1 = (x0 + 1) % L.w, y1 = (y0 + 1) % L.h;
    uint32_t p00 = Texel(L, x0, y0), p10 = Texel(L, x1, y0), p01 = Texel(L, x0, y1), p11 = Texel(L, x1, y1);
    float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
    auto ch = [&](int s) {
        return (((p00 >> s) & 255) * w00 + ((p10 >> s) & 255) * w10 + ((p01 >> s) & 255) * w01 + ((p11 >> s) & 255) * w11) * (1.0f / 255.0f);
    };
    return {ch(0), ch(8), ch(16), ch(24)};
}

// Mip level from pixel footprint: z = view depth, cosTheta = |n.v|, uvPerWorld = uv area / world area.
inline float TexLod(const Texture& t, float z, float focal, float cosTheta, float uvPerWorld) {
    float fp = z / focal;
    float texels = fp * fp / std::max(cosTheta, 0.2f) * uvPerWorld * (float)t.levels[0].w * (float)t.levels[0].h;
    if (!(texels > 1e-12f)) return 0;
    return std::max(0.0f, 0.5f * std::log2(texels));
}

struct SV { float x, y, iz; };

struct RasterCtx {
    const Model* m;
    const View* v;
    float* depth;
    uint32_t* id;
    bool textures;
};

// Alpha-tested materials: evaluates the texture alpha for a pixel during rasterization.
bool AlphaPass(const RasterCtx& c, uint32_t tri, int px, int py) {
    const Model& m = *c.m;
    const Material& mat = m.materials[m.triMat[tri]];
    const Texture& tex = m.textures[mat.texture];
    uint32_t i0 = m.idx[tri * 3], i1 = m.idx[tri * 3 + 1], i2 = m.idx[tri * 3 + 2];
    V3 p0 = FromVec(m.pos[i0]), p1 = FromVec(m.pos[i1]), p2 = FromVec(m.pos[i2]);
    V3 d = PixelRay(*c.v, px + 0.5f, py + 0.5f);
    Hit h = RayTri(c.v->eye, d, p0, p1, p2);
    const float* uv = m.uv.data();
    float u = h.b0 * uv[i0 * 2] + h.b1 * uv[i1 * 2] + h.b2 * uv[i2 * 2];
    float w = h.b0 * uv[i0 * 2 + 1] + h.b1 * uv[i1 * 2 + 1] + h.b2 * uv[i2 * 2 + 1];
    return SampleTex(tex, u, w, 0).a >= 0.5f;
}

void RasterTri(const RasterCtx& c, SV a, SV b, SV d, uint32_t tri, int rowStart, int rowEnd, bool alphaTest) {
    const int W = c.v->W;
    int64_t X0 = std::llround(a.x * 16.0), Y0 = std::llround(a.y * 16.0);
    int64_t X1 = std::llround(b.x * 16.0), Y1 = std::llround(b.y * 16.0);
    int64_t X2 = std::llround(d.x * 16.0), Y2 = std::llround(d.y * 16.0);
    int64_t area = (X1 - X0) * (Y2 - Y0) - (Y1 - Y0) * (X2 - X0);
    if (area == 0) return;
    if (area < 0) { std::swap(X1, X2); std::swap(Y1, Y2); std::swap(b, d); area = -area; }

    int64_t minX = std::min(X0, std::min(X1, X2)), maxX = std::max(X0, std::max(X1, X2));
    int64_t minY = std::min(Y0, std::min(Y1, Y2)), maxY = std::max(Y0, std::max(Y1, Y2));
    int x0 = (int)std::max<int64_t>(0, (minX - 8 + 15) >> 4);
    int x1 = (int)std::min<int64_t>(W - 1, (maxX - 8) >> 4);
    int y0 = (int)std::max<int64_t>(rowStart, (minY - 8 + 15) >> 4);
    int y1 = (int)std::min<int64_t>(rowEnd - 1, (maxY - 8) >> 4);
    if (x0 > x1 || y0 > y1) return;

    // Edge functions: w0 opposite v0 (edge v1->v2), w1 (v2->v0), w2 (v0->v1)
    auto bias = [](int64_t ax, int64_t ay, int64_t bx, int64_t by) -> int64_t {
        int64_t dx = bx - ax, dy = by - ay;
        return (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1;
    };
    int64_t A0 = Y1 - Y2, B0 = X2 - X1;
    int64_t A1 = Y2 - Y0, B1 = X0 - X2;
    int64_t A2 = Y0 - Y1, B2 = X1 - X0;
    int64_t bias0 = bias(X1, Y1, X2, Y2), bias1 = bias(X2, Y2, X0, Y0), bias2 = bias(X0, Y0, X1, Y1);
    int64_t Px = (int64_t)x0 * 16 + 8, Py = (int64_t)y0 * 16 + 8;
    int64_t r0 = B0 * (Py - Y1) + A0 * (Px - X1) + bias0;
    int64_t r1 = B1 * (Py - Y2) + A1 * (Px - X2) + bias1;
    int64_t r2 = B2 * (Py - Y0) + A2 * (Px - X0) + bias2;
    const double invA = 1.0 / (double)area;
    const double z0 = a.iz * invA, z1 = b.iz * invA, z2 = d.iz * invA;
    const int64_t sA0 = A0 * 16, sA1 = A1 * 16, sA2 = A2 * 16;
    const int64_t sB0 = B0 * 16, sB1 = B1 * 16, sB2 = B2 * 16;

    for (int y = y0; y <= y1; y++, r0 += sB0, r1 += sB1, r2 += sB2) {
        int64_t w0 = r0, w1 = r1, w2 = r2;
        size_t row = (size_t)y * W;
        for (int x = x0; x <= x1; x++, w0 += sA0, w1 += sA1, w2 += sA2) {
            if ((w0 | w1 | w2) < 0) continue;
            float iz = (float)((double)(w0 - bias0) * z0 + (double)(w1 - bias1) * z1 + (double)(w2 - bias2) * z2);
            size_t p = row + x;
            if (iz > c.depth[p]) {
                if (alphaTest && !AlphaPass(c, tri, x, y)) continue;
                c.depth[p] = iz;
                c.id[p] = tri;
            }
        }
    }
}

// Clip a polygon (view space) against plane n.p >= 0 (with offset), Sutherland-Hodgman.
int ClipPoly(const V3* in, int n, V3* out, float a, float b, float cc, float dd) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        V3 p = in[i], q = in[(i + 1) % n];
        float dp = a * p.x + b * p.y + cc * p.z + dd, dq = a * q.x + b * q.y + cc * q.z + dd;
        if (dp >= 0) out[k++] = p;
        if ((dp >= 0) != (dq >= 0)) {
            float t = dp / (dp - dq);
            out[k++] = p + (q - p) * t;
        }
    }
    return k;
}

inline uint32_t Pack(float r, float g, float b, float a = 1.0f) {
    auto c = [](float v) { return (uint32_t)std::lround(std::min(1.0f, std::max(0.0f, v)) * 255.0f); };
    return c(b) | (c(g) << 8) | (c(r) << 16) | (c(a) << 24);
}

inline uint32_t Blend(uint32_t dst, uint32_t rgb, float alpha) {
    uint32_t out = dst & 0xFF000000u;
    for (int s = 0; s < 24; s += 8) {
        float d = (float)((dst >> s) & 255), c = (float)((rgb >> s) & 255);
        out |= (uint32_t)std::lround(d + (c - d) * alpha) << s;
    }
    return out | 0xFF000000u;
}

// Depth-tested 3D line (view-space endpoints). mode 0: draw where line is in front of surface,
// mode 1: draw on visible surfaces (wireframe overlay).
void DrawLine(const View& v, const float* depth, const uint32_t* id, uint32_t* color, V3 a, V3 b, uint32_t rgb,
              float alpha, int mode) {
    if (a.z < v.nearZ && b.z < v.nearZ) return;
    if (a.z < v.nearZ) a = a + (b - a) * ((v.nearZ - a.z) / (b.z - a.z));
    if (b.z < v.nearZ) b = b + (a - b) * ((v.nearZ - b.z) / (a.z - b.z));
    float ax = v.cx + a.x * v.focal / a.z, ay = v.cy - a.y * v.focal / a.z, az = 1.0f / a.z;
    float bx = v.cx + b.x * v.focal / b.z, by = v.cy - b.y * v.focal / b.z, bz = 1.0f / b.z;
    // Liang-Barsky clip to the screen
    float t0 = 0, t1 = 1, dx = bx - ax, dy = by - ay;
    auto clip = [&](float p, float q) {
        if (p == 0) return q >= 0;
        float r = q / p;
        if (p < 0) { if (r > t1) return false; if (r > t0) t0 = r; }
        else { if (r < t0) return false; if (r < t1) t1 = r; }
        return true;
    };
    if (!clip(-dx, ax) || !clip(dx, (float)v.W - 1 - ax) || !clip(-dy, ay) || !clip(dy, (float)v.H - 1 - ay)) return;
    float sx = ax + dx * t0, sy = ay + dy * t0, sz = az + (bz - az) * t0;
    float ex = ax + dx * t1, ey = ay + dy * t1, ez = az + (bz - az) * t1;
    int steps = (int)std::ceil(std::max(std::fabs(ex - sx), std::fabs(ey - sy)));
    if (steps > 100000) return;
    for (int i = 0; i <= steps; i++) {
        float t = steps ? (float)i / steps : 0.0f;
        int x = (int)(sx + (ex - sx) * t + 0.5f), y = (int)(sy + (ey - sy) * t + 0.5f);
        if (x < 0 || y < 0 || x >= v.W || y >= v.H) continue;
        float iz = sz + (ez - sz) * t;
        size_t p = (size_t)y * v.W + x;
        bool vis = mode == 0 ? (id[p] == kEmpty || iz > depth[p]) : (id[p] != kEmpty && iz >= depth[p] * 0.996f);
        if (vis) color[p] = Blend(color[p], rgb, alpha);
    }
}

float NiceStep(float x) {
    if (!(x > 0)) return 1;
    float e = std::pow(10.0f, std::floor(std::log10(x)));
    float m = x / e;
    return (m < 1.5f ? 1 : m < 3.5f ? 2 : m < 7.5f ? 5 : 10) * e;
}

}  // namespace

void FitCamera(const Model& m, Camera& cam, float aspect, float fill) {
    V3 mn = FromVec(m.bmin), mx = FromVec(m.bmax);
    V3 center = (mn + mx) * 0.5f;
    float radius = std::max(1e-6f, Len(mx - mn) * 0.5f);
    cam.radius = radius;
    cam.target = {center.x, center.y, center.z};

    float cp = std::cos(cam.pitch), sp = std::sin(cam.pitch);
    V3 back{cp * std::sin(cam.yaw), sp, cp * std::cos(cam.yaw)};
    V3 f = back * -1.0f, r = Norm(Cross(f, V3{0, 1, 0})), u = Cross(r, f);
    float tanHalf = std::tan(cam.fov * 0.5f) * fill;
    float tanX = aspect >= 1 ? tanHalf * aspect : tanHalf;
    float tanY = aspect >= 1 ? tanHalf : tanHalf / aspect;

    // Sample up to ~60k vertices for a tight fit.
    size_t n = m.pos.size();
    size_t stride = std::max<size_t>(1, n / 60000);
    std::vector<V3> pts;
    pts.reserve(n / stride + 8);
    for (size_t i = 0; i < n; i += stride) pts.push_back(FromVec(m.pos[i]));
    for (int i = 0; i < 8; i++)
        if (n < 8 || stride > 1)
            pts.push_back({(i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z});

    V3 tgt = center;
    float D = radius / std::sin(cam.fov * 0.5f);
    for (int iter = 0; iter < 3; iter++) {
        // Find the smallest distance at which all points are inside the view (binary search).
        auto fits = [&](float dist, float* cxo, float* cyo) {
            float lx = 1e30f, hx = -1e30f, ly = 1e30f, hy = -1e30f;
            for (const V3& p : pts) {
                V3 d = p - tgt;
                float z = Dot(d, f) + dist;
                if (z <= radius * 1e-3f) return false;
                float x = Dot(d, r) / z, y = Dot(d, u) / z;
                lx = std::min(lx, x); hx = std::max(hx, x); ly = std::min(ly, y); hy = std::max(hy, y);
            }
            if (cxo) { *cxo = (lx + hx) * 0.5f; *cyo = (ly + hy) * 0.5f; }
            return (hx - lx) * 0.5f <= tanX && (hy - ly) * 0.5f <= tanY;
        };
        float lo = radius * 0.01f, hi = radius * 400.0f;
        if (!fits(hi, nullptr, nullptr)) { D = radius / std::sin(cam.fov * 0.5f); break; }
        for (int k = 0; k < 40; k++) {
            float mid = 0.5f * (lo + hi);
            if (fits(mid, nullptr, nullptr)) hi = mid; else lo = mid;
        }
        D = hi;
        float ox = 0, oy = 0;
        fits(D, &ox, &oy);
        // Recentre the target on the projected bounds.
        tgt = tgt + r * (ox * D) + u * (oy * D);
    }
    cam.target = {tgt.x, tgt.y, tgt.z};
    cam.dist = D;
}

void Renderer::Render(const Model& m, const Camera& cam, const RenderSettings& s, uint32_t* out) {
    const int ss = std::max(1, std::min(4, s.ssaa));
    const int W = std::max(1, s.width * ss), H = std::max(1, s.height * ss);
    const size_t N = (size_t)W * H;
    const int T = ThreadCount(s.threads);
    View v = MakeView(cam, W, H);

    depth_.assign(N, 0.0f);
    id_.assign(N, kEmpty);
    color_.resize(N);

    // ---- vertex transform
    const size_t nv = m.pos.size();
    vs_.resize(nv * 3);
    RunThreads(T, [&](int t) {
        size_t a = nv * t / T, b = nv * (t + 1) / T;
        for (size_t i = a; i < b; i++) {
            V3 p = ToView(v, FromVec(m.pos[i]));
            vs_[i * 3] = p.x; vs_[i * 3 + 1] = p.y; vs_[i * 3 + 2] = p.z;
        }
    });

    // ---- rasterize (depth + id)
    RasterCtx rc{&m, &v, depth_.data(), id_.data(), s.textures};
    const size_t nt = m.triCount();
    const int bandShift = 4;
    const float G = v.guard;
    const float planes[5][4] = {
        {0, 0, 1, -v.nearZ},
        {v.focal, 0, v.cx + G, 0},
        {-v.focal, 0, (float)W + G - v.cx, 0},
        {0, -v.focal, v.cy + G, 0},
        {0, v.focal, (float)H + G - v.cy, 0},
    };
    RunThreads(T, [&](int t) {
        V3 polyA[16], polyB[16];
        for (size_t tri = 0; tri < nt; tri++) {
            uint32_t i0 = m.idx[tri * 3], i1 = m.idx[tri * 3 + 1], i2 = m.idx[tri * 3 + 2];
            V3 a{vs_[i0 * 3], vs_[i0 * 3 + 1], vs_[i0 * 3 + 2]};
            V3 b{vs_[i1 * 3], vs_[i1 * 3 + 1], vs_[i1 * 3 + 2]};
            V3 c{vs_[i2 * 3], vs_[i2 * 3 + 1], vs_[i2 * 3 + 2]};
            // Trivial rejects
            bool outside = false, needClip = false;
            for (int p = 0; p < 5 && !outside; p++) {
                const float* P = planes[p];
                float da = P[0] * a.x + P[1] * a.y + P[2] * a.z + P[3];
                float db = P[0] * b.x + P[1] * b.y + P[2] * b.z + P[3];
                float dc = P[0] * c.x + P[1] * c.y + P[2] * c.z + P[3];
                if (da < 0 && db < 0 && dc < 0) outside = true;
                else if (da < 0 || db < 0 || dc < 0) needClip = true;
            }
            if (outside) continue;
            const Material& mat = m.materials[m.triMat[tri]];
            bool alphaTest = s.textures && mat.alphaTest && mat.texture >= 0 && !m.uv.empty();

            int np = 3;
            const V3* poly = polyA;
            polyA[0] = a; polyA[1] = b; polyA[2] = c;
            if (needClip) {
                V3* src = polyA;
                V3* dst = polyB;
                for (int p = 0; p < 5 && np >= 3; p++) {
                    np = ClipPoly(src, np, dst, planes[p][0], planes[p][1], planes[p][2], planes[p][3]);
                    std::swap(src, dst);
                }
                poly = src;
                if (np < 3) continue;
            }
            SV sv[16];
            float ymin = 1e30f, ymax = -1e30f;
            for (int k = 0; k < np; k++) {
                float iz = 1.0f / poly[k].z;
                sv[k] = {v.cx + poly[k].x * v.focal * iz, v.cy - poly[k].y * v.focal * iz, iz};
                ymin = std::min(ymin, sv[k].y); ymax = std::max(ymax, sv[k].y);
            }
            int ya = std::max(0, (int)std::floor(ymin)), yb = std::min(H - 1, (int)std::ceil(ymax));
            if (ya > yb) continue;
            int ba = ya >> bandShift, bb = yb >> bandShift;
            // First band owned by this thread in [ba, bb]
            int first = ba + ((t - ba % T) + T) % T;
            for (int band = first; band <= bb; band += T) {
                int r0 = band << bandShift, r1 = std::min(H, (band + 1) << bandShift);
                for (int k = 1; k + 1 < np; k++) RasterTri(rc, sv[0], sv[k], sv[k + 1], (uint32_t)tri, r0, r1, alphaTest);
            }
        }
    });

    // ---- shade
    const bool dark = s.darkTheme;
    V3 Lk = Norm(v.r * -0.45f + v.u * 0.65f - v.f * 0.6f);
    V3 Lf = Norm(v.r * 0.75f + v.u * 0.05f - v.f * 0.5f);
    V3 Lb = Norm(v.r * 0.15f + v.u * 0.55f + v.f * 0.8f);
    float bgTop[3], bgBot[3];
    if (dark) { bgTop[0] = 0.235f; bgTop[1] = 0.247f; bgTop[2] = 0.271f; bgBot[0] = 0.110f; bgBot[1] = 0.118f; bgBot[2] = 0.129f; }
    else { bgTop[0] = 0.965f; bgTop[1] = 0.969f; bgTop[2] = 0.976f; bgBot[0] = 0.835f; bgBot[1] = 0.851f; bgBot[2] = 0.871f; }
    const bool hasUV = !m.uv.empty() && m.uv.size() >= m.pos.size() * 2;
    const bool flat = m.nrm.size() != m.pos.size();
    const bool hasCol = !m.col.empty() && m.col.size() >= m.pos.size();

    RunThreads(T, [&](int t) {
        for (int y = t; y < H; y += T) {
            float gy = (float)y / (float)std::max(1, H - 1);
            uint32_t bg = s.transparent ? 0u
                                        : Pack(bgTop[0] + (bgBot[0] - bgTop[0]) * gy, bgTop[1] + (bgBot[1] - bgTop[1]) * gy,
                                               bgTop[2] + (bgBot[2] - bgTop[2]) * gy);
            for (int x = 0; x < W; x++) {
                size_t p = (size_t)y * W + x;
                uint32_t tri = id_[p];
                if (tri == kEmpty) { color_[p] = bg; continue; }
                uint32_t i0 = m.idx[tri * 3], i1 = m.idx[tri * 3 + 1], i2 = m.idx[tri * 3 + 2];
                V3 p0 = FromVec(m.pos[i0]), p1 = FromVec(m.pos[i1]), p2 = FromVec(m.pos[i2]);
                V3 d = PixelRay(v, x + 0.5f, y + 0.5f);
                Hit h = RayTri(v.eye, d, p0, p1, p2);
                V3 view = Norm(d * -1.0f);
                V3 fc = Cross(p1 - p0, p2 - p0);
                float fl = Len(fc);
                V3 fn = fl > 0 ? fc * (1.0f / fl) : view;
                V3 n = flat ? fn : FromVec(m.nrm[i0]) * h.b0 + FromVec(m.nrm[i1]) * h.b1 + FromVec(m.nrm[i2]) * h.b2;
                float nl = Len(n);
                n = (nl > 1e-6f && std::isfinite(nl)) ? n * (1.0f / nl) : fn;
                if (Dot(fn, view) < 0) { fn = fn * -1.0f; n = n * -1.0f; }  // two-sided lighting
                if (Dot(n, view) < -0.2f) n = fn;                             // broken normals

                const Material& mat = m.materials[m.triMat[tri]];
                float ar = mat.r, ag = mat.g, ab = mat.b;
                if (s.textures && mat.texture >= 0 && hasUV) {
                    const Texture& tex = m.textures[mat.texture];
                    const float* uv = m.uv.data();
                    float u0 = uv[i0 * 2], v0 = uv[i0 * 2 + 1], u1 = uv[i1 * 2], v1 = uv[i1 * 2 + 1], u2 = uv[i2 * 2], v2 = uv[i2 * 2 + 1];
                    float uu = h.b0 * u0 + h.b1 * u1 + h.b2 * u2, vv = h.b0 * v0 + h.b1 * v1 + h.b2 * v2;
                    float uvArea = std::fabs((u1 - u0) * (v2 - v0) - (u2 - u0) * (v1 - v0));
                    float lod = TexLod(tex, std::max(h.t, v.nearZ), v.focal, std::fabs(Dot(fn, view)), fl > 0 ? uvArea / fl : 0);
                    RGBA c = SampleTex(tex, uu, vv, lod);
                    ar = c.r; ag = c.g; ab = c.b;
                }
                // Lighting in (approximately) linear space
                ar *= ar; ag *= ag; ab *= ab;
                if (hasCol) {
                    uint32_t c0 = m.col[i0], c1 = m.col[i1], c2 = m.col[i2];
                    for (int ch = 0; ch < 3; ch++) {
                        float v = (((c0 >> (8 * ch)) & 255) * h.b0 + ((c1 >> (8 * ch)) & 255) * h.b1 + ((c2 >> (8 * ch)) & 255) * h.b2) * (1.0f / 255.0f);
                        v *= v;
                        if (ch == 0) ar *= v; else if (ch == 1) ag *= v; else ab *= v;
                    }
                }
                float hemi = 0.5f + 0.5f * n.y;
                float amb = 0.16f + 0.22f * hemi;
                float dk = std::max(0.0f, Dot(n, Lk)), df = std::max(0.0f, Dot(n, Lf)), db = std::max(0.0f, Dot(n, Lb));
                float light = amb + 0.95f * dk + 0.28f * df + 0.30f * db;
                V3 hv = Norm(Lk + view);
                float sp = std::max(0.0f, Dot(n, hv));
                sp *= sp; sp *= sp; sp *= sp; sp *= sp; sp *= sp;  // ^32
                float spec = 0.10f * sp;
                float rim = 1.0f - std::max(0.0f, Dot(n, view));
                rim = rim * rim * rim * 0.06f;
                float lr = ar * light + spec + rim, lg = ag * light + spec + rim, lb = ab * light + spec + rim;
                color_[p] = Pack(std::sqrt(lr), std::sqrt(lg), std::sqrt(lb), 1.0f);
            }
        }
    });

    // ---- overlays (1px lines at the supersampled resolution; keep perceived weight constant)
    const float lineK = ss == 1 ? 0.55f : 1.0f;
    if (s.grid && !m.pos.empty()) {
        float ex = m.bmax.x - m.bmin.x, ez = m.bmax.z - m.bmin.z;
        float size = std::max(std::max(ex, ez), (m.bmax.y - m.bmin.y) * 0.5f);
        float step = NiceStep(size / 6.0f);
        float cxw = (m.bmin.x + m.bmax.x) * 0.5f, czw = (m.bmin.z + m.bmax.z) * 0.5f;
        cxw = std::round(cxw / step) * step; czw = std::round(czw / step) * step;
        int half = (int)std::ceil(size * 1.1f / step) + 1;
        float ext = half * step;
        float gy = m.bmin.y;
        uint32_t gc = dark ? Pack(0.75f, 0.78f, 0.82f) : Pack(0.25f, 0.27f, 0.30f);
        const int segs = 12;
        for (int axis = 0; axis < 2; axis++) {
            for (int i = -half; i <= half; i++) {
                float off = i * step;
                for (int sgi = 0; sgi < segs; sgi++) {
                    float t0 = -ext + 2 * ext * sgi / segs, t1 = -ext + 2 * ext * (sgi + 1) / segs;
                    float mid = (t0 + t1) * 0.5f;
                    float rr = std::sqrt(mid * mid + off * off) / ext;
                    float alpha = (i == 0 ? 0.32f : 0.16f) * lineK * std::max(0.0f, 1.0f - rr * rr);
                    if (alpha <= 0.005f) continue;
                    V3 A = axis == 0 ? V3{cxw + off, gy, czw + t0} : V3{cxw + t0, gy, czw + off};
                    V3 B = axis == 0 ? V3{cxw + off, gy, czw + t1} : V3{cxw + t1, gy, czw + off};
                    DrawLine(v, depth_.data(), id_.data(), color_.data(), ToView(v, A), ToView(v, B), gc, alpha, 0);
                }
            }
        }
    }
    if (s.wireframe) {
        uint32_t wc = dark ? Pack(0.85f, 0.92f, 1.0f) : Pack(0.05f, 0.08f, 0.15f);
        float wa = 0.45f * lineK;
        for (size_t tri = 0; tri < nt; tri++) {
            for (int e = 0; e < 3; e++) {
                uint32_t ia = m.idx[tri * 3 + e], ib = m.idx[tri * 3 + (e + 1) % 3];
                if (ia > ib) {
                    // Draw each shared edge roughly once: still draw if it might be a border edge
                }
                V3 A{vs_[ia * 3], vs_[ia * 3 + 1], vs_[ia * 3 + 2]}, B{vs_[ib * 3], vs_[ib * 3 + 1], vs_[ib * 3 + 2]};
                DrawLine(v, depth_.data(), id_.data(), color_.data(), A, B, wc, wa, 1);
            }
        }
    }

    // ---- resolve (box downsample) to output
    const int ow = s.width, oh = s.height;
    const float inv = 1.0f / (ss * ss);
    RunThreads(T, [&](int t) {
        for (int y = t; y < oh; y += T) {
            for (int x = 0; x < ow; x++) {
                if (ss == 1) { out[(size_t)y * ow + x] = color_[(size_t)y * W + x]; continue; }
                float r = 0, g = 0, b = 0, a = 0;
                for (int sy = 0; sy < ss; sy++) {
                    const uint32_t* row = &color_[(size_t)(y * ss + sy) * W + x * ss];
                    for (int sx = 0; sx < ss; sx++) {
                        uint32_t c = row[sx];
                        float ca = (float)(c >> 24);
                        // Weighted by alpha so transparent samples don't darken edges.
                        r += ((c >> 16) & 255) * ca; g += ((c >> 8) & 255) * ca; b += (c & 255) * ca; a += ca;
                    }
                }
                uint32_t o = 0;
                if (a > 0) {
                    float ia = 1.0f / a;
                    o = (uint32_t)std::lround(b * ia) | ((uint32_t)std::lround(g * ia) << 8) | ((uint32_t)std::lround(r * ia) << 16) |
                        ((uint32_t)std::lround(a * inv) << 24);
                }
                out[(size_t)y * ow + x] = o;
            }
        }
    });
}
