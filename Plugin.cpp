#include "Brush.hpp"
#include "Paint.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <linux/input-event-codes.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <nlohmann/json.hpp>
#include <set>

namespace {
using namespace Snow;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr int protocol = 1;
constexpr size_t messageLimit = 256 * 1024;
constexpr auto physicsInterval = std::chrono::milliseconds(32);

struct Output {
    Scene snow;
    bool allowed = true, active = false, painted = false;
    std::set<std::string> widgetIds, windowIds, paintedWindows;
    std::optional<CBox> covered;
    Clock::time_point lastStep, nextFrame;
    uint64_t frames = 0, steps = 0;
};

Point point(const Vector2D& vec) {
    return {static_cast<float>(vec.x), static_cast<float>(vec.y)};
}

float number(const Json& value, float minimum, float maximum) {
    const auto result = value.get<float>();
    if (!std::isfinite(result) || result < minimum || result > maximum)
        throw std::invalid_argument("snow value out of range");
    return result;
}

Edge edge(const Json& data) {
    if (!data.is_array() || data.size() < 4)
        throw std::invalid_argument("invalid snow edge");
    const float x1 = number(data[0], -65536, 65536), x2 = number(data[1], -65536, 65536);
    if (x2 <= x1)
        throw std::invalid_argument("snow edge points must be ordered");
    return {{x1, number(data[2], -65536, 65536)}, {x2, number(data[3], -65536, 65536)},
            data.size() > 4 ? number(data[4], 0, 1024) : 0, data.size() > 5 ? number(data[5], 0, 1024) : 0};
}

struct Plugin {
    explicit Plugin(HANDLE handle);
    ~Plugin();
    void tick();
    void render(const Event::SRenderStageEvent& frame);
    void syncWindows(Output& output, const PHLMONITOR& monitor);
    void wake(int delay = 1);
    void apply(const Json& data);
    void acceptConnection();
    bool readConnection();
    std::string status() const;

    Paint paint;
    Options options, standalone;
    std::map<std::string, Output> outputs;
    SP<Config::Values::CBoolValue> nativeEnabled;
    CursorStroke cursor;
    bool owned = false;
    Clock::time_point nextPhysics;
    HANDLE handle;
    SP<IPC::Socket1::SCommand> statusCommand;
    CHyprSignalListener rendered, mouseMove, button, closeWindow, monitorRemoved, monitorLayoutChanged, configReloaded;
    wl_event_source *timer = nullptr, *listener = nullptr, *reader = nullptr;
    int server = -1, client = -1;
    std::string path, buffer;

    void disconnect();
    void startSocket();
};

Plugin::Plugin(HANDLE handle) : handle(handle) {
    auto& events = Event::bus()->m_events;
    nativeEnabled = makeShared<Config::Values::CBoolValue>("plugin:hyprsnow:enabled", "Enable standalone snowfall", false);
    if (!HyprlandAPI::addConfigValueV2(handle, nativeEnabled))
        throw std::runtime_error("could not register hyprsnow settings");
    timer = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, [](void* data) {
        static_cast<Plugin*>(data)->tick();
        return 0;
    }, this);
    if (!timer)
        throw std::runtime_error("could not create hyprsnow timer");

    rendered = events.render.stage.listen([this](const auto& stage) { render(stage); });
    mouseMove = events.input.mouse.move.listen([this](const Vector2D& pos, Event::SCallbackInfo& info) {
        if (info.cancelled)
            cursor.interrupt(point(pos));
        else
            cursor.move(point(pos));
    });
    button = events.input.mouse.button.listen([this](const IPointer::SButtonEvent& event, Event::SCallbackInfo& info) {
        if (event.button != BTN_LEFT)
            return;
        const auto position = point(g_pInputManager->getMouseCoordsInternal());
        if (event.state == WL_POINTER_BUTTON_STATE_RELEASED) {
            cursor.release(position, !info.cancelled);
        } else if (options.enabled && options.interactions && !info.cancelled &&
                   !g_pSessionLockManager->isSessionLocked()) {
            cursor.press(position);
        }
    });
    closeWindow = events.window.close.listen([this](const PHLWINDOW& window) {
        const auto id = "window/" + std::to_string(window->metadata().stableID());
        for (auto& [name, output] : outputs) {
            const auto bank = output.snow.bodies.find(id);
            if (bank != output.snow.bodies.end())
                output.snow.removeBody(id, output.active && bank->second.collects);
            output.windowIds.erase(id);
        }
    });
    monitorRemoved = events.monitor.removed.listen([this](const PHLMONITOR& monitor) { outputs.erase(monitor->m_name); });
    monitorLayoutChanged = events.monitor.layoutChanged.listen([this]() { cursor.cancel(); });
    configReloaded = events.config.reloaded.listen([this]() { wake(); });
    statusCommand = HyprlandAPI::registerHyprCtlCommand(handle, {
        "hyprsnow:status", IPC::Socket1::COMMAND_MATCH_EXACT,
        [this](const IPC::Socket1::SRequest&) { return IPC::Socket1::SResponse{status()}; }
    });
    startSocket();
    wake();
}

Plugin::~Plugin() {
    if (statusCommand) HyprlandAPI::unregisterHyprCtlCommand(handle, statusCommand);
    if (timer) wl_event_source_remove(timer);
    timer = nullptr;
    disconnect();
    if (listener) wl_event_source_remove(listener);
    if (server >= 0) ::close(server);
    if (!path.empty()) ::unlink(path.c_str());
    if (g_pHyprRenderer) {
        for (const auto& monitor : State::monitorState()->monitors())
            g_pHyprRenderer->damageMonitor(monitor);
        paint.reset();
    }
}

void Plugin::wake(int delay) {
    if (timer) wl_event_source_timer_update(timer, delay);
}

void Plugin::syncWindows(Output& output, const PHLMONITOR& monitor) {
    auto& bodies = output.snow.bodies;
    output.covered.reset();
    for (const auto& id : output.windowIds) {
        if (auto found = bodies.find(id); found != bodies.end()) found->second.collects = false;
    }
    for (const auto& window : Desktop::windowState()->windows()) {
        if (!window->mapped() || window->isHidden() || window->m_monitor.lock() != monitor)
            continue;
        const auto presentation = window->presentation().renderPresentation();
        if (!presentation.alphaVisible)
            continue;
        const auto bounds = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const float border = window->presentation().borderSize();
        const float width = bounds.w + 2 * border;
        if (width <= 0) continue;
        const float radius = std::min({static_cast<float>(bounds.h) / 2, width / 2, window->presentation().rounding() + border});
        const auto origin = point(Vector2D(bounds.x - border, bounds.y - border) + presentation.workspaceOffset +
                                  presentation.floatingOffset - monitor->m_position);
        const auto id = "window/" + std::to_string(window->metadata().stableID());
        if (!bodies.contains(id)) {
            for (auto& [name, other] : outputs) {
                if (&other == &output || !other.windowIds.erase(id))
                    continue;
                output.snow.bodies.insert(other.snow.bodies.extract(id));
                break;
            }
        }
        const auto found = bodies.find(id);
        const bool keepRight = found != bodies.end() && !found->second.samples.empty()
            && std::abs(found->second.offset.x + found->second.samples.back().point.x - origin.x - width) < 1;
        const WindowLedge shape{width, radius, std::max(1.f, window->presentation().roundingPower()), monitor->m_scale};
        if (found == bodies.end() || found->second.windowLedge != shape) {
            output.snow.setBody(id, shape.edges(), origin, {}, true, keepRight);
            bodies.at(id).windowLedge = shape;
        }
        auto& body = bodies.at(id);
        body.offset = origin;
        body.alpha = presentation.fadeAlpha * presentation.workspaceAlpha;
        body.collects = window->m_workspace == monitor->m_activeWorkspace || window->m_workspace == monitor->m_activeSpecialWorkspace ||
                        (window->m_workspace && window->m_workspace->visible());
        output.windowIds.insert(id);
        if (body.collects && window->presentation().opaque(presentation)) {
            const float inset = radius + 2;
            const CBox interior{monitor->m_position.x + origin.x + inset, monitor->m_position.y + origin.y + inset,
                bounds.w - 2 * inset, bounds.h - 2 * inset};
            if (interior.w > 0 && interior.h > 0 &&
                    (!output.covered || interior.w * interior.h > output.covered->w * output.covered->h))
                output.covered = interior;
        }
    }
}

void Plugin::tick() {
    using Seconds = std::chrono::duration<float>;
    const auto now = Clock::now();
    const bool simulate = now >= nextPhysics;
    if (simulate)
        nextPhysics = now + physicsInterval;
    if (!owned) {
        standalone.enabled = nativeEnabled->value();
        options = standalone;
    }
    auto nextWake = now + std::chrono::milliseconds(200);
    const bool locked = g_pSessionLockManager->isSessionLocked();
    if (locked || !options.enabled || !options.interactions)
        cursor.cancel();
    for (const auto& monitor : State::monitorState()->monitors()) {
        auto& output = outputs[monitor->m_name];
        const bool active = options.enabled && output.allowed && monitor->m_dpmsStatus && !monitor->isMirror()
            && !locked && !Fullscreen::controller()->hasFullscreen(monitor);
        if (!active) {
            if (output.active) g_pHyprRenderer->damageMonitor(monitor);
            output.active = false;
            output.lastStep = {};
            if (!options.enabled && !output.snow.flakes.empty()) {
                output.snow.clear();
                output.widgetIds.clear();
                output.windowIds.clear();
            }
            continue;
        }
        output.active = true;
        auto& snow = output.snow;
        if (simulate || output.lastStep == Clock::time_point{}) {
            const float dt = output.lastStep == Clock::time_point{} ? Seconds(physicsInterval).count()
                : std::clamp(Seconds(now - output.lastStep).count(), 0.001f, 0.065f);
            output.lastStep = now;
            ++output.steps;
            snow.options = options;
            snow.size = point(monitor->m_size);
            if (options.interactions && snow.size.x > 0) {
                snow.setBody("floor", {{{0, snow.size.y}, {snow.size.x, snow.size.y}}});
                syncWindows(output, monitor);
            } else {
                output.covered.reset();
            }
            if (simulate) {
                const auto origin = point(monitor->m_position);
                for (const auto& segment : cursor.segments()) {
                    if (auto local = segment.clippedTo(origin, snow.size))
                        snow.brush(local->from, local->to);
                }
            }
            snow.step(dt);
        }

        // Render every refresh up to 90 Hz. On faster displays, use an
        // integer divisor of refresh so frames can be presented evenly.
        const float refresh = std::max(24.f, monitor->m_refreshRate);
        const auto period = std::chrono::duration_cast<Clock::duration>(Seconds(std::ceil(refresh / 90) / refresh));
        if (now >= output.nextFrame) {
            output.nextFrame = now - output.nextFrame > period ? now + period : output.nextFrame + period;
            if (output.covered) {
                auto damage = CRegion{monitor->m_position.x, monitor->m_position.y, monitor->m_size.x, monitor->m_size.y};
                damage.subtract(CRegion{*output.covered});
                g_pHyprRenderer->damageRegion(damage);
            } else {
                g_pHyprRenderer->damageMonitor(monitor);
            }
        }
        nextWake = std::min({nextWake, output.nextFrame, nextPhysics});
    }
    if (simulate)
        cursor.clearSegments();
    if (options.enabled)
        wake(std::max(1, static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(nextWake - now).count())));
}

std::string Plugin::status() const {
    Json state{{"shellConnected", owned}, {"outputs", Json::array()}};
    for (const auto& [name, output] : outputs) {
        state["outputs"].push_back({
            {"name", name}, {"active", output.active}, {"flakes", output.snow.flakes.size()},
            {"bars", output.snow.barCount()}, {"barUpdates", output.snow.barUpdates},
            {"flakeKicks", output.snow.barKicks}, {"driftLifts", output.snow.driftLifts},
            {"brushSegments", output.snow.brushSegments}, {"brushContacts", output.snow.brushContacts},
            {"brushSpills", output.snow.brushSpills}, {"clumpsReleased", output.snow.clumpsReleased},
            {"clumpsBroken", output.snow.clumpsBroken}, {"powderSettled", output.snow.powderSettled},
            {"frames", output.frames}, {"steps", output.steps}
        });
    }
    return state.dump();
}

void Plugin::render(const Event::SRenderStageEvent& frame) {
    if (!frame.context || !frame.monitor)
        return;
    auto& context = frame.context->get();
    if (context.m_renderingSnapshot)
        return;
    const auto out = outputs.find(frame.monitor->m_name);
    if (out == outputs.end() || !out->second.active)
        return;
    auto& scene = out->second.snow;
    const float interpolation = std::clamp(
        std::chrono::duration<float>(Clock::now() - out->second.lastStep).count() /
        std::chrono::duration<float>(physicsInterval).count(), 0.f, 1.f);
    if (frame.stage == RENDER_BEGIN) {
        out->second.painted = false;
        out->second.paintedWindows.clear();
    } else if (frame.stage == RENDER_PRE_WINDOWS && !out->second.painted) {
        out->second.painted = true;
        if (!context.m_renderingCapture)
            ++out->second.frames;
        paint.queue(context, scene, interpolation);
    } else if (frame.stage == RENDER_POST_WINDOW && scene.options.interactions) {
        const auto window = context.m_data.currentWindow.lock();
        if (!window) return;
        const auto id = "window/" + std::to_string(window->metadata().stableID());
        const auto bank = scene.bodies.find(id);
        if (bank != scene.bodies.end() && out->second.paintedWindows.insert(id).second) {
            const auto state = window->presentation().renderPresentation();
            const auto border = window->presentation().borderSize();
            const auto origin = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) +
                state.workspaceOffset + state.floatingOffset - frame.monitor->m_position - Vector2D{border, border};
            paint.queue(context, scene, interpolation, &bank->second, point(origin));
        }
    }
}

void Plugin::apply(const Json& data) {
    if (data.value("version", 0) != protocol)
        throw std::invalid_argument("unsupported snow protocol");

    const auto type = data.at("type").get<std::string>();
    if (type == "settings") {
        Options next;
        next.enabled = data.at("enabled").get<bool>();
        next.interactions = data.at("interactions").get<bool>();
        next.rate = number(data.at("rate"), 0, 5500);
        next.minimum = number(data.at("minimum"), 1, 8);
        next.maximum = number(data.at("maximum"), next.minimum, 8);
        next.accumulation = number(data.at("accumulation"), 0.1f, 3);
        next.dampingHeight = number(data.at("dampingHeight"), 16, 256);
        const bool reset = next.interactions != options.interactions;
        if (!next.enabled || !next.interactions)
            cursor.cancel();
        options = next;
        owned = true;
        if (reset) for (auto& [name, output] : outputs) {
            for (const auto& id : output.windowIds) output.snow.removeBody(id, false);
            output.windowIds.clear();
            output.snow.removeBody("floor", false);
        }
        wake();
        return;
    }

    if (!owned) return;
    const auto name = data.at("output").get<std::string>();
    const auto& monitors = State::monitorState()->monitors();
    if (std::ranges::none_of(monitors, [&](const auto& monitor) { return monitor->m_name == name; }))
        return;
    auto& output = outputs[name];
    if (type == "widgets") {
        std::map<std::string, std::pair<std::vector<Edge>, std::vector<Point>>> next;
        for (const auto& group : data.at("groups")) {
            auto& [outline, polygon] = next["widget/" + group.at("id").get<std::string>()];
            for (const auto& item : group.at("edges")) outline.push_back(edge(item));
            for (const auto& p : group.at("polygon"))
                polygon.push_back({number(p.at(0), -65536, 65536), number(p.at(1), -65536, 65536)});
            std::ranges::sort(outline, {}, [](const Edge& item) { return item.left.x; });
        }
        const bool allowed = data.at("allowed").get<bool>();
        const bool visibilityChanged = std::exchange(output.allowed, allowed) != allowed;
        for (const auto& id : output.widgetIds)
            if (!next.contains(id)) output.snow.removeBody(id, output.active);
        output.widgetIds.clear();
        for (const auto& [id, geometry] : next) {
            output.snow.setBody(id, geometry.first, {}, geometry.second);
            output.widgetIds.insert(id);
        }
        if (visibilityChanged) wake();
    } else if (type == "bars") {
        std::vector<Bar> bars;
        for (const auto& bar : data.at("bars"))
            bars.push_back({bar.at(0).get<std::string>(), edge(bar.at(1)), number(bar.at(2), -65536, 65536)});
        output.snow.setBars(bars);
    }
}

void Plugin::disconnect() {
    if (reader) wl_event_source_remove(reader);
    reader = nullptr;
    if (client >= 0) ::close(client);
    client = -1;
    buffer.clear();
    owned = false;
    cursor.cancel();
    if (!timer) return;
    for (auto& [name, output] : outputs) {
        for (const auto& id : output.widgetIds) output.snow.removeBody(id, false);
        output.widgetIds.clear();
        output.snow.setBars({});
        output.allowed = true;
    }
    wake();
}

void Plugin::startSocket() {
    const auto filename = g_pCompositor->m_instancePath + "/hyprsnow.sock";
    sockaddr_un address{};
    if (filename.size() >= sizeof(address.sun_path))
        return;
    server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (server < 0)
        return;
    address.sun_family = AF_UNIX;
    std::copy(filename.begin(), filename.end(), address.sun_path);
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
        return;
    path = filename;
    chmod(path.c_str(), S_IRUSR | S_IWUSR);
    if (listen(server, 4) != 0)
        return;
    listener = wl_event_loop_add_fd(g_pCompositor->m_wlEventLoop, server, WL_EVENT_READABLE,
        [](int, uint32_t, void* data) {
            static_cast<Plugin*>(data)->acceptConnection();
            return 0;
        }, this);
}

void Plugin::acceptConnection() {
    const int peer = accept4(server, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (peer < 0) return;
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    if (client >= 0 || getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 || credentials.uid != getuid()) {
        ::close(peer);
        return;
    }
    client = peer;
    reader = wl_event_loop_add_fd(g_pCompositor->m_wlEventLoop, client, WL_EVENT_READABLE,
        [](int, uint32_t mask, void* data) {
            auto* plugin = static_cast<Plugin*>(data);
            if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR) || !plugin->readConnection()) plugin->disconnect();
            return 0;
        }, this);
    static constexpr std::string_view greeting = "{\"version\":1,\"type\":\"ready\"}\n";
    if (!reader || send(client, greeting.data(), greeting.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(greeting.size()))
        disconnect();
}

bool Plugin::readConnection() {
    char chunk[8192];
    for (int i = 0; i < 16; ++i) {
        const auto count = recv(client, chunk, sizeof(chunk), 0);
        if (count <= 0) return count < 0 && (errno == EAGAIN || errno == EINTR);
        buffer.append(chunk, count);
        if (buffer.size() > messageLimit) return false;
        for (size_t end = buffer.find('\n'); end != std::string::npos; end = buffer.find('\n')) {
            try {
                apply(Json::parse(buffer.begin(), buffer.begin() + end));
            } catch (const std::exception&) {
                return false;
            }
            buffer.erase(0, end + 1);
        }
    }
    return true;
}

std::unique_ptr<Plugin> plugin;
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::string_view(__hyprland_api_get_hash()) != __hyprland_api_get_client_hash())
        throw std::runtime_error("hyprsnow was built against a different Hyprland version");
    plugin = std::make_unique<Plugin>(handle);
    return {"hyprsnow", "Interactive compositor snowfall", "solynxdev", "0.3.2"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    plugin.reset();
}
