#include "Brush.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <numbers>

using namespace Snow;

void require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

double area(const Body& body) {
    return std::accumulate(body.samples.begin(), body.samples.end(), 0.0,
        [](double total, const Sample& p) { return total + static_cast<double>(p.target) * p.width; });
}

Scene setup() {
    Scene scene(42);
    scene.size = {700, 400};
    scene.options.enabled = true;
    scene.options.rate = 0;
    scene.setBody("shelf", {{{150, 250}, {550, 250}}});
    scene.step(0.001f);
    scene.flakes.clear();
    for (auto& sample : scene.bodies.at("shelf").samples)
        if (std::abs(sample.point.x - 350) < 12) sample.depth = sample.target = 8;
    return scene;
}

int main() {
    for (const auto settings : {WindowLedge{650, 24, 4, 1}, WindowLedge{240, 48, 2, 1.5f}}) {
        const auto outline = settings.edges();
        require(outline.front().left == Point{0, settings.radius} &&
                outline.back().right == Point{settings.width, settings.radius},
                "rounded ledges must meet the actual side edges");
        for (size_t i = 1; i < outline.size(); ++i)
            require(outline[i-1].right == outline[i].left, "rounded ledges must be continuous");

        for (int i = 0; i <= 128; ++i) {
            const float angle = (std::numbers::pi_v<float> / 2) * i / 128;
            const float exponent = 2 / settings.power;
            const Point smooth{settings.radius * (1 - std::pow(std::max(0.f, std::cos(angle)), exponent)),
                settings.radius * (1 - std::pow(std::sin(angle), exponent))};
            float nearest = settings.radius;
            for (const auto& edge : outline) {
                const float dx = edge.right.x - edge.left.x, dy = edge.right.y - edge.left.y;
                const float t = std::clamp(((smooth.x - edge.left.x) * dx + (smooth.y - edge.left.y) * dy) /
                    (dx * dx + dy * dy), 0.f, 1.f);
                nearest = std::min(nearest, std::hypot(smooth.x - std::lerp(edge.left.x, edge.right.x, t),
                    smooth.y - std::lerp(edge.left.y, edge.right.y, t)));
            }
            require(nearest * settings.scale < 0.3f, "corner mesh error must stay below a third of a physical pixel");
        }
    }

    CursorStroke cursor;
    cursor.move({5, 4});
    require(cursor.segments().empty(), "hover must not create a stroke");
    cursor.press({4, 4});
    cursor.move({6, 4});
    cursor.move({9, 4});
    cursor.move({9, 8});
    cursor.release({9, 5}, true);
    require(cursor.segments().size() == 3 && cursor.segments()[0].to == Point{9, 4}
            && cursor.segments()[1].to == Point{9, 8} && cursor.segments()[2].to == Point{9, 5},
            "a press and release between ticks must preserve direction changes and the final point");
    cursor.move({13, 5});
    require(cursor.segments().size() == 3, "motion after release must not extend the stroke");
    cursor.cancel();
    cursor.press({1, 1});
    cursor.move({1.2f, 1});
    cursor.move({1.5f, 1});
    cursor.interrupt({20, 1});
    cursor.release({21, 1}, true);
    require(cursor.segments().size() == 2 && cursor.segments()[0].from == Point{1, 1}
            && cursor.segments()[1].from == Point{20, 1},
            "subpixel motion must accumulate and cancelled motion must break the path");

    const StrokeSegment crossing{{950, 87}, {971, 92}};
    const auto leftOutput = crossing.clippedTo({0, 0}, {960, 540});
    const auto rightOutput = crossing.clippedTo({960, 0}, {960, 540});
    require(leftOutput && rightOutput && leftOutput->to.x == 960 && rightOutput->from.x == 0 &&
            leftOutput->to.y == rightOutput->from.y, "both displays must get the path up to the monitor seam");
    require(!crossing.clippedTo({0, 540}, {960, 540}), "unrelated displays must not receive the stroke");

    auto diagonal = setup();
    const auto& diagonalBank = diagonal.bodies.at("shelf");
    const float diagonalMass = area(diagonalBank);
    diagonal.brush({327, 208}, {380, 274});
    require(diagonal.brushContacts && std::abs(area(diagonalBank) - diagonalMass) < 0.001f
            && diagonal.flakes.empty(), "a diagonal sweep must move the contacted pile as one drift");

    auto crowded = setup();
    auto& packed = crowded.bodies.at("shelf");
    for (auto& p : packed.samples)
        p.depth = p.target = 8;
    const float packedMass = area(packed);
    crowded.brush({300, 246}, {360, 246});
    require(crowded.brushContacts && std::abs(area(packed) - packedMass) < 0.002f && crowded.flakes.empty(),
            "a crowded drift must make room ahead while retaining supported mass");

    auto rounded = setup();
    rounded.bodies.clear();
    rounded.setBody("shoulder", WindowLedge{200, 40, 4, 1}.edges(), {250, 200});
    auto& shoulder = rounded.bodies.at("shoulder");
    for (auto& p : shoulder.samples) {
        if (p.point.x > 2 && p.point.x < 26)
            p.depth = p.target = 3;
    }
    const auto shoulderMass = area(shoulder);
    rounded.brush({276, 201}, {257, 212});
    require(rounded.brushContacts && std::abs(area(shoulder) - shoulderMass) < 0.001f && rounded.flakes.empty(),
            "a diagonal swipe must carry snow down a rounded shoulder without powderizing it");
    rounded.brush({257, 212}, {248, 244});
    require(rounded.brushSpills && !rounded.flakes.empty(), "snow must fall when the swipe passes the end of a rounded shoulder");

    auto powderMass = [](const Scene& scene) {
        return std::accumulate(scene.flakes.begin(), scene.flakes.end(), 0.0,
            [](double total, const Flake& flake) { return total + flake.mass; });
    };
    for (const float direction : {-1, 1}) {
        auto edgeScene = setup();
        auto& edgeBank = edgeScene.bodies.at("shelf");
        const float rim = direction > 0 ? 550 : 150;
        for (auto& p : edgeBank.samples)
            p.depth = p.target = (rim - p.point.x) * direction <= 33 ? 5.f : 0.f;
        const double originalMass = area(edgeBank);
        edgeScene.brush({rim - 32 * direction, 247}, {rim - 5 * direction, 247});
        require(edgeScene.brushSpills && powderMass(edgeScene) > 0 && area(edgeBank) > 0 &&
                std::abs(area(edgeBank) + powderMass(edgeScene) - originalMass) < 0.001,
                "the leading snow must spill as its support runs out before the cursor center crosses");
        const auto flakesBeforeReverse = edgeScene.flakes.size();
        edgeScene.brush({rim - 5 * direction, 247}, {rim - 22 * direction, 247});
        require(edgeScene.flakes.size() == flakesBeforeReverse, "pulling back from a rim must keep supported snow on the ledge");
    }

    auto horizontal = setup();
    horizontal.bodies.clear();
    horizontal.setBody("rounded-window", WindowLedge{200, 40, 4, 1}.edges(), {250, 200}, {}, true);
    auto& corner = horizontal.bodies.at("rounded-window");
    for (auto& p : corner.samples)
        if (p.point.x > 162 && p.point.x < 193)
            p.depth = p.target = 3;
    const auto cornerMass = area(corner);
    horizontal.brush({409, 198}, {460, 198});
    require(horizontal.brushSpills && std::abs(area(corner) + powderMass(horizontal) - cornerMass) < 0.001,
            "a level swipe past a rounded side must spill even when the pointer stays above the rim");
    require(std::ranges::all_of(horizontal.flakes, [](const Flake& p) {
        return p.position.x > 450 && p.position.y < 225 && p.velocity.y >= 0;
    }), "powder should leave the shoulder and start falling from the contact height");

    for (const float direction : {-1, 1}) {
        auto scene = setup();
        auto& shelf = scene.bodies.at("shelf");
        const float before = area(shelf);
        float x = 350 - direction * 16;
        for (int i = 0; i < 6; ++i) {
            scene.brush({x, 247}, {x + direction * 5, 247});
            x += direction * 5;
            scene.step(0.032f);
        }
        float ahead = 0, under = 0;
        for (const auto& p : shelf.samples) {
            if ((p.point.x - x) * direction > 10) ahead += p.target * p.width;
            if (std::abs(p.point.x - x) < 10) under += p.target * p.width;
        }
        require(std::abs(area(shelf) - before) < 0.001f, "a supported push must conserve snow");
        require(ahead > 0.95f * before && under < 0.01f * before, "snow must pile up in front of the cursor");
    }

    auto scene = setup();
    const float before = area(scene.bodies.at("shelf"));
    scene.brush({315, 246}, {570, 246});
    require(area(scene.bodies.at("shelf")) == 0, "the pushed pile must leave an unsupported rim");
    require(!scene.flakes.empty() && scene.flakes.front().position.x >= 550, "powder must form beyond the edge");
    const auto spilled = std::accumulate(scene.flakes.begin(), scene.flakes.end(), 0.f,
        [](float total, const Flake& flake) { return total + flake.mass; });
    require(std::abs(spilled - before) < 0.001f, "powder must preserve the pile's mass");
    scene.setBody("floor", {{{0, 400}, {700, 400}}});
    for (int i = 0; i < 60; ++i) scene.step(0.032f);
    require(area(scene.bodies.at("floor")) >= before - 0.01f, "falling powder must merge with the next drift");

    Scene shrinking(49);
    shrinking.size = {800, 500};
    shrinking.options.enabled = true;
    shrinking.options.rate = 0;
    shrinking.step(0.001f);
    shrinking.flakes.clear();
    shrinking.setBody("window", {{{0, 0}, {400, 0}}}, {150, 160}, {}, true);
    auto& window = shrinking.bodies.at("window");
    for (auto& p : window.samples) {
        if (p.point.x >= 365)
            p.depth = p.target = 4;
    }
    const double topMass = area(window);
    shrinking.setBody("window", {{{0, 0}, {398.4f, 0}}}, {150, 160}, {}, true);
    require(shrinking.clumpsReleased > 0 && std::abs(area(window) + powderMass(shrinking) - topMass) < 0.002,
            "a sub-sample resize should release only the unsupported area");
    require(std::ranges::all_of(shrinking.flakes, [](const Flake& flake) {
        return flake.shape == FlakeShape::Clump && flake.velocity.x > 0;
    }), "snow peels away from the exposed edge as chunks");
    const auto released = shrinking.clumpsReleased;
    shrinking.setBody("window", {{{0, 0}, {420, 0}}}, {150, 160}, {}, true);
    require(shrinking.clumpsReleased == released, "expanding a window does not shed its snow");

    shrinking.setBody("floor", {{{0, 500}, {800, 500}}});
    auto& receiving = shrinking.bodies.at("floor");
    for (auto& p : receiving.samples)
        p.depth = p.target = 1;
    const auto originalFloor = area(receiving);
    shrinking.removeBody("window", true);
    require(shrinking.clumpsReleased > released && std::abs(powderMass(shrinking) - topMass) < 0.002,
            "closing releases the rest of the roof with all its snow");
    for (int i = 0; i < 150; ++i)
        shrinking.step(0.032f);
    require(shrinking.clumpsBroken && std::abs(area(receiving) - originalFloor - topMass) < 0.002,
            "falling clumps must break and all their mass must merge with the floor");

    auto sized = setup();
    sized.setBody("shelf", {{{150, 250}, {650, 250}}});
    require(sized.flakes.empty() && std::abs(area(sized.bodies.at("shelf")) - before) < 0.001,
            "growing the window must preserve snow area");
    sized.setBody("shelf", {{{150, 250}, {300, 250}}});
    require(area(sized.bodies.at("shelf")) == 0 && !sized.flakes.empty(), "snow beyond a resized edge must fall");

    Scene shallow(19);
    shallow.size = {700, 400};
    shallow.options.enabled = true;
    shallow.options.rate = 0;
    shallow.setBody("floor", {{{0, 400}, {700, 400}}});
    shallow.step(0.001f);
    shallow.flakes.clear();
    shallow.flakes.push_back({.position = {350, 397}, .velocity = {0, 60}, .size = 4, .speed = 60});
    shallow.step(0.032f);
    require(std::abs(area(shallow.bodies.at("floor")) - std::numbers::pi_v<float>) < 0.001f,
            "fresh four-pixel flakes must add a quarter of their full area");

    auto beat = setup();
    beat.setBars({{"beat", {{325, 251}, {375, 251}}, 250}});
    beat.step(0.032f);
    beat.setBars({{"beat", {{325, 222}, {375, 222}}, 250}});
    beat.step(0.032f);
    const auto& lifted = beat.bodies.at("shelf").samples;
    require(std::ranges::any_of(lifted, [](const Sample& p) { return p.lift > 10 && p.previousLift == 0; }),
            "rising banks must retain their last height for interpolation");
    require(beat.driftLifts > 0 && beat.barUpdates == 2, "measure bar updates and actual lift separately");
    const auto& flake = beat.flakes.front();
    require(flake.position.y > flake.previousPosition.y, "falling flakes must retain their last position for interpolation");
    std::cout << "Directional brush, edge spill, rejoining, resize and visualizer lift passed\n";
}
