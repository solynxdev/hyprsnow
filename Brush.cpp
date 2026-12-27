#include "Brush.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Snow {
namespace {
Point delta(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}

float dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}

Point at(const StrokeSegment& stroke, float t) {
    return {std::lerp(stroke.from.x, stroke.to.x, t), std::lerp(stroke.from.y, stroke.to.y, t)};
}

bool valid(Point point) {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

float distanceSquared(Point point, const StrokeSegment& segment) {
    const auto line = delta(segment.to, segment.from);
    const float length = dot(line, line);
    const float t = length > 0 ? std::clamp(dot(delta(point, segment.from), line) / length, 0.f, 1.f) : 0;
    const auto error = delta(point, at(segment, t));
    return dot(error, error);
}

bool straightContinuation(const StrokeSegment& earlier, const StrokeSegment& next) {
    const auto first = delta(earlier.to, earlier.from);
    const auto second = delta(next.to, next.from);
    if (earlier.to != next.from || dot(first, second) <= 0)
        return false;
    const auto span = delta(next.to, earlier.from);
    const float deviation = distanceSquared(next.from, {earlier.from, next.to});
    return deviation < 0.000001f || (dot(span, span) <= 18.f * 18.f && deviation <= 0.25f);
}

float distanceToSnow(const StrokeSegment& stroke, const Sample& sample) {
    const float x = sample.point.x;
    const float bottom = sample.point.y - sample.lift;
    const float top = bottom - std::max(sample.depth, sample.target);
    const auto line = delta(stroke.to, stroke.from);
    if (line.x != 0) {
        const float t = (x - stroke.from.x) / line.x;
        const float y = std::lerp(stroke.from.y, stroke.to.y, t);
        if (t >= 0 && t <= 1 && y >= top && y <= bottom)
            return 0;
    }
    const StrokeSegment column{{x, top}, {x, bottom}};
    return std::sqrt(std::min({
        distanceSquared(column.from, stroke), distanceSquared(column.to, stroke),
        distanceSquared(stroke.from, column), distanceSquared(stroke.to, column)
    }));
}

auto sampleAtX(const Body& bank, float x) {
    return std::ranges::lower_bound(bank.samples, x, {}, [](const Sample& p) { return p.point.x; });
}

float projectOnLedge(const Body& bank, Point pointer, float radius) {
    const auto& points = bank.samples;
    const auto closestX = sampleAtX(bank, pointer.x - radius);
    const auto first = closestX == points.begin() ? 0 :
        std::min(static_cast<size_t>(closestX - points.begin() - 1), points.size() - 2);
    float bestDistance = std::numeric_limits<float>::infinity(), arc = 0;
    for (size_t i = first; i + 1 < points.size(); ++i) {
        const auto& a = points[i];
        const auto& b = points[i + 1];
        const StrokeSegment surface{{a.point.x, a.point.y - a.lift}, {b.point.x, b.point.y - b.lift}};
        const auto tangent = delta(surface.to, surface.from);
        const float raw = dot(delta(pointer, surface.from), tangent) / dot(tangent, tangent);
        const float t = std::clamp(raw, 0.f, 1.f);
        const auto error = delta(pointer, at(surface, t));
        const float distance = dot(error, error);
        if (distance < bestDistance) {
            bestDistance = distance;
            const bool pastLeft = i == 0 && raw < 0;
            const bool pastRight = i + 2 == points.size() && raw > 1;
            arc = std::lerp(a.arc, b.arc, pastLeft || pastRight ? raw : t);
        }
        if (b.point.x > pointer.x + radius)
            break;
    }
    return arc;
}
}

std::optional<StrokeSegment> StrokeSegment::clippedTo(Point origin, Point size) const {
    float start = 0, end = 1;
    auto clipAxis = [&](float a, float b, float limit) {
        const float travel = b - a;
        if (travel == 0)
            return a >= 0 && a < limit;
        const float enter = -a / travel;
        const float exit = (limit - a) / travel;
        start = std::max(start, std::min(enter, exit));
        end = std::min(end, std::max(enter, exit));
        return start < end;
    };
    const StrokeSegment local{delta(from, origin), delta(to, origin)};
    if (!clipAxis(local.from.x, local.to.x, size.x) || !clipAxis(local.from.y, local.to.y, size.y))
        return std::nullopt;
    return StrokeSegment{at(local, start), at(local, end)};
}

void CursorStroke::press(Point position) {
    if (!anchor && valid(position)) {
        anchor = position;
        canJoin = false;
    }
}

void CursorStroke::move(Point position) {
    if (!anchor || !valid(position))
        return;
    const auto movement = delta(position, *anchor);
    if (dot(movement, movement) < 0.16f)
        return;
    const StrokeSegment segment{*anchor, position};
    if (canJoin && !pending.empty() && straightContinuation(pending.back(), segment)) {
        pending.back().to = position;
    } else if (pending.size() < 384) {
        pending.push_back(segment);
    }
    canJoin = !pending.empty() && pending.back().to == position;
    anchor = position;
}

void CursorStroke::release(Point position, bool includePosition) {
    if (includePosition)
        move(position);
    anchor.reset();
}

void CursorStroke::interrupt(Point position) {
    if (anchor && valid(position)) {
        anchor = position;
        canJoin = false;
    }
}

void CursorStroke::cancel() {
    anchor.reset();
    pending.clear();
}

void Scene::brush(Point from, Point to) {
    if (!options.enabled || !options.interactions || from == to)
        return;
    ++brushSegments;
    const float radius = std::clamp(options.dampingHeight * 0.55f, 16.f, 40.f);
    const float depthLimit = std::max(3.f, options.dampingHeight * 0.09f);
    for (auto& [id, bank] : bodies) {
        if (!bank.collects || bank.samples.size() < 2)
            continue;
        const StrokeSegment stroke{delta(from, bank.offset), delta(to, bank.offset)};
        const float right = std::max(stroke.from.x, stroke.to.x) + radius;
        auto first = sampleAtX(bank, std::min(stroke.from.x, stroke.to.x) - radius);
        const float top = std::min(stroke.from.y, stroke.to.y) - radius;
        const float bottom = std::max(stroke.from.y, stroke.to.y) + radius;
        removedSnow.clear();
        float mass = 0, contactHeight = 0;
        for (auto p = first; p != bank.samples.end() && p->point.x <= right; ++p) {
            const float base = p->point.y - p->lift;
            if (p->target <= 0 || base < top || base - std::max(p->depth, p->target) > bottom)
                continue;
            const float distance = distanceToSnow(stroke, *p);
            const float pressure = std::clamp((radius - distance) / (radius * 0.45f), 0.f, 1.f);
            if (pressure <= 0)
                continue;
            const float depth = p->target * pressure;
            removedSnow.emplace_back(p - bank.samples.begin(), depth);
            const float amount = depth * p->width;
            mass += amount;
            contactHeight += amount * (base - p->depth);
        }
        if (mass <= 0.00001f)
            continue;

        const float dx = stroke.to.x - stroke.from.x;
        const bool passedLeft = dx < 0 && stroke.to.x <= bank.samples.front().point.x;
        const bool passedRight = dx > 0 && stroke.to.x >= bank.samples.back().point.x;
        const bool passedSide = passedLeft || passedRight;
        const float end = projectOnLedge(bank, stroke.to, radius);
        const float travel = passedSide ? dx : end - projectOnLedge(bank, stroke.from, radius);
        if (std::abs(travel) < 0.15f)
            continue;
        const float direction = travel > 0 ? 1 : -1;
        const auto& rim = direction > 0 ? bank.samples.back() : bank.samples.front();
        const float distanceToRim = passedSide ? 0 : std::max(0.f, direction * (rim.arc - end));

        for (const auto [index, depth] : removedSnow)
            bank.samples[index].target -= depth;

        const float brushLead = radius * 0.64f;
        const float lead = std::min(brushLead, distanceToRim * 0.63f);
        const float front = end + direction * lead;
        const float room = distanceToRim - lead;
        const float preferredReach = std::clamp(42 + mass / depthLimit * 2.15f, 42.f, 360.f);
        auto measureRoom = [&](float reach, bool crowded) {
            const float far = front + direction * reach;
            auto p = std::ranges::lower_bound(bank.samples, std::min(front, far), {}, &Sample::arc);
            destinationSnow.clear();
            float capacity = 0;
            for (; p != bank.samples.end() && p->arc <= std::max(front, far); ++p) {
                const float distance = (p->arc - front) * direction;
                const float nose = std::clamp(distance / (radius * 0.52f), 0.f, 1.f);
                const float tail = reach < room ? std::clamp((reach - distance) / radius, 0.f, 1.f) : 1.f;
                const float mask = nose * tail;
                float depth = depthLimit * mask - p->target;
                if (crowded) {
                    const float fullness = p->target / (2 * depthLimit);
                    const float compression = depthLimit * 0.48f / (1 + fullness * fullness);
                    depth = std::max(depth, compression * mask);
                }
                if (depth > 0) {
                    destinationSnow.emplace_back(p - bank.samples.begin(), depth);
                    capacity += depth * p->width;
                }
            }
            return capacity;
        };
        float capacity = 0;
        if (room > 0) {
            capacity = measureRoom(std::min(room, preferredReach), false);
            if (capacity < mass)
                capacity = measureRoom(std::min({room, preferredReach + 96, 420.f}), true);
        }

        const float placed = std::min(mass, capacity);
        if (placed > 0) {
            for (const auto [index, depth] : destinationSnow) {
                auto& point = bank.samples[index];
                point.target += placed / capacity * depth;
                point.brushed = true;
            }
        }

        // A rounded shoulder can project the pointer back onto the top.
        // The side crossing still means the remaining snow has lost support.
        const float overhang = distanceToRim <= 0 ? 1.f : id == "floor" ? 0.f :
            std::clamp(1 - distanceToRim / brushLead, 0.f, 1.f);
        float spilled = (mass - placed) * overhang;
        if (spilled >= 0.001f && flakes.size() < maxFlakes) {
            const float rimTop = rim.point.y - rim.lift - rim.depth;
            const float departure = std::min(rimTop, contactHeight / mass);
            release({rim.point.x + bank.offset.x + direction * 2, departure + bank.offset.y},
                    rim.depth, spilled, direction, true);
            ++brushSpills;
        } else {
            spilled = 0;
        }
        if (placed > 0 || spilled > 0)
            ++brushContacts;

        const float remainder = std::max(0.f, (mass - placed - spilled) / mass);
        for (const auto [index, depth] : removedSnow) {
            auto& point = bank.samples[index];
            point.target += remainder * depth;
            point.brushed |= remainder < 1;
        }
    }
}
}
