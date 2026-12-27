#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static std::atomic<bool> s_enabled = true;
static std::atomic<bool> s_debug = true;
static std::atomic<int> s_ticks = 4;
static std::atomic<int> s_presses = 0, s_delayed = 0;

static constexpr int CHOICES[] { 1, 2, 4, 8, 16, 48 };

// ---------------------------------------------------------------- prediction
// BEGIN LOGIC
enum class Mode { None, Cube, Robot, Ball, Spider, Ufo, Swing, Wave };

// Height change after each tick of a click, measured from the game itself.
// One per (mode, speed, size). "Up" is the gravity direction before the click.
using ArcKey = std::tuple<Mode, float, float>;
static std::map<ArcKey, std::vector<float>> s_arcs;

static float arcAt(std::vector<float> const& arc, int i) {
    int n = arc.size();
    if (i < n) return arc[i];
    // Past the measured part: keep the last speed, plus gravity if falling.
    float y = arc[n - 1], v = arc[n - 1] - arc[n - 2];
    float g = std::min(v - (arc[n - 2] - arc[n - 3]), 0.f);
    for (int k = n; k <= i; ++k) {
        v = std::max(v + g, -std::max(4.f, std::abs(v)));
        y += v;
    }
    return y;
}

struct Obstacle {
    CCRect rect;
    float radius; // > 0 for round hazards such as saws
    bool solid;
};

struct Body {
    Mode mode;
    float x, y, scale;
    float up;    // 1 normal gravity, -1 flipped
    float dx;    // forward speed per tick
    float vy;    // current vertical speed per tick
    float g;     // UFO and swing gravity per tick
    float cap;   // UFO and swing top speed
    float floor, ceiling; // level surfaces (not objects)
};

static bool overlaps(Obstacle const& o, CCRect const& box) {
    if (o.radius <= 0.f) return o.rect.intersectsRect(box);
    float cx = o.rect.getMidX(), cy = o.rect.getMidY();
    float dx = cx - std::clamp(cx, box.getMinX(), box.getMaxX());
    float dy = cy - std::clamp(cy, box.getMinY(), box.getMaxY());
    return dx * dx + dy * dy < o.radius * o.radius;
}

// Would the player live if the click happened after `delay` more ticks?
static bool survives(Body const& b, std::vector<float> const* arc,
    std::vector<Obstacle> const& obstacles, int delay) {
    bool const wave = b.mode == Mode::Wave;
    bool const flying = wave || b.mode == Mode::Ufo || b.mode == Mode::Swing;
    float const size = (wave ? 10.f : 30.f) * b.scale;
    float const half = size / 2;
    float const slope = b.dx * (b.scale < 1.f ? 2.f : 1.f);
    // How far past the click to look.
    int const horizon = wave ? 16 : flying ? 48 : 400;

    float x = b.x, y = b.y, v = b.vy, startY = b.y, landY = 0.f;
    int landedFor = -1;

    for (int k = 1; k <= delay + horizon; ++k) {
        x += b.dx;
        int air = k - delay;
        float prev = y;

        if (landedFor >= 0) {
            y = landY;
            if (++landedFor > 8) return true; // landed and still fine
        } else if (air <= 0) {
            // before the click
            if (wave) y -= b.up * slope;
            else if (flying) {
                v = std::clamp(v - b.up * b.g, -b.cap, b.cap);
                y += v;
            }
            startY = y;
        } else if (wave) {
            y += b.up * slope;
        } else if (b.mode == Mode::Swing) {
            v = std::clamp(v + b.up * b.g, -b.cap, b.cap);
            y += v;
        } else if (b.mode == Mode::Spider) {
            // Teleport to the first thing in the old "up" direction.
            float edge = b.up > 0 ? b.ceiling : b.floor;
            bool hazard = false;
            for (auto const& o : obstacles) {
                if (x + half < o.rect.getMinX() || x - half > o.rect.getMaxX()) continue;
                float face = b.up > 0 ? o.rect.getMinY() : o.rect.getMaxY();
                if ((face - y) * b.up > 0.f && (edge - face) * b.up > 0.f) {
                    edge = face;
                    hazard = !o.solid;
                }
            }
            if (hazard) return false;
            if (!std::isfinite(edge)) return true; // nothing known up there
            y = landY = edge - b.up * half;
            prev = y;
            landedFor = 0;
        } else {
            y = startY + b.up * arcAt(*arc, air);
        }

        // Floors, ceilings and block tops/bottoms stop the player.
        float dir = y > prev ? 1.f : y < prev ? -1.f : 0.f;
        if (dir != 0.f && landedFor < 0) {
            float surface = dir < 0 ? b.floor : b.ceiling;
            bool hit = std::isfinite(surface) && (y + dir * half - surface) * dir >= 0.f;
            if (!wave) {
                for (auto const& o : obstacles) {
                    if (!o.solid || x + half < o.rect.getMinX() || x - half > o.rect.getMaxX()) continue;
                    float face = dir < 0 ? o.rect.getMaxY() : o.rect.getMinY();
                    if ((prev + dir * half - face) * dir <= 2.f && (y + dir * half - face) * dir >= 0.f) {
                        surface = face;
                        hit = true;
                        break;
                    }
                }
            }
            // Cube and robot only land when falling, ball only after crossing.
            bool lands = air > 0 && ((b.mode == Mode::Ball && dir == b.up)
                || ((b.mode == Mode::Cube || b.mode == Mode::Robot) && dir == -b.up));
            if (hit && (flying || lands || std::isfinite(dir < 0 ? b.floor : b.ceiling))) {
                if (flying || lands) {
                    y = surface - dir * half;
                    v = 0.f;
                }
                if (lands) {
                    landY = y;
                    landedFor = 0;
                }
            }
        }

        CCRect body(x - half, y - half, size, size);
        CCRect core(x - size * .15f, y - size * .15f, size * .3f, size * .3f);
        for (auto const& o : obstacles) {
            // Spikes kill on any touch, and so do blocks for the wave.
            if (overlaps(o, o.solid && !wave ? core : body)) return false;
        }
    }
    return true;
}

// Ticks to delay a click: 0 = send now, -1 = dies and can't be saved.
static int bestDelay(Body const& b, std::vector<float> const* arc,
    std::vector<Obstacle> const& obstacles, int most) {
    if (survives(b, arc, obstacles, 0)) return 0;
    for (int d = 1; d <= most; ++d) {
        if (survives(b, arc, obstacles, d)) return d;
    }
    return -1;
}
// END LOGIC

#ifdef GEODE_IS_WINDOWS
static FILE* s_out = nullptr;

static void say(std::string const& text) {
    if (!s_out) return;
    std::fprintf(s_out, "%s\n", text.c_str());
    std::fflush(s_out);
}

static void showMenu() {
    say("\n===== INPUT BUFFER v5: all modes but ship =====");
    say("Most ticks a deadly click may be delayed:");
    for (int i = 0; i < 6; ++i) {
        say(std::to_string(i + 1) + ". " + std::to_string(CHOICES[i]) + " tick"
            + (CHOICES[i] == 1 ? "" : "s")
            + (CHOICES[i] == s_ticks ? "   <-- selected" : ""));
    }
    say(std::string("t = on/off (now ") + (s_enabled ? "ON)" : "OFF)"));
    say(std::string("d = debug messages (now ") + (s_debug ? "ON)" : "OFF)"));
    say("s = status");
    say("Type a number or letter and press Enter.");
}

static void command(std::string const& line) {
    if (line.empty()) return showMenu();
    char c = line[0];
    if (line.size() == 1 && c >= '1' && c <= '6') {
        s_ticks = CHOICES[c - '1'];
    } else if (c == 't') {
        s_enabled = !s_enabled;
    } else if (c == 'd') {
        s_debug = !s_debug;
    } else if (c == 's') {
        say("clicks: " + std::to_string(s_presses) + ", delayed: " + std::to_string(s_delayed));
        return;
    } else {
        say("Unknown command.");
    }
    queueInMainThread([] {
        Mod::get()->setSavedValue("enabled", s_enabled.load());
        Mod::get()->setSavedValue("ticks", s_ticks.load());
        Mod::get()->setSavedValue("debug", s_debug.load());
    });
    showMenu();
}

static void openConsole() {
    AllocConsole(); // fails harmlessly if Geode's console is already open
    FILE* in = nullptr;
    fopen_s(&in, "CONIN$", "r");
    fopen_s(&s_out, "CONOUT$", "w");
    if (!in || !s_out) return;
    SetConsoleTitleA("Input Buffer");

    // Closing a console closes the game, so remove its X button. Also stop
    // a mouse click in the window from freezing output (and the game).
    DeleteMenu(GetSystemMenu(GetConsoleWindow(), FALSE), SC_CLOSE, MF_BYCOMMAND);
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode)) {
        SetConsoleMode(input, (mode | ENABLE_EXTENDED_FLAGS) & ~ENABLE_QUICK_EDIT_MODE);
    }

    showMenu();
    std::thread([in] {
        char line[64];
        while (std::fgets(line, sizeof(line), in)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            command(text);
        }
    }).detach();
}
#else
static void say(std::string const& text) { log::info("{}", text); }
static void openConsole() {}
#endif

static void debug(std::string const& text) {
    if (s_debug) say(text);
}

$on_mod(Loaded) {
    s_enabled = Mod::get()->getSavedValue<bool>("enabled", true);
    s_debug = Mod::get()->getSavedValue<bool>("debug", true);
    int saved = Mod::get()->getSavedValue<int>("ticks", 4);
    for (int choice : CHOICES) {
        if (choice == saved) s_ticks = saved;
    }
    openConsole();
}

// ---------------------------------------------------------------- gameplay

static Mode modeOf(PlayerObject* p) {
    if (p->m_isShip) return Mode::None;
    if (p->m_isBird) return Mode::Ufo;
    if (p->m_isSwing) return Mode::Swing;
    if (p->m_isDart) return Mode::Wave;
    if (p->m_isBall) return Mode::Ball;
    if (p->m_isRobot) return Mode::Robot;
    if (p->m_isSpider) return Mode::Spider;
    return Mode::Cube;
}

static bool needsArc(Mode m) {
    return m == Mode::Cube || m == Mode::Robot || m == Mode::Ball || m == Mode::Ufo;
}

static bool needsGround(Mode m) {
    return m == Mode::Cube || m == Mode::Robot || m == Mode::Ball || m == Mode::Spider;
}

static ArcKey keyFor(PlayerObject* p) {
    return { modeOf(p), static_cast<float>(p->m_playerSpeed), p->m_vehicleSize };
}

static std::vector<Obstacle> obstaclesNear(GJBaseGameLayer* gl, float from, float to) {
    std::vector<Obstacle> out;
    for (auto obj : CCArrayExt<GameObject*>(gl->m_objects)) {
        if (!obj || obj->m_isGroupDisabled || obj->m_isNoTouch) continue;
        auto type = obj->m_objectType;
        bool solid = type == GameObjectType::Solid;
        if (!solid && type != GameObjectType::Hazard
            && type != GameObjectType::AnimatedHazard) continue;
        float x = obj->getPositionX();
        if (x < from - 100.f || x > to + 100.f) continue;
        out.push_back({ obj->getObjectRect(), obj->m_objectRadius * obj->getScale(), solid });
    }
    return out;
}

// Only player 1 is handled.
struct State {
    bool down = false;    // is the real key/mouse held?
    int wait = 0;         // > 0 while a click is being delayed
    int held = 0;         // how long it was really held while delayed
    int release = 0;      // ticks until the matching release is sent
    int watch = 0;        // ticks until a delayed jump counts as a save
    bool wasGround = false;
    bool hasLast = false;
    bool clicked = false; // a press reached the game this tick
    float lastX = 0.f, lastY = 0.f, dx = 0.f, vy = 0.f;
    float lastUp = 1.f, arcUp = 1.f;
    float accel = 0.f, gravity = 0.f, topSpeed = 0.f; // UFO and swing
    bool recording = false;
    float takeoff = 0.f;
    std::vector<float> arc;
    ArcKey key;
};

static State s;
static bool s_injecting = false; // true while the mod sends its own input

class $modify(SaverLayer, GJBaseGameLayer) {
    void inject(bool down) {
        if (down) s.clicked = true;
        s_injecting = true;
        this->handleButton(down, 1, true);
        s_injecting = false;
    }

    // How many ticks to delay this click. 0 = send it now.
    int chooseDelay() {
        auto p = m_player1;
        Mode mode = modeOf(p);
        if (mode == Mode::None || s.dx < .1f) return 0;
        if (needsGround(mode) && !p->m_isOnGround) return 0;
        // a click on an orb belongs to the orb
        if (p->m_touchingRings && p->m_touchingRings->count() > 0) return 0;

        std::vector<float> const* arc = nullptr;
        if (needsArc(mode)) {
            auto it = s_arcs.find(keyFor(p));
            if (it == s_arcs.end()) {
                debug("can't predict yet: click once in this mode and let it finish");
                return 0;
            }
            arc = &it->second;
        }
        if (mode == Mode::Swing && s.gravity <= 0.f) return 0;

        float x = p->getPositionX();
        Body body { mode, x, p->getPositionY(), p->m_vehicleSize,
            p->m_isUpsideDown ? -1.f : 1.f, s.dx, s.vy, s.gravity,
            std::max(s.topSpeed, 1.f), 90.f, INFINITY };
        if (arc && mode == Mode::Ufo && arc->size() > 12) {
            auto const& a = *arc;
            body.g = std::max(2 * a[10] - a[11] - a[9], 0.f);
        }
        if (mode != Mode::Cube && mode != Mode::Robot) {
            float low = this->getMinPortalY(), high = this->getMaxPortalY();
            if (high > low + 90.f) {
                body.floor = low;
                body.ceiling = high;
            }
        }
        auto obstacles = obstaclesNear(this, x, x + s.dx * (s_ticks + 400));
        int delay = bestDelay(body, arc, obstacles, s_ticks);
        if (delay == 0) debug("click: clicking now looks safe");
        if (delay < 0) {
            debug("clicking now would die, and no delay up to " + std::to_string(s_ticks) + " ticks helps");
        }
        return std::max(delay, 0);
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (s_injecting || button != 1 || !isPlayer1 || !m_player1
            || static_cast<GJBaseGameLayer*>(PlayLayer::get()) != this) {
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
        if (down) {
            ++s_presses;
            s.down = true;
            s.wait = 0;
            s.release = 0;
            int delay = s_enabled ? this->chooseDelay() : 0;
            if (delay > 0) {
                s.wait = delay;
                s.held = 0;
                debug(">>> clicking now would die: waiting " + std::to_string(delay) + " ticks");
                return;
            }
        } else {
            s.down = false;
            if (s.wait > 0) return; // sent after the delayed press
            s.clicked = true;
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void keepArc() {
        if (!s.recording) return;
        s.recording = false;
        auto mode = std::get<0>(s.key);
        auto& best = s_arcs[s.key];
        size_t least = mode == Mode::Ball ? 10 : 20;
        if (s.arc.size() > least && s.arc.size() > best.size()) {
            best = s.arc;
            debug("click measured (" + std::to_string(best.size()) + " ticks): prediction ready");
        }
    }

    // Measure speeds and the shape of real clicks.
    void observe() {
        auto p = m_player1;
        float x = p->getPositionX(), y = p->getPositionY();
        Mode mode = modeOf(p);
        if (s.hasLast) {
            s.dx = x - s.lastX;
            float vy = y - s.lastY;
            // gravity = the same change in speed two ticks running
            float accel = std::abs(vy - s.vy);
            if (mode == Mode::Swing && !p->m_isOnGround) {
                if (accel > .02f && accel < 1.f && std::abs(accel - s.accel) < .005f) s.gravity = accel;
            }
            if ((mode == Mode::Swing || mode == Mode::Ufo) && std::abs(vy) < 20.f) {
                s.topSpeed = std::max(s.topSpeed, std::abs(vy));
            }
            s.accel = accel;
            s.vy = vy;
        }

        bool usable = needsArc(mode) && !p->m_isDead
            && !(p->m_touchingRings && p->m_touchingRings->count() > 0);
        if (s.recording && (!usable || keyFor(p) != s.key)) s.recording = false;
        if (s.recording) {
            if (p->m_isOnGround || s.clicked) {
                this->keepArc();
            } else {
                s.arc.push_back((y - s.takeoff) * s.arcUp);
                if (s.arc.size() >= 200) this->keepArc();
            }
        }
        if (!s.recording && usable && s.clicked && s.hasLast
            && (mode == Mode::Ufo || s.wasGround) && !p->m_isOnGround
            && (y - s.lastY) * s.lastUp > .01f) {
            s.recording = true;
            s.takeoff = s.lastY;
            s.arcUp = s.lastUp;
            s.key = keyFor(p);
            s.arc = { 0.f, (y - s.lastY) * s.lastUp };
        }

        s.clicked = false;
        s.lastX = x;
        s.lastY = y;
        s.lastUp = p->m_isUpsideDown ? -1.f : 1.f;
        s.hasLast = true;
        s.wasGround = p->m_isOnGround;
    }

    void saverTick() {
        this->observe();
        if (s.watch > 0) {
            if (m_player1->m_isDead) {
                s.watch = 0;
                debug("died anyway: the prediction was wrong");
            } else if (--s.watch == 0) {
                debug("*** SAVE! Delayed the jump and you're still alive ***");
            }
        }
        if (s.wait > 0) {
            if (s.down) ++s.held;
            if (--s.wait == 0) {
                ++s_delayed;
                s.watch = 120;
                this->inject(true);
                // Already let go: release after the same length of time.
                if (!s.down) s.release = std::max(s.held, 1);
            }
        } else if (s.release > 0 && --s.release == 0) {
            this->inject(false);
        }
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!isHalfTick && m_player1 && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            this->saverTick();
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    // Runs when a level is left, so the next level measures its own jump.
    void onQuit() {
        s_arcs.clear();
        s = {};
        PlayLayer::onQuit();
    }

    void resetLevel() {
        if (s.watch > 0) debug("died or restarted right after a delayed jump");
        s = {};
        PlayLayer::resetLevel();
    }
};
