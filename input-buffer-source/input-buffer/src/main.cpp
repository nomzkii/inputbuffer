#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static std::atomic<bool> s_enabled = true;
static std::atomic<bool> s_debug = true;
static std::atomic<int> s_ticks = 4;
static std::atomic<int> s_presses = 0, s_delayed = 0;

static constexpr int CHOICES[] { 1, 2, 4, 8, 16, 48 };

#ifdef GEODE_IS_WINDOWS
static FILE* s_out = nullptr;

static void say(std::string const& text) {
    if (!s_out) return;
    std::fprintf(s_out, "%s\n", text.c_str());
    std::fflush(s_out);
}

static void showMenu() {
    say("\n===== INPUT BUFFER v12: all modes but ship =====");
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

// ---------------------------------------------------------------- ghost
// A hidden copy of the player, moved by the game's own physics to see what a
// click would do. While it runs, nothing it touches may change the level.

static bool s_simulating = false;
static bool s_ghostDied = false;
static Ref<PlayerObject> s_ghost;
static Ref<CCLayer> s_hidden;
static GJBaseGameLayer* s_owner = nullptr;
static float s_updateDt = 0.f, s_collisionDt = 0.f;
// what the last simulation actually did, for the self-check line
static float s_movedX = 0.f, s_movedY = 0.f;
static float s_dx = 0.f, s_lastX = 0.f; // the real player's speed per tick
static float s_lastY = 0.f, s_yScale = .225f; // height change per unit of yVelocity
static int s_byGame = 0, s_byMod = 0; // who moved the copy
static int s_checks = 0, s_offered = 0, s_allowed = 0, s_ticksRun = 0;

static void removeGhost() {
    if (s_ghost) s_ghost->removeFromParent();
    if (s_hidden) s_hidden->removeFromParent();
    s_ghost = nullptr;
    s_hidden = nullptr;
    s_owner = nullptr;
}

static bool makeGhost(GJBaseGameLayer* layer) {
    if (s_ghost && s_owner == layer) return true;
    removeGhost();
    s_hidden = CCLayer::create();
    s_hidden->setVisible(false);
    layer->addChild(s_hidden, -1000);
    s_ghost = PlayerObject::create(1, 1, layer, s_hidden, true);
    if (!s_ghost) return false;
    s_hidden->addChild(s_ghost);
    s_owner = layer;
    return true;
}

static void copyPlayer(PlayerObject* g, PlayerObject* p) {
    g->copyAttributes(p);
    // Leave old vehicles before entering the new one.
#define MODE(flag, toggle) if (g->flag && !p->flag) g->toggle(false, true);
    MODE(m_isShip, toggleFlyMode) MODE(m_isBird, toggleBirdMode)
    MODE(m_isBall, toggleRollMode) MODE(m_isDart, toggleDartMode)
    MODE(m_isRobot, toggleRobotMode) MODE(m_isSpider, toggleSpiderMode)
    MODE(m_isSwing, toggleSwingMode)
#undef MODE
#define MODE(flag, toggle) if (!g->flag && p->flag) g->toggle(true, true);
    MODE(m_isShip, toggleFlyMode) MODE(m_isBird, toggleBirdMode)
    MODE(m_isBall, toggleRollMode) MODE(m_isDart, toggleDartMode)
    MODE(m_isRobot, toggleRobotMode) MODE(m_isSpider, toggleSpiderMode)
    MODE(m_isSwing, toggleSwingMode)
#undef MODE
    bool mini = p->m_vehicleSize < .9f;
    if (mini != (g->m_vehicleSize < .9f)) g->togglePlayerScale(mini, true);
    if (g->m_isUpsideDown != p->m_isUpsideDown) g->flipGravity(p->m_isUpsideDown, true);

    g->m_position = p->m_position;
    g->setPosition(p->getPosition());
    g->m_yVelocity = p->m_yVelocity;
    g->m_isOnGround = p->m_isOnGround;
    g->m_touchingGround = p->m_touchingGround;
    g->m_wasTouchingGround = p->m_wasTouchingGround;
    g->m_gravityMod = p->m_gravityMod;
    g->m_playerSpeed = p->m_playerSpeed;
    g->m_isGoingLeft = p->m_isGoingLeft;
    g->m_holdingButtons = p->m_holdingButtons;
    // robot jump boost and pending jump
    g->m_accelerationOrSpeed = p->m_accelerationOrSpeed;
    g->m_isAccelerating = p->m_isAccelerating;
    g->m_jumpBuffered = p->m_jumpBuffered;
    g->m_stateJumpBuffered = p->m_stateJumpBuffered;
    g->m_stateRingJump = p->m_stateRingJump;
    g->m_isDead = false;
    if (g->m_touchingRings) g->m_touchingRings->removeAllObjects();
    g->resetCollisionLog(true);
}

static char const* modeName(PlayerObject* p) {
    if (p->m_isShip) return "ship";
    if (p->m_isBird) return "UFO";
    if (p->m_isSwing) return "swing";
    if (p->m_isDart) return "wave";
    if (p->m_isBall) return "ball";
    if (p->m_isRobot) return "robot";
    if (p->m_isSpider) return "spider";
    return "cube";
}

static void place(PlayerObject* g, CCPoint to) {
    g->m_position = to;
    g->setPosition(to);
    g->m_isObjectRectDirty = true;
    g->m_isOrientedBoxDirty = true;
}

// Whichever of the two positions the game changed is the true one.
static CCPoint positionSince(PlayerObject* g, CCPoint from) {
    CCPoint own = g->m_position;
    if (std::abs(own.x - from.x) > .001f || std::abs(own.y - from.y) > .001f) return own;
    return g->CCNode::getPosition();
}

// One tick of the copy: let the game move it, and fill in what it did not.
static void stepCopy(PlayerObject* g) {
    CCPoint from = g->m_position;
    g->m_lastPosition = from;
    g->update(s_updateDt);
    CCPoint moved = positionSince(g, from);
    bool gameX = std::abs(moved.x - from.x) > .001f;
    bool gameY = std::abs(moved.y - from.y) > .001f;
    if (gameX) ++s_byGame; else ++s_byMod;
    CCPoint to = moved;
    if (!gameX) to.x = from.x + s_dx;
    if (!gameY && !g->m_isOnGround) {
        to.y = from.y + static_cast<float>(g->m_yVelocity) * s_yScale;
    }
    place(g, to);
}

// Clicks (or lets go) after `delay` ticks. Returns 0 if the ghost lives, else
// the tick it died.
static int deathTick(GJBaseGameLayer* layer, PlayerObject* real, int delay, bool release = false, int tapHold = 0) {
    bool wave = real->m_isDart;
    bool air = real->m_isBird || real->m_isSwing;
    // How long the click is assumed to be held, and how far past it to look.
    int hold = tapHold > 0 ? tapHold : wave ? 16 : real->m_isRobot ? 60 : 6;
    int after = wave ? 24 : air ? 60 : 240;

    auto g = s_ghost.data();
    s_simulating = true;
    s_ghostDied = false;
    copyPlayer(g, real);
    int died = 0, landed = 0;
    s_checks = s_offered = s_allowed = s_ticksRun = 0;
    s_byGame = s_byMod = 0;
    place(g, real->getPosition());
    float startX = g->getPositionX(), startY = g->getPositionY();
    if (release) g->pushButton(PlayerButton::Jump); // start out holding
    for (int t = 1; t <= delay + after; ++t) {
        if (release) {
            if (t == delay + 1) g->releaseButton(PlayerButton::Jump);
        } else {
            if (t == delay + 1) g->pushButton(PlayerButton::Jump);
            if (t == delay + 1 + hold) g->releaseButton(PlayerButton::Jump);
        }
        if (wave) {
            // The game's update does not move a copy, so steer the wave here:
            // forward at the real speed, 45 degrees up or down (steeper if mini).
            bool holding = release ? t <= delay : t > delay && t <= delay + hold;
            float slope = g->m_vehicleSize < .9f ? 2.f : 1.f;
            float dir = (holding ? 1.f : -1.f) * (g->m_isUpsideDown ? -1.f : 1.f);
            CCPoint from = g->getPosition();
            CCPoint to(from.x + s_dx, from.y + dir * slope * s_dx);
            g->m_lastPosition = from;
            place(g, to);
        } else {
            stepCopy(g);
        }
        g->resetCollisionLog(false);
        CCPoint before = g->m_position;
        layer->checkCollisions(g, s_collisionDt, false);
        place(g, positionSince(g, before)); // floors and blocks push it back
        s_ticksRun = t;
        s_movedX = g->getPositionX() - startX;
        s_movedY = g->getPositionY() - startY;
        if (s_ghostDied) {
            died = t;
            break;
        }
        // Back on a surface after the click: give it a few more ticks.
        if (!wave && !air && t > delay + 6 && g->m_isOnGround && ++landed > 8) break;
    }
    s_simulating = false;
    return died;
}

static bool isGhost(PlayerObject* p) {
    return s_simulating && p == s_ghost.data();
}

// How many ticks the player lasts with this delay (NEVER = no death seen).
// A click may be held short or long, so the best of several holds counts.
static constexpr int NEVER = 100000;

static int lasts(GJBaseGameLayer* layer, PlayerObject* p, int delay, bool release) {
    int best = 0;
    for (int hold : { 0, 2, 8 }) {
        int died = deathTick(layer, p, delay, release, hold);
        best = std::max(best, died == 0 ? NEVER : died);
        if (best == NEVER || release) break;
    }
    return best;
}

// The delay that lasts longest, if it clearly beats acting now. 0 = act now.
static int bestWait(GJBaseGameLayer* layer, PlayerObject* p, int most, bool release,
    int& now, int& then) {
    now = then = lasts(layer, p, 0, release);
    if (now == NEVER) return 0;
    int chosen = 0;
    for (int d = 1; d <= most && then != NEVER; ++d) {
        int length = lasts(layer, p, d, release);
        if (length > then && length >= now + 6) {
            then = length;
            chosen = d;
        }
    }
    return chosen;
}

static void selfCheck(GJBaseGameLayer* layer, PlayerObject* p, bool release) {
    if (!s_debug) return;
    deathTick(layer, p, 0, release);
    say("  copy: ran " + std::to_string(s_ticksRun) + " ticks, moved x " + std::to_string(static_cast<int>(s_movedX))
        + " y " + std::to_string(static_cast<int>(s_movedY)) + ", collision checks " + std::to_string(s_checks)
        + ", objects " + std::to_string(s_offered) + " (deadly or solid " + std::to_string(s_allowed)
        + "), dt " + std::to_string(s_updateDt) + " / " + std::to_string(s_collisionDt) + ", speed " + std::to_string(s_dx) + ", moved by game " + std::to_string(s_byGame)
        + " / by mod " + std::to_string(s_byMod) + ", y scale " + std::to_string(s_yScale));
}

static std::string ticksText(int n) {
    return n == NEVER ? "safe" : "dies in " + std::to_string(n);
}

// ---------------------------------------------------------------- gameplay

// Only player 1 is handled.
struct State {
    bool down = false; // is the real key/mouse held?
    int wait = 0;      // > 0 while a click is being delayed
    int held = 0;      // how long it was really held while delayed
    int release = 0;   // ticks until the matching release is sent
    int letGo = 0;     // > 0 while a release is being delayed
    int watch = 0;     // ticks until a delayed click counts as a save
};

static State s;
static bool s_injecting = false; // true while the mod sends its own input

class $modify(SaverLayer, GJBaseGameLayer) {
    void inject(bool down) {
        s_injecting = true;
        this->handleButton(down, 1, true);
        s_injecting = false;
    }

    // How many ticks to delay this click. 0 = send it now.
    int chooseDelay() {
        auto p = m_player1;
        std::string tag = std::string("[") + modeName(p) + "] ";
        if (p->m_isShip) return 0;
        bool flies = p->m_isBird || p->m_isSwing || p->m_isDart;
        if (!flies && !p->m_isOnGround) {
            debug(tag + "click in the air: left alone");
            return 0;
        }
        if (p->m_touchingRings && p->m_touchingRings->count() > 0) {
            debug(tag + "touching an orb: left alone");
            return 0;
        }
        if (s_updateDt <= 0.f || s_dx <= 0.f || !makeGhost(this)) {
            debug(tag + "predictor not ready");
            return 0;
        }
        int now = 0, then = 0;
        int delay = bestWait(this, p, s_ticks, false, now, then);
        selfCheck(this, p, false);
        debug(tag + "click now: " + ticksText(now) + (delay > 0
            ? "  >>> waiting " + std::to_string(delay) + " (" + ticksText(then) + ")"
            : now == NEVER ? "" : ", waiting does not help"));
        return delay;
    }

    // How many ticks to keep holding before letting go (wave and robot only).
    int chooseReleaseDelay() {
        auto p = m_player1;
        if (!s_enabled || (!p->m_isDart && !p->m_isRobot)) return 0;
        if (s_updateDt <= 0.f || s_dx <= 0.f || !makeGhost(this)) return 0;
        std::string tag = std::string("[") + modeName(p) + "] ";
        int now = 0, then = 0;
        int delay = bestWait(this, p, s_ticks, true, now, then);
        selfCheck(this, p, true);
        debug(tag + "release now: " + ticksText(now) + (delay > 0
            ? "  >>> holding " + std::to_string(delay) + " (" + ticksText(then) + ")"
            : now == NEVER ? "" : ", holding does not help"));
        return delay;
    }

    // Send a release now, or hold on a little longer if that saves the player.
    void letGoWhenSafe() {
        int delay = this->chooseReleaseDelay();
        if (delay > 0) s.letGo = delay;
        else this->inject(false);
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
            // A release is still waiting: it has to go out before this click.
            if (s.letGo > 0) {
                s.letGo = 0;
                this->inject(false);
            }
            int delay = s_enabled ? this->chooseDelay() : 0;
            if (delay > 0) {
                s.wait = delay;
                s.held = 0;
                return;
            }
        } else {
            s.down = false;
            if (s.wait > 0) return; // sent after the delayed press
            return this->letGoWhenSafe();
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!isHalfTick && m_player1 && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            float x = m_player1->getPositionX();
            float step = x - s_lastX;
            if (step > 0.f && step < 20.f) s_dx = step; // ignores restarts
            s_lastX = x;
            // learn how yVelocity turns into height from the real player
            float y = m_player1->getPositionY();
            float v = static_cast<float>(m_player1->m_yVelocity);
            if (!m_player1->m_isOnGround && !m_player1->m_isDart && std::abs(v) > 1.f) {
                float scale = (y - s_lastY) / v;
                if (scale > .05f && scale < 1.f) s_yScale = scale;
            }
            s_lastY = y;
            if (s.watch > 0) {
                if (m_player1->m_isDead) {
                    s.watch = 0;
                    debug("died anyway: the prediction was wrong");
                } else if (--s.watch == 0) {
                    debug("*** SAVE! Delayed the click and you're still alive ***");
                }
            }
            if (s.wait > 0) {
                if (s.down) ++s.held;
                if (--s.wait == 0) {
                    ++s_delayed;
                    s.watch = 60;
                    this->inject(true);
                    // Already let go: release after the same length of time.
                    if (!s.down) s.release = std::max(s.held, 1);
                }
            } else if (s.release > 0 && --s.release == 0) {
                this->letGoWhenSafe();
            } else if (s.letGo > 0 && --s.letGo == 0) {
                ++s_delayed;
                s.watch = 60;
                this->inject(false);
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }

    int checkCollisions(PlayerObject* player, float dt, bool ignoreDamage) {
        if (!s_simulating && player == m_player1) s_collisionDt = dt;
        return GJBaseGameLayer::checkCollisions(player, dt, ignoreDamage);
    }

    static void onModify(auto& self) {
        (void)self.setHookPriority("GJBaseGameLayer::collisionCheckObjects", Priority::VeryEarly);
    }

    // The ghost only meets blocks, slopes and hazards: no orbs, portals or triggers.
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        if (!isGhost(player) || !objects) {
            return GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
        }
        std::vector<GameObject*> allowed;
        ++s_checks;
        s_offered += count;
        for (int i = 0; i < count && i < static_cast<int>(objects->size()); ++i) {
            auto obj = (*objects)[i];
            if (!obj) continue;
            auto type = obj->m_objectType;
            if (type == GameObjectType::Solid || type == GameObjectType::Slope
                || type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard) {
                allowed.push_back(obj);
            }
        }
        s_allowed += static_cast<int>(allowed.size());
        GJBaseGameLayer::collisionCheckObjects(player, &allowed, static_cast<int>(allowed.size()), dt);
    }

    bool canBeActivatedByPlayer(PlayerObject* player, EffectGameObject* object) {
        if (s_simulating) return false;
        return GJBaseGameLayer::canBeActivatedByPlayer(player, object);
    }

    void playerTouchedRing(PlayerObject* player, RingObject* ring) {
        if (!s_simulating) GJBaseGameLayer::playerTouchedRing(player, ring);
    }

    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (!s_simulating) GJBaseGameLayer::playerTouchedTrigger(player, object);
    }

    void bumpPlayer(PlayerObject* player, EffectGameObject* object) {
        if (!s_simulating) GJBaseGameLayer::bumpPlayer(player, object);
    }

    void flipGravity(PlayerObject* player, bool flip, bool noEffects) {
        if (!isGhost(player)) GJBaseGameLayer::flipGravity(player, flip, noEffects);
    }

    void gameEventTriggered(GJGameEvent event, int material, int playerID) {
        if (!s_simulating) GJBaseGameLayer::gameEventTriggered(event, material, playerID);
    }
};

class $modify(PlayerObject) {
    void update(float dt) {
        auto layer = PlayLayer::get();
        if (!s_simulating && layer && this == layer->m_player1) s_updateDt = dt;
        PlayerObject::update(dt);
    }
    void ringJump(RingObject* ring, bool skipCheck) {
        if (!isGhost(this)) PlayerObject::ringJump(ring, skipCheck);
    }
    void incrementJumps() {
        if (!isGhost(this)) PlayerObject::incrementJumps();
    }
    void playSpiderDashEffect(CCPoint from, CCPoint to) {
        if (!isGhost(this)) PlayerObject::playSpiderDashEffect(from, to);
    }
};

class $modify(GameObject) {
    void playShineEffect() {
        if (!s_simulating) GameObject::playShineEffect();
    }
};

class $modify(HardStreak) {
    void addPoint(CCPoint point) {
        if (!s_simulating) HardStreak::addPoint(point);
    }
};

class $modify(PlayLayer) {
    static void onModify(auto& self) {
        // Run before noclip-style mods, so the copy's deaths are always seen.
        (void)self.setHookPriority("PlayLayer::destroyPlayer", Priority::VeryEarly);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (s_simulating) {
            s_ghostDied = true; // nobody really dies during a prediction
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void playEndAnimationToPos(CCPoint position) {
        if (!s_simulating) PlayLayer::playEndAnimationToPos(position);
    }

    void resetLevel() {
        if (s.watch > 0) debug("died or restarted right after a delayed click");
        s = {};
        PlayLayer::resetLevel();
    }

    void onQuit() {
        removeGhost();
        s = {};
        s_updateDt = 0.f;
        PlayLayer::onQuit();
    }
};
