// 3D Model Preview for Windows Explorer - CPU renderer.
#pragma once
#include "model.h"

struct Camera {
    float yaw = 0.6f;      // radians, rotation around Y (0 = looking at the +Z "front")
    float pitch = 0.38f;   // radians, positive = looking down
    float dist = 1.0f;     // distance from target
    Vec3 target{0, 0, 0};
    float fov = 0.6f;      // radians, applies to the smaller image dimension
    float radius = 1.0f;   // model bounding radius (for clip planes / zoom limits)
};

struct RenderSettings {
    int width = 256, height = 256;
    int ssaa = 1;              // supersampling factor per axis (1..4)
    bool transparent = false;  // transparent background (thumbnails), straight alpha
    bool wireframe = false;
    bool grid = false;
    bool textures = true;
    bool darkTheme = true;
    int threads = 0;           // 0 = automatic
};

// Frames the camera so the model fills `fill` (0..1) of the view for the given aspect ratio.
// Keeps the camera's yaw/pitch/fov.
void FitCamera(const Model& m, Camera& cam, float aspect, float fill);

class Renderer {
public:
    // Renders into `out` (width*height pixels, top-down, BGRA as 0xAARRGGBB little-endian).
    void Render(const Model& m, const Camera& cam, const RenderSettings& s, uint32_t* out);

private:
    std::vector<float> depth_;
    std::vector<uint32_t> id_;
    std::vector<uint32_t> color_;
    std::vector<float> vs_;  // view-space vertices (x, y, z) * n
};
