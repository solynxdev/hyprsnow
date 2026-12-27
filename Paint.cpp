#include "Paint.hpp"

#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>

#include <drm_fourcc.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace Snow {
namespace {
constexpr int tile = 48;
constexpr int opacitySteps = 16;
constexpr int atlasWidth = tile * 5;
constexpr int bankTile = 4;
constexpr float edgeRamp = 0.125f;
constexpr int atlasHeight = tile * opacitySteps;

float lineDistance(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float fraction = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
    return std::hypot(p.x - std::lerp(a.x, b.x, fraction), p.y - std::lerp(a.y, b.y, fraction));
}

auto pixels() {
    std::vector<uint8_t> data(atlasWidth * atlasHeight * 4);
    for (int y = 0; y < atlasHeight; ++y) {
        const float opacity = (y / tile + 1) / static_cast<float>(opacitySteps);
        const float v = (y % tile + 0.5f) / tile;
        for (int x = 0; x < atlasWidth; ++x) {
            const float u = (x % tile + 0.5f) / tile;
            const Point p{2 * u - 1, 2 * v - 1};
            float alpha = 1, red = 1, green = 1, blue = 1;
            if (x < tile) {
                const float radius = std::hypot(p.x, p.y);
                alpha = std::clamp((0.94f - radius) * 4.5f, 0.f, 1.f) * (1 - radius * 0.18f);
                green = 0.99f;
                red = 0.96f;
            } else if (x < 2 * tile) {
                float distance = 2;
                for (int i = 0; i < 6; ++i) {
                    const float angle = i * std::numbers::pi_v<float> / 3;
                    const Point direction{std::cos(angle), std::sin(angle)};
                    distance = std::min(distance, lineDistance(p, {}, {0.93f * direction.x, 0.93f * direction.y}));
                    for (const float sign : {-1.f, 1.f}) {
                        const Point root{0.63f * direction.x, 0.63f * direction.y};
                        const Point tip{0.43f * direction.x - sign * 0.25f * direction.y,
                                        0.43f * direction.y + sign * 0.25f * direction.x};
                        distance = std::min(distance, lineDistance(p, root, tip));
                    }
                }
                alpha = std::clamp((0.078f - distance) * 24, 0.f, 1.f);
                green = 0.99f;
                red = 0.95f;
            } else if (x < 3 * tile) {
                const float radius = std::hypot(p.x, p.y);
                const float feather = std::clamp(1 - radius, 0.f, 1.f);
                alpha = feather * feather * (2.6f - feather * 1.6f);
                red = 0.88f;
                green = 0.95f;
            } else if (x < 4 * tile) {
                const float wave = 0.07f * std::sin(11 * p.x + 3 * p.y) + 0.045f * std::cos(19 * p.x - p.y);
                const float radius = std::hypot(p.x, p.y + 0.10f * std::sin(7 * p.x));
                const unsigned grain = ((x * 18371u) ^ (y * 104729u)) % 53u;
                const float powder = static_cast<float>(grain) / 53;
                alpha = std::clamp((0.86f + wave - radius) * 7, 0.f, 1.f) * (0.65f + powder * 0.35f);
                red = std::clamp(0.94f - v * 0.19f + powder * 0.15f, 0.f, 1.f);
                green = std::clamp(0.98f - v * 0.13f + powder * 0.12f, 0.f, 1.f);
                blue = 0.99f;
            } else {
                const float t = static_cast<float>(y % tile) / (tile - 1);
                const float bodyDepth = std::clamp((t - edgeRamp) / (1 - 2 * edgeRamp), 0.f, 1.f);
                const float shadow = std::pow(bodyDepth, 2.2f);
                const unsigned grain = ((x * 7919u) ^ (y * 104729u)) % 29u;
                const float sparkle = grain == 0 ? 0.12f : static_cast<float>(grain) / 900;
                red = std::min(1.f, std::lerp(0.99f, 0.73f, shadow) + sparkle);
                green = std::min(1.f, std::lerp(0.99f, 0.83f, shadow) + sparkle);
                blue = std::min(1.f, std::lerp(1.f, 0.93f, shadow) + sparkle);
                alpha = std::min(1.f, std::min(t, 1 - t) / edgeRamp);
            }
            alpha *= opacity;
            const size_t index = (y * atlasWidth + x) * 4;
            data[index] = blue * alpha * 255;
            data[index + 1] = green * alpha * 255;
            data[index + 2] = red * alpha * 255;
            data[index + 3] = alpha * 255;
        }
    }
    return data;
}

struct Batch : IPassElement {
    SP<Render::ITexture> texture;
    Point size, inverseSize;
    bool windowBank = false;
    std::vector<SMeshRenderVertex> vertices;
    std::optional<CBox> bounds;

    bool needsLiveBlur(Render::CRenderContext&) override { return false; }
    bool needsPrecomputeBlur(Render::CRenderContext&) override { return false; }
    const char* passName() override { return "hyprsnow"; }
    ePassElementType type() override { return EK_CUSTOM; }
    std::optional<CBox> boundingBox(Render::CRenderContext&) override { return bounds; }

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& context) override {
        const auto monitor = context.m_data.pMonitor.lock();
        if (!monitor || !texture || !texture->ok())
            return {};
        Render::GL::g_pHyprOpenGL->blend(true);
        Render::GL::CHyprOpenGLImpl::STextureRenderData data;
        data.damage = &context.m_data.damage;
        Render::GL::g_pHyprOpenGL->renderTextureMesh(context, texture,
            CBox{0, 0, size.x * monitor->m_scale, size.y * monitor->m_scale}, vertices, data);
        Render::GL::g_pHyprOpenGL->disableScissor();
        return {};
    }

    void quad(const Point (&points)[4], int sprite, float opacity, float u1 = 0, float u2 = 1,
              float v1 = 0, float v2 = 1) {
        const int row = std::clamp(static_cast<int>(std::ceil(opacity * opacitySteps)) - 1, 0, opacitySteps - 1);
        const float left = (sprite * tile + 0.5f + u1 * (tile - 1)) / atlasWidth;
        const float right = (sprite * tile + 0.5f + u2 * (tile - 1)) / atlasWidth;
        const float top = (row * tile + 0.5f + v1 * (tile - 1)) / atlasHeight;
        const float bottom = (row * tile + 0.5f + v2 * (tile - 1)) / atlasHeight;
        const SMeshRenderVertex quad[] = {
            {points[0].x * inverseSize.x, points[0].y * inverseSize.y, left, top},
            {points[1].x * inverseSize.x, points[1].y * inverseSize.y, right, top},
            {points[2].x * inverseSize.x, points[2].y * inverseSize.y, left, bottom},
            {points[3].x * inverseSize.x, points[3].y * inverseSize.y, right, bottom}
        };
        for (const auto index : {0, 1, 2, 2, 1, 3}) vertices.push_back(quad[index]);
        if (!windowBank)
            return;
        for (const auto& p : points) {
            if (!bounds) bounds = CBox{p.x, p.y, 0, 0};
            const double x = std::min(bounds->x, static_cast<double>(p.x));
            const double y = std::min(bounds->y, static_cast<double>(p.y));
            bounds = CBox{x, y, std::max(bounds->x + bounds->w, static_cast<double>(p.x)) - x,
                                std::max(bounds->y + bounds->h, static_cast<double>(p.y)) - y};
        }
    }

    void bank(const Body& body, Point origin, float interpolation, float pixelSize) {
        struct Profile {
            float x, top, bottom, lift;
        };
        const auto& points = body.samples;
        if (points.size() < 2)
            return;
        auto profile = [&](size_t i) {
            const auto& p = points[i];
            const auto height = [&](size_t at) {
                return std::lerp(points[at].previousDepth, points[at].depth, interpolation);
            };
            float depth = height(i);
            if (i > 0 && i + 1 < points.size())
                depth = std::lerp(depth, (height(i - 1) + height(i + 1)) * 0.5f, 0.22f);
            const float lift = std::lerp(p.previousLift, p.lift, interpolation);
            const float y = p.point.y + origin.y - lift;
            return Profile{p.point.x + origin.x, y - depth, y, lift};
        };
        auto coverage = [&](Profile previous, Profile point, Profile next) {
            const float dx = next.x - previous.x;
            const auto halfFeather = [&](float dy) {
                const float slope = dx > 0 ? std::min(std::abs(dy / dx), 3.f) : 0.f;
                return 0.65f * pixelSize * std::sqrt(1 + slope * slope);
            };
            const float top = halfFeather(next.top - previous.top);
            const float bottom = halfFeather(next.bottom - previous.bottom);
            const float halfDepth = (point.bottom - point.top) * 0.5f;
            return std::array{point.top - top, point.top + std::min(top, halfDepth),
                              point.bottom - std::min(bottom, halfDepth), point.bottom + bottom};
        };

        constexpr std::array uv{0.f, edgeRamp, 1 - edgeRamp, 1.f};
        auto previous = profile(0);
        auto current = profile(1);
        auto left = coverage(previous, previous, current);
        for (size_t i = 1; i < points.size(); ++i) {
            const auto next = i + 1 < points.size() ? profile(i + 1) : current;
            const auto right = coverage(previous, current, next);
            const float peak = std::max(previous.bottom - previous.top, current.bottom - current.top);
            if (peak >= 0.15f) {
                const float slopeOpacity = std::clamp(1 - (std::abs(previous.lift - current.lift) - 8) / 32, 0.28f, 1.f);
                const float opacity = body.alpha * slopeOpacity * std::min(1.f, peak / pixelSize);
                const float first = (i % 8) / 8.f;
                if (opacity > 0.03f) {
                    for (size_t band = 0; band + 1 < uv.size(); ++band) {
                        if (left[band] == left[band + 1] && right[band] == right[band + 1])
                            continue;
                        quad({{previous.x, left[band]}, {current.x, right[band]},
                              {previous.x, left[band + 1]}, {current.x, right[band + 1]}},
                             bankTile, opacity, first, first + 0.125f, uv[band], uv[band + 1]);
                    }
                }
            }
            previous = current;
            current = next;
            left = right;
        }
    }
};
}

void Paint::queue(Render::CRenderContext& context, const Scene& scene, float interpolation, const Body* overlay, Point origin) {
    if (scene.size.x <= 0 || scene.size.y <= 0)
        return;
    if (!atlas) {
        auto data = pixels();
        atlas = g_pHyprRenderer->createTexture(DRM_FORMAT_ARGB8888, data.data(), atlasWidth * 4, {atlasWidth, atlasHeight});
        if (!atlas || !atlas->ok()) {
            atlas.reset();
            return;
        }
    }
    const auto monitor = context.m_data.pMonitor.lock();
    const float pixelSize = monitor ? 1 / std::max(0.1f, monitor->m_scale) : 1;
    auto batch = makeUnique<Batch>();
    batch->texture = atlas;
    batch->size = scene.size;
    batch->inverseSize = {1 / scene.size.x, 1 / scene.size.y};
    batch->windowBank = overlay != nullptr;
    if (overlay) {
        batch->bank(*overlay, origin, interpolation, pixelSize);
    } else {
        batch->bounds = CBox{0, 0, scene.size.x, scene.size.y};
        for (const auto& [id, body] : scene.bodies)
            if (!body.overlay) batch->bank(body, body.offset, interpolation, pixelSize);
        batch->vertices.reserve(batch->vertices.size() + scene.flakes.size() * 6);
        for (const auto& flake : scene.flakes) {
            const float life = std::lerp(flake.previousLife, flake.landing > 0 ? flake.landing / 0.24f : 1, interpolation);
            const float radius = flake.size * std::lerp(0.22f, 1.f, life) / 2;
            const Point p{std::lerp(flake.previousPosition.x, flake.position.x, interpolation),
                          std::lerp(flake.previousPosition.y, flake.position.y, interpolation)};
            if (p.y < -radius || flake.opacity * life < 0.025f)
                continue;
            const float angle = std::lerp(flake.previousAngle, flake.angle, interpolation);
            const bool rotates = flake.shape == FlakeShape::Crystal || flake.shape == FlakeShape::Clump;
            const float cosine = rotates ? std::cos(angle) : 1;
            const float sine = rotates ? std::sin(angle) : 0;
            const float spread = radius * flake.stretch;
            const Point across{cosine * spread, sine * spread};
            const Point down{-sine * radius, cosine * radius};
            batch->quad({{p.x - across.x - down.x, p.y - across.y - down.y},
                         {p.x + across.x - down.x, p.y + across.y - down.y},
                         {p.x - across.x + down.x, p.y - across.y + down.y},
                         {p.x + across.x + down.x, p.y + across.y + down.y}},
                        static_cast<int>(flake.shape), flake.opacity * life);
        }
    }
    if (!batch->vertices.empty())
        Render::IHyprRenderer::addPassElement(context, std::move(batch));
}

void Paint::reset() {
    if (!atlas)
        return;
    Render::GL::g_pHyprOpenGL->makeEGLCurrent();
    atlas.reset();
}
}
