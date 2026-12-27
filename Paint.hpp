#pragma once

#include "Snow.hpp"

#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>

namespace Snow {
class Paint {
  public:
    void queue(Render::CRenderContext& context, const Scene& scene, float interpolation, const Body* overlay = nullptr, Point origin = {});
    void reset();

  private:
    SP<Render::ITexture> atlas;
};
}
