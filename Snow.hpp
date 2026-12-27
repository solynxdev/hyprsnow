#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace Snow {
inline constexpr size_t maxFlakes = 7500;
struct Point {
    float x = 0, y = 0;
    bool operator==(const Point&) const = default;
};

struct Edge {
    Point left, right;
    float rx = 0, ry = 0;
    bool operator==(const Edge&) const = default;
    float height(float x) const;
};

struct WindowLedge {
    float width, radius, power, scale;
    bool operator==(const WindowLedge&) const = default;
    std::vector<Edge> edges() const;
};

struct Options {
    bool enabled = false, interactions = true;
    float rate = 1100, minimum = 1.1f, maximum = 4.2f, accumulation = 1, dampingHeight = 48;
};

struct Sample {
    Point point;
    float arc = 0, width = 0, depth = 0, target = 0, lift = 0, velocity = 0, support = 0;
    float previousDepth = 0, previousLift = 0;
    bool brushed = false;
};

struct Body {
    std::vector<Edge> outline;
    std::optional<WindowLedge> windowLedge;
    std::vector<Sample> samples;
    std::vector<Point> polygon;
    Point offset;
    float alpha = 1, top = 0, bottom = 0;
    bool overlay = false, collects = true;
    bool contains(Point point) const;
};

struct Bar {
    std::string id;
    Edge edge;
    float base = 0;
};

enum class FlakeShape { Grain, Crystal, Defocused, Clump };

struct Flake {
    Point position;
    Point velocity;
    float size = 0, opacity = 0, angle = 0, spin = 0, phase = 0,
          drift = 0, speed = 0, age = 0, mass = 0, landing = 0;
    float depth = 0.5f, breakAfter = 0, stretch = 1;
    FlakeShape shape = FlakeShape::Grain;
    Point previousPosition;
    float previousAngle = 0, previousLife = 1;
};

class Scene {
  public:
    explicit Scene(uint32_t seed = std::random_device{}());
    Options options;
    Point size;
    uint64_t barKicks = 0, driftLifts = 0, barUpdates = 0;
    uint64_t brushSegments = 0, brushContacts = 0, brushSpills = 0, clumpsReleased = 0, clumpsBroken = 0;
    double powderSettled = 0;
    size_t barCount() const { return currentBars.size(); }

    std::map<std::string, Body> bodies;
    std::vector<Flake> flakes;

    void setBody(const std::string& id, const std::vector<Edge>& edges, Point offset = {},
                 const std::vector<Point>& polygon = {}, bool overlay = false, bool keepRight = false);
    void removeBody(const std::string& id, bool spill);
    void setBars(const std::vector<Bar>& bars);
    void step(float dt);
    void brush(Point from, Point to);
    void clear();

  private:
    struct Contact {
        Body* body = nullptr;
        float x = 0, time = 2;
        float rise = 0;
    };

    struct ExposedSnow {
        float left, right, height, mass;
    };

    struct FallingClump {
        Point center;
        float width, mass, direction;
    };

    std::mt19937 random;
    std::deque<FallingClump> shedding;
    std::uniform_real_distribution<float> uniform;
    float spawnBudget = 0, windTime = 0;
    std::vector<float> wind;
    bool seeded = false, barsChanged = false;
    float barTop = 0, barBottom = 0;
    std::map<std::string, Bar> previousBars, currentBars;
    std::vector<std::vector<Body*>> bodyColumns;
    std::vector<std::vector<const Bar*>> barColumns;
    std::vector<std::pair<size_t, float>> removedSnow, destinationSnow;

    float unit();
    void snowflake(bool anywhere);
    void release(Point from, float depth, float area, float direction, bool pushed);
    void shed(const std::vector<ExposedSnow>& exposed, float direction);
    void emitClumps();
    void breakClump(size_t index);
    float deposit(Body& body, float x, float size, float mass);
    void updateBanks(float dt);
    void index();
    Contact hit(Point start, Point end);
    bool advance(Flake& flake, float dt);
};
}
