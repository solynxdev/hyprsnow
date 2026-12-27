#include "Snow.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <utility>

namespace Snow {
namespace {
constexpr float grainWidth = 5;
constexpr float driftScale = 0.25f;
constexpr float windBand = 80;
constexpr float tau = 2 * std::numbers::pi_v<float>;
constexpr float cellWidth = 64;

float crest(const Sample& sample) {
    return sample.point.y - sample.depth - sample.lift;
}

auto atX(auto& points, float x) {
    return std::lower_bound(points.begin(), points.end(), x, [](const Sample& point, float x) { return point.point.x < x; });
}

}

float Edge::height(float x) const {
    const float y = std::lerp(left.y, right.y, (x - left.x) / (right.x - left.x));
    if (rx <= 0 || ry <= 0)
        return y;
    const float corner = std::clamp(1 - std::min(x - left.x, right.x - x) / rx, 0.f, 1.f);
    return y + ry * (1 - std::sqrt(1 - corner * corner));
}

std::vector<Edge> WindowLedge::edges() const {
    if (radius < 0.5f)
        return {{{0, 0}, {width, 0}}};

    const float exponent = 2 / power;
    const float maxError = 0.16f / std::max(1.f, scale);
    std::vector<Point> corner{{0, radius}};
    auto subdivide = [&](auto& self, float start, float end, Point a, Point b, int remaining) -> void {
        const float angle = (start + end) / 2;
        const Point mid{radius * (1 - std::pow(std::cos(angle), exponent)),
                        radius * (1 - std::pow(std::sin(angle), exponent))};
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float error = std::abs(dx * (mid.y - a.y) - dy * (mid.x - a.x)) / std::hypot(dx, dy);
        if (remaining && error > maxError) {
            self(self, start, angle, a, mid, remaining - 1);
            self(self, angle, end, mid, b, remaining - 1);
        } else if (b.x - corner.back().x > 0.001f) {
            corner.push_back(b);
        }
    };
    subdivide(subdivide, 0, std::numbers::pi_v<float> / 2, corner.front(), {radius, 0}, 8);

    std::vector<Edge> result;
    result.reserve(2 * corner.size());
    for (size_t i = 1; i < corner.size(); ++i)
        result.push_back({corner[i - 1], corner[i]});
    if (width > 2 * radius)
        result.push_back({{radius, 0}, {width - radius, 0}});
    for (size_t i = corner.size() - 1; i > 0; --i)
        result.push_back({{width - corner[i].x, corner[i].y},
                          {width - corner[i - 1].x, corner[i - 1].y}});
    return result;
}

bool Body::contains(Point p) const {
    p.x -= offset.x;
    p.y -= offset.y;
    if (polygon.empty())
        return false;
    bool inside = false;
    for (size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
        const auto [x1, y1] = polygon[i];
        const auto [x2, y2] = polygon[j];
        if ((y1 > p.y) != (y2 > p.y) && p.x < x1 + (x2 - x1) * (p.y - y1) / (y2 - y1))
            inside = !inside;
    }
    return inside;
}

Scene::Scene(uint32_t seed) : random(seed) {}

float Scene::unit() {
    return uniform(random);
}

void Scene::snowflake(bool anywhere) {
    if (flakes.size() == maxFlakes)
        return;
    const float depth = unit();
    const float grain = std::lerp(options.minimum, options.maximum, depth);
    const auto shape = depth > 0.94f ? FlakeShape::Defocused :
        (depth > 0.65f && unit() < 0.65f) ? FlakeShape::Crystal : FlakeShape::Grain;
    const bool crystal = shape == FlakeShape::Crystal;
    const float scale = shape == FlakeShape::Defocused ? 2.35f : crystal ? 1.8f : std::lerp(0.64f, 1.12f, depth);
    const float diameter = grain * scale;
    const float phase = unit() * tau;
    flakes.push_back({
        .position = {unit() * size.x, anywhere ? unit() * size.y : -diameter},
        .size = diameter,
        .opacity = shape == FlakeShape::Defocused ? 0.31f : std::lerp(0.22f, 0.94f, depth),
        .angle = phase,
        .spin = crystal ? (unit() < 0.5f ? -1.f : 1.f) * (0.44f + unit() * 0.62f) : 0,
        .phase = phase, .drift = std::lerp(4.f, 16.f, depth) + unit() * 3,
        .speed = std::lerp(30.f, 73.f, depth) + unit() * 9,
        .depth = depth, .shape = shape
    });
    auto& flake = flakes.back();
    flake.velocity.y = flake.speed * std::max(1.f, size.y / 1080);
    flake.previousPosition = flake.position;
    flake.previousAngle = flake.angle;
}

void Scene::release(Point from, float depth, float area, float direction, bool pushed) {
    if (area < 0.001f)
        return;
    const unsigned count = std::min<size_t>(maxFlakes - flakes.size(),
        std::clamp<unsigned>(std::ceil(area / std::max(5.f, depth)), 1, 24));
    float remaining = area;
    for (unsigned i = 0; i < count && flakes.size() < maxFlakes; ++i) {
        const float mass = i + 1 == count ? remaining : remaining / (count - i) * (0.6f + 0.65f * unit());
        remaining -= mass;
        flakes.push_back({
            .position = {from.x + direction * unit() * 5, from.y + 1},
            .velocity = {direction * (26 + unit() * 92), pushed ? 12 + unit() * 36 : 28},
            .size = std::clamp(2 * std::sqrt(mass / std::numbers::pi_v<float>), 0.7f, 7.f),
            .opacity = 0.73f + unit() * 0.2f, .mass = mass
        });
        flakes.back().previousPosition = flakes.back().position;
    }
}

void Scene::shed(const std::vector<ExposedSnow>& exposed, float direction) {
    for (size_t i = 0; i < exposed.size();) {
        const float first = exposed[i].left;
        const float span = 9 + unit() * 12;
        float right = first;
        float weightedX = 0, weightedY = 0, mass = 0;
        do {
            const auto& patch = exposed[i++];
            weightedX += (patch.left + patch.right) * 0.5f * patch.mass;
            weightedY += patch.height * patch.mass;
            mass += patch.mass;
            right = patch.right;
        } while (i < exposed.size() && exposed[i].right - first <= span && exposed[i].left - right < 5);
        if (mass > 0)
            shedding.push_back({{weightedX / mass, weightedY / mass}, right - first, mass, direction});
    }
    emitClumps();
}

void Scene::emitClumps() {
    while (!shedding.empty() && flakes.size() < maxFlakes) {
        const auto clump = shedding.front();
        shedding.pop_front();
        const float thickness = clump.mass / std::max(1.f, clump.width);
        const float size = std::clamp(1.8f + thickness * 1.5f, 1.8f, 8.f);
        const float angle = (unit() - 0.5f) * 0.32f;
        flakes.push_back({
            .position = clump.center,
            .velocity = {clump.direction * (18 + unit() * 30) + (unit() - 0.5f) * 28, 6 + unit() * 14},
            .size = size, .opacity = 0.73f + unit() * 0.22f, .angle = angle,
            .spin = (unit() - 0.5f) * 5, .phase = unit() * tau, .drift = 9 + unit() * 14,
            .speed = 390 + unit() * 120, .age = -unit() * 0.09f, .mass = clump.mass,
            .depth = 0.7f, .breakAfter = 0.08f + unit() * 0.14f,
            .stretch = std::clamp(clump.width / size, 1.1f, 5.5f), .shape = FlakeShape::Clump,
            .previousPosition = clump.center, .previousAngle = angle
        });
        ++clumpsReleased;
    }
}

void Scene::breakClump(size_t index) {
    const auto parent = flakes[index];
    const size_t count = std::min<size_t>(1 + maxFlakes - flakes.size(), parent.mass > 8 ? 5 : 3);
    if (count < 2)
        return;
    float remaining = parent.mass;
    for (size_t i = 0; i < count; ++i) {
        const float mass = i + 1 == count ? remaining :
            remaining / (count - i) * (0.52f + unit() * 0.83f);
        remaining -= mass;
        const float offset = (static_cast<float>(i) / (count - 1) - 0.5f);
        const Point origin{parent.position.x + offset * parent.size * parent.stretch * 0.82f,
                           parent.position.y + parent.size * (unit() - 0.5f) * 0.7f};
        const float diameter = std::clamp(2 * std::sqrt(mass / std::numbers::pi_v<float>), 0.8f, 6.f);
        const bool chip = diameter > 2.5f && i % 2 == 0;
        const float angle = unit() * tau;
        auto fragment = Flake{
            .position = origin,
            .velocity = {parent.velocity.x + offset * (45 + unit() * 36), parent.velocity.y * (0.76f + unit() * 0.32f)},
            .size = diameter, .opacity = parent.opacity * (0.75f + unit() * 0.22f),
            .angle = angle, .spin = (unit() - 0.5f) * 7, .phase = unit() * tau, .drift = 14 + unit() * 19,
            .speed = (chip ? 310.f : 165.f) + unit() * 100, .mass = mass, .depth = 0.55f,
            .stretch = chip ? 1.3f : 1.f, .shape = chip ? FlakeShape::Clump : FlakeShape::Grain,
            .previousPosition = parent.position, .previousAngle = angle
        };
        if (i == 0)
            flakes[index] = fragment;
        else
            flakes.push_back(fragment);
    }
    ++clumpsBroken;
}

void Scene::setBody(const std::string& id, const std::vector<Edge>& edges, Point offset,
                    const std::vector<Point>& polygon, bool overlay, bool keepRight) {
    if (edges.empty())
        return;
    auto& bank = bodies[id];
    const auto previousOffset = bank.offset;
    bank.offset = offset;
    bank.overlay = overlay;
    bank.polygon = polygon;
    if (bank.outline == edges)
        return;

    auto old = std::move(bank.samples);
    bank.outline = edges;
    const float left = edges.front().left.x, right = edges.back().right.x;
    if (right <= left)
        return;

    const size_t count = std::clamp<size_t>(std::ceil((right - left) / grainWidth), 1, 2500);
    const float spacing = (right - left) / count;
    bank.samples.reserve(count + edges.size());
    bank.samples.push_back({edges.front().left});
    for (const auto& edge : edges) {
        const float from = std::max(edge.left.x, bank.samples.back().point.x);
        const float span = edge.right.x - from;
        if (span <= 0)
            continue;
        const size_t sections = std::max<size_t>(1, std::ceil(span / spacing));
        for (size_t i = 1; i <= sections; ++i) {
            const float x = std::lerp(from, edge.right.x, static_cast<float>(i) / sections);
            const Point point{x, edge.height(x)};
            const auto& previous = bank.samples.back();
            const float arc = previous.arc + std::hypot(x - previous.point.x, point.y - previous.point.y);
            bank.samples.push_back({point, arc});
        }
    }
    for (size_t i = 1; i < bank.samples.size(); ++i) {
        auto& previous = bank.samples[i - 1];
        auto& current = bank.samples[i];
        const float halfWidth = (current.point.x - previous.point.x) / 2;
        previous.width += halfWidth;
        current.width += halfWidth;
    }
    // Keep each old sample's area. A resize can expose snow on either edge.
    const float shift = keepRight && !old.empty() ? right - old.back().point.x : 0;
    std::vector<ExposedSnow> leftSpill, rightSpill;
    for (size_t i = 0; i < old.size(); ++i) {
        const auto& point = old[i];
        if (point.target <= 0 && point.depth <= 0)
            continue;
        float retainedWidth = point.width;
        float x = point.point.x + shift;
        if (overlay) {
            const float lo = i > 0 ? std::midpoint(old[i - 1].point.x, point.point.x) : point.point.x;
            const float hi = i + 1 < old.size() ? std::midpoint(point.point.x, old[i + 1].point.x) : point.point.x;
            const float clippedLeft = std::clamp(left - shift, lo, hi);
            const float clippedRight = std::clamp(right - shift, clippedLeft, hi);
            const float y = crest(point) + point.depth * 0.42f + previousOffset.y;
            if (clippedLeft > lo && point.target > 0)
                leftSpill.push_back({lo + previousOffset.x, clippedLeft + previousOffset.x, y, (clippedLeft - lo) * point.target});
            if (clippedRight < hi && point.target > 0)
                rightSpill.push_back({clippedRight + previousOffset.x, hi + previousOffset.x, y, (hi - clippedRight) * point.target});
            retainedWidth = clippedRight - clippedLeft;
            if (retainedWidth <= 0)
                continue;
            x = std::clamp(x, left, right);
        } else if (x < left || x > right) {
            release({point.point.x + previousOffset.x, crest(point) + previousOffset.y},
                    point.depth, point.target * point.width, 0, false);
            continue;
        }
        auto next = atX(bank.samples, x);
        if (next == bank.samples.end()) --next;
        if (next == bank.samples.begin()) {
            next->target += point.target * retainedWidth / next->width;
            next->depth += point.depth * retainedWidth / next->width;
        } else {
            auto previous = next - 1;
            const float fraction = (x - previous->point.x) / (next->point.x - previous->point.x);
            next->target += fraction * point.target * retainedWidth / next->width;
            next->depth += fraction * point.depth * retainedWidth / next->width;
            previous->target += (1 - fraction) * point.target * retainedWidth / previous->width;
            previous->depth += (1 - fraction) * point.depth * retainedWidth / previous->width;
        }
    }
    shed(leftSpill, -1);
    shed(rightSpill, 1);
    for (auto& point : bank.samples)
        point.previousDepth = point.depth;
}

void Scene::removeBody(const std::string& id, bool spill) {
    const auto body = bodies.find(id);
    if (body == bodies.end())
        return;
    const auto& bank = body->second;
    if (spill && bank.overlay) {
        std::vector<ExposedSnow> exposed;
        for (size_t i = 0; i < bank.samples.size(); ++i) {
            const auto& p = bank.samples[i];
            if (p.target <= 0)
                continue;
            const float left = i > 0 ? std::midpoint(bank.samples[i - 1].point.x, p.point.x) : p.point.x;
            const float right = i + 1 < bank.samples.size() ? std::midpoint(p.point.x, bank.samples[i + 1].point.x) : p.point.x;
            exposed.push_back({left + bank.offset.x, right + bank.offset.x,
                crest(p) + p.depth * 0.42f + bank.offset.y, p.target * p.width});
        }
        shed(exposed, 0);
    } else if (spill) {
        for (const auto& p : bank.samples)
            release({p.point.x + bank.offset.x, crest(p) + bank.offset.y}, p.depth,
                    p.target * p.width, 0, false);
    }
    bodies.erase(body);
}

void Scene::setBars(const std::vector<Bar>& bars) {
    currentBars.clear();
    barTop = std::numeric_limits<float>::infinity();
    barBottom = -barTop;
    for (const auto& bar : bars) {
        auto previous = previousBars.find(bar.id);
        const Edge& old = previous == previousBars.end() ? bar.edge : previous->second.edge;
        barTop = std::min({barTop, bar.edge.left.y, bar.edge.right.y, old.left.y, old.right.y});
        barBottom = std::max({barBottom, bar.edge.left.y + bar.edge.ry, bar.edge.right.y + bar.edge.ry,
                             old.left.y + old.ry, old.right.y + old.ry});
        currentBars.emplace(bar.id, bar);
    }
    barsChanged = true;
    ++barUpdates;
}

float Scene::deposit(Body& bank, float x, float size, float mass) {
    const float radius = 7 + size;
    auto start = atX(bank.samples, x - radius);
    float weight = 0;
    for (auto it = start; it != bank.samples.end() && it->point.x < x + radius; ++it)
        weight += (1 - std::abs(it->point.x - x) / radius) * it->width;
    if (weight <= 0)
        return mass;

    const float supply = mass > 0 ? mass : std::numbers::pi_v<float> * size * size / 4 * options.accumulation * driftScale;
    for (auto it = start; it != bank.samples.end() && it->point.x < x + radius; ++it) {
        const float load = supply * (1 - std::abs(it->point.x - x) / radius) / weight;
        const float fullness = it->target / (options.dampingHeight * driftScale);
        it->target += mass > 0 ? load : load / (1 + 9 * fullness * fullness * fullness);
    }
    return 0;
}

void Scene::index() {
    const int count = std::max(1, static_cast<int>(std::ceil(size.x / cellWidth)));
    bodyColumns.resize(count);
    barColumns.resize(count);
    for (auto& column : bodyColumns) column.clear();
    for (auto& column : barColumns) column.clear();
    auto interval = [count](float left, float right) {
        return std::pair{std::max(0, static_cast<int>(std::floor(left / cellWidth))),
                         std::min(count - 1, static_cast<int>(std::floor(right / cellWidth)))};
    };
    for (auto& [id, body] : bodies) {
        if (!body.collects || body.samples.size() < 2)
            continue;
        const auto [first, last] = interval(body.samples.front().point.x + body.offset.x, body.samples.back().point.x + body.offset.x);
        for (int index = first; index <= last; ++index) bodyColumns[index].push_back(&body);
    }
    for (const auto& [id, bar] : currentBars) {
        const auto [first, last] = interval(bar.edge.left.x, bar.edge.right.x);
        for (int index = first; index <= last; ++index) barColumns[index].push_back(&bar);
    }
}

Scene::Contact Scene::hit(Point from, Point to) {
    Contact best;
    if (bodyColumns.empty())
        return best;
    const int last = static_cast<int>(bodyColumns.size()) - 1;
    const int column = std::clamp(static_cast<int>(to.x / cellWidth), 0, last);
    for (auto* bank : bodyColumns[column]) {
        if (to.y < bank->top + bank->offset.y || from.y >= bank->bottom + bank->offset.y + 2)
            continue;
        const float x = to.x - bank->offset.x;
        auto next = atX(bank->samples, x);
        if (next == bank->samples.begin() || next == bank->samples.end())
            continue;
        const auto& previous = *(next - 1);
        const float t = (x - previous.point.x) / (next->point.x - previous.point.x);
        const float top = std::lerp(crest(previous), crest(*next), t) + bank->offset.y;
        if (to.y >= top && (from.y <= top || from.y < top + 2) && to.y >= from.y) {
            const float contact = std::clamp((top - from.y) / std::max(0.001f, to.y - from.y), 0.f, 1.f);
            if (contact < best.time)
                best = {bank, x, contact};
        }
    }
    if (!barsChanged || from.y > barBottom || to.y < barTop)
        return best;
    for (const auto* bar : barColumns[column]) {
        const auto& edge = bar->edge;
        if (to.x < edge.left.x || to.x > edge.right.x)
            continue;
        const auto found = previousBars.find(bar->id);
        const float top = edge.height(to.x);
        const float old = found == previousBars.end() ? top : found->second.edge.height(to.x);
        const float travel = to.y - from.y + old - top;
        if (old - top > 1.8f && from.y <= old && to.y >= top && travel > 0) {
            const float contact = (old - from.y) / travel;
            if (contact < best.time)
                best = {nullptr, to.x, contact, old - top};
        }
    }
    return best;
}

bool Scene::advance(Flake& flake, float dt) {
    flake.previousPosition = flake.position;
    flake.previousAngle = flake.angle;
    flake.previousLife = flake.landing > 0 ? flake.landing / 0.24f : 1;
    if (flake.landing > 0) {
        flake.landing -= dt;
        return flake.landing > 0;
    }
    flake.age += dt;
    if (flake.age < 0)
        return true;
    flake.angle += flake.spin * dt;
    const auto previous = flake.position;
    const float scale = std::max(1.f, size.y / 1080);
    const float speed = (flake.mass > 0 && flake.speed <= 0 ? 760 : flake.speed) * scale;
    flake.velocity.y = flake.mass > 0 || flake.velocity.y < speed
        ? std::min(speed, flake.velocity.y + (flake.mass > 0 ? 980 : 440) * scale * dt) : speed;
    const float band = std::clamp(previous.y / windBand, 0.f, static_cast<float>(wind.size() - 2));
    const auto index = static_cast<size_t>(band);
    const float gust = std::lerp(wind[index], wind[index + 1], band - index);
    const float drift = std::sin(flake.phase + flake.age * (0.9f + flake.depth * 0.34f)) * flake.drift
        + gust * (0.4f + flake.depth * 0.7f);
    const Point next{previous.x + (drift + flake.velocity.x) * dt, previous.y + flake.velocity.y * dt};
    if (flake.velocity.x != 0)
        flake.velocity.x *= std::exp(-1.65f * dt);

    if (options.interactions) {
        const float radius = flake.size / 2;
        const auto contact = hit({previous.x, previous.y + radius}, {next.x, next.y + radius});
        if (contact.rise > 0) {
            ++barKicks;
            flake.velocity.y = -std::min(430 * scale, 65 + contact.rise * 0.45f / dt) * (0.7f + unit() * 0.6f);
            flake.velocity.x += (unit() - 0.5f) * 72;
            flake.position = {next.x, std::lerp(previous.y, next.y, contact.time)};
            return true;
        }
        if (contact.body) {
            const float remaining = deposit(*contact.body, contact.x, flake.size, flake.mass);
            if (remaining <= 0) {
                powderSettled += flake.mass;
                flake.landing = 0.24f;
                flake.position = {std::lerp(previous.x, next.x, contact.time), std::lerp(previous.y, next.y, contact.time)};
                return true;
            }
        }
    }
    flake.position = next;
    return next.y < size.y + flake.size && next.x >= -flake.size * 2 && next.x <= size.x + flake.size * 2;
}

void Scene::updateBanks(float dt) {
    if (!options.interactions)
        return;
    for (const auto& [id, bar] : currentBars) {
        const auto old = previousBars.find(id);
        if (old == previousBars.end())
            continue;
        const float radius = std::max(18.f, (bar.edge.right.x - bar.edge.left.x) * 0.8f);
        for (auto& [key, body] : bodies) {
            if (body.overlay || !body.collects)
                continue;
            const float left = bar.edge.left.x - body.offset.x - radius;
            const float right = bar.edge.right.x - body.offset.x + radius;
            for (auto p = atX(body.samples, left); p != body.samples.end() && p->point.x <= right; ++p) {
                const float worldY = p->point.y + body.offset.y;
                if (p->depth < 0.3f || worldY > bar.base + 24)
                    continue;
                const float x = p->point.x + body.offset.x;
                const float center = std::clamp(x, bar.edge.left.x, bar.edge.right.x);
                const float t = 1 - std::abs(center - x) / radius;
                const float weight = t * t * (3 - 2 * t);
                const float now = (worldY - bar.edge.height(center)) * weight;
                const float was = (worldY - old->second.edge.height(center)) * weight;
                if (now > 0 && (p->lift > 0 || was < 2 || now - was > 1.1f))
                    p->support = std::max(p->support, now);
            }
        }
    }
    const float blend = 1 - std::exp(-16 * dt), brushBlend = 1 - std::exp(-46 * dt);
    for (auto& [id, bank] : bodies) {
        if (!bank.collects)
            continue;
        bank.top = std::numeric_limits<float>::infinity();
        bank.bottom = -bank.top;
        for (auto& p : bank.samples) {
            p.previousDepth = p.depth;
            p.previousLift = p.lift;
            if (std::abs(p.target - p.depth) < 0.05f) {
                p.depth = p.target;
                p.brushed = false;
            } else {
                p.depth = std::lerp(p.depth, p.target, p.brushed ? brushBlend : blend);
            }
            const float falling = p.lift + (p.velocity - 490 * dt) * dt;
            if (p.support > 0 && p.support >= falling) {
                if (p.support > p.lift + 0.75f)
                    ++driftLifts;
                p.velocity = std::clamp((p.support - p.lift) / dt, 0.f, 140.f);
                p.lift = p.support;
            } else {
                p.lift = std::max(0.f, falling);
                p.velocity = p.lift > 0 ? p.velocity - 980 * dt : 0;
            }
            p.support = 0;
            bank.top = std::min(bank.top, crest(p));
            bank.bottom = std::max(bank.bottom, crest(p));
        }
    }
}

void Scene::step(float dt) {
    if (!options.enabled || dt <= 0 || size.x <= 0 || size.y <= 0)
        return;
    if (!seeded) {
        for (int i = 0; i < std::clamp<int>((size.x * size.y) / 26000, 24, 112); ++i)
            snowflake(true);
        seeded = true;
    }
    windTime += dt;
    wind.resize(static_cast<size_t>(std::ceil(size.y / windBand)) + 2);
    for (size_t i = 0; i < wind.size(); ++i) {
        const float height = static_cast<float>(i);
        wind[i] = 12.f * std::sin(windTime * 0.55f - height * 0.24f)
            + 5.f * std::sin(windTime * 1.23f + height * 0.57f);
    }
    updateBanks(dt);
    if (options.interactions)
        index();
    emitClumps();
    for (size_t i = flakes.size(); i > 0;) {
        --i;
        if (!advance(flakes[i], dt)) {
            flakes[i] = flakes.back();
            flakes.pop_back();
        } else if (flakes[i].breakAfter > 0 && flakes[i].age >= flakes[i].breakAfter && flakes[i].landing == 0) {
            breakClump(i);
        }
    }
    spawnBudget += dt * options.rate / 60;
    while (spawnBudget >= 1) {
        snowflake(false);
        --spawnBudget;
    }
    if (barsChanged) {
        previousBars = currentBars;
        barsChanged = false;
    }
}

void Scene::clear() {
    flakes.clear();
    shedding.clear();
    bodies.clear();
    setBars({});
    previousBars.clear();
    spawnBudget = 0;
    seeded = false;
    windTime = 0;
}
}
