#pragma once

#include "Snow.hpp"

namespace Snow {
struct StrokeSegment {
    Point from, to;

    std::optional<StrokeSegment> clippedTo(Point origin, Point size) const;
};

class CursorStroke {
  public:
    void press(Point position);
    void move(Point position);
    void release(Point position, bool includePosition);
    void interrupt(Point position);
    void cancel();

    const std::vector<StrokeSegment>& segments() const { return pending; }
    void clearSegments() { pending.clear(); }

  private:
    std::optional<Point> anchor;
    bool canJoin = false;
    std::vector<StrokeSegment> pending;
};
}
