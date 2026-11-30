// Native (Linux) test driver: renders models to PNG using the same loader/renderer as the DLL.
// usage: native_render out.png W H mode(thumb|preview|wire) file...   (multiple files -> contact sheet)
#include "../src/model.h"
#include "../src/render.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

int main(int argc, char** argv) {
    if (argc < 6) { fprintf(stderr, "usage\n"); return 1; }
    const char* outPath = argv[1];
    int W = atoi(argv[2]), H = atoi(argv[3]);
    std::string mode = argv[4];
    int n = argc - 5;
    int cols = n < 6 ? n : 6, rows = (n + cols - 1) / cols;
    std::vector<uint8_t> sheet((size_t)W * cols * H * rows * 4, 0);
    Renderer r;
    for (int i = 0; i < n; i++) {
        const char* path = argv[5 + i];
        std::vector<uint8_t> data;
        Model m;
        std::string err;
        auto t0 = std::chrono::steady_clock::now();
        bool ok = ReadWholeFile(path, data) && LoadModel(data.data(), data.size(), LoadOptions{path, true, 2048}, m, err);
        auto t1 = std::chrono::steady_clock::now();
        std::vector<uint32_t> px((size_t)W * H, 0xFF800000u);
        double rms = 0;
        if (ok) {
            Camera cam;
            FitCamera(m, cam, (float)W / H, mode == "thumb" ? 0.92f : 0.8f);
            RenderSettings s;
            s.width = W; s.height = H; s.ssaa = 2;
            s.transparent = mode == "thumb";
            s.grid = mode != "thumb";
            s.wireframe = mode == "wire";
            s.darkTheme = mode != "light";
            r.Render(m, cam, s, px.data());
            rms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        }
        printf("%-60s %s load=%.0fms render=%.0fms tris=%zu verts=%zu mats=%zu tex=%zu/%zu fmt=[%s] app=[%s] %s\n", path,
               ok ? "OK " : "ERR", std::chrono::duration<double, std::milli>(t1 - t0).count(), rms, m.triCount(),
               m.pos.size(), m.materials.size(), m.numTexturesFound, m.numTextures, m.format.c_str(), m.creator.c_str(),
               err.c_str());
        int cx = (i % cols) * W, cy = (i / cols) * H;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint32_t c = px[(size_t)y * W + x];
                uint8_t* d = &sheet[(((size_t)(cy + y) * W * cols) + cx + x) * 4];
                float a = (c >> 24) / 255.0f;
                // composite thumbnails over a checker to see alpha
                float bgc = (((x / 8) + (y / 8)) & 1) ? 0.85f : 0.65f;
                d[0] = (uint8_t)(((c >> 16) & 255) * a + bgc * 255 * (1 - a));
                d[1] = (uint8_t)(((c >> 8) & 255) * a + bgc * 255 * (1 - a));
                d[2] = (uint8_t)((c & 255) * a + bgc * 255 * (1 - a));
                d[3] = 255;
            }
    }
    stbi_write_png(outPath, W * cols, H * rows, 4, sheet.data(), W * cols * 4);
    return 0;
}
