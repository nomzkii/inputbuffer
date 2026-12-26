#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/utils/cocos.hpp>
#include "buffer.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static bool s_enabled = true;
static int s_ticks = 4;

$on_mod(Loaded) {
    s_enabled = Mod::get()->getSavedValue<bool>("enabled", true);
    s_ticks = Mod::get()->getSavedValue<int>("ticks", 4);
    if (s_ticks != 1 && s_ticks != 2 && s_ticks != 4 && s_ticks != 8 && s_ticks != 16) {
        s_ticks = 4;
    }
}

// ---------------------------------------------------------------- gameplay

// Modes where a jump has to wait for the ground (cube, ball, robot, spider).
static bool isGroundMode(PlayerObject* p) {
    return !p->m_isShip && !p->m_isBird && !p->m_isDart && !p->m_isSwing;
}

class $modify(BufferPlayer, PlayerObject) {
    struct Fields {
        InputBuffer buffer;
        bool replaying = false;
    };

    bool pushButton(PlayerButton button) {
        if (button == PlayerButton::Jump && !m_fields->replaying) {
            // Only store clicks that can't do anything right now. A click on
            // an orb is used by the orb, so it must not be replayed later.
            bool onOrb = m_touchingRings && m_touchingRings->count() > 0;
            bool early = s_enabled && isGroundMode(this) && !m_isOnGround
                && !m_isDashing && !onOrb;
            m_fields->buffer.press(early, s_ticks);
        }
        return PlayerObject::pushButton(button);
    }

    bool releaseButton(PlayerButton button) {
        if (button == PlayerButton::Jump && !m_fields->replaying) {
            m_fields->buffer.release();
        }
        return PlayerObject::releaseButton(button);
    }

    void bufferTick() {
        auto& buffer = m_fields->buffer;
        // Wave reacts to input at once, so a click made inside it is never
        // stored. A click stored just before a Wave portal is replayed there.
        if (!s_enabled || (!isGroundMode(this) && !m_isDart)) {
            buffer.ticksLeft = 0;
        }
        bool ready = (m_isDart || m_isOnGround) && !m_isDashing;
        auto action = buffer.tick(ready, m_isDart);
        if (action == InputBuffer::Action::None) return;

        m_fields->replaying = true;
        if (action == InputBuffer::Action::Press) {
            this->pushButton(PlayerButton::Jump);
        } else {
            this->releaseButton(PlayerButton::Jump);
        }
        m_fields->replaying = false;
    }

    void bufferReset() {
        m_fields->buffer = {};
    }
};

class $modify(GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        // Before the game's own step, so a replayed jump happens this tick.
        // Half ticks are skipped so the duration is measured in full ticks.
        if (!isHalfTick) {
            if (m_player1) static_cast<BufferPlayer*>(m_player1)->bufferTick();
            if (m_player2) static_cast<BufferPlayer*>(m_player2)->bufferTick();
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    void resetLevel() {
        // Drop stored clicks on death/restart.
        if (m_player1) static_cast<BufferPlayer*>(m_player1)->bufferReset();
        if (m_player2) static_cast<BufferPlayer*>(m_player2)->bufferReset();
        PlayLayer::resetLevel();
    }
};

// ---------------------------------------------------------------- GUI

static constexpr ccColor4B ACCENT { 0, 190, 110, 255 };
static constexpr ccColor4B IDLE { 45, 47, 54, 255 };

static CCMenuItemSpriteExtra* makeButton(
    char const* text, float width, CCLayerColor*& bg, CCLabelBMFont*& label,
    geode::Function<void(CCMenuItemSpriteExtra*)> callback
) {
    bg = CCLayerColor::create(IDLE, width, 22.f);
    bg->ignoreAnchorPointForPosition(false);
    label = CCLabelBMFont::create(text, "bigFont.fnt");
    label->setScale(.4f);
    label->setPosition({ width / 2, 11.f });
    bg->addChild(label);
    return CCMenuItemExt::createSpriteExtra(bg, std::move(callback));
}

class BufferPopup : public geode::Popup {
    CCLayerColor* m_toggleBg = nullptr;
    CCLabelBMFont* m_toggleLabel = nullptr;
    CCLayerColor* m_tickBgs[5] {};
    bool m_dragging = false;

    bool init() override {
        if (!Popup::init(230.f, 130.f, "square02b_001.png")) return false;
        this->setOpacity(60);
        m_bgSprite->setColor({ 22, 23, 28 });

        auto title = CCLabelBMFont::create("Input Buffer", "bigFont.fnt");
        title->setScale(.5f);
        title->setPosition({ 115.f, 112.f });
        m_mainLayer->addChild(title);

        auto line = CCLayerColor::create(ACCENT, 210.f, 2.f);
        line->setPosition({ 10.f, 96.f });
        m_mainLayer->addChild(line);

        auto toggle = makeButton("", 190.f, m_toggleBg, m_toggleLabel, [this](auto) {
            s_enabled = !s_enabled;
            Mod::get()->setSavedValue("enabled", s_enabled);
            this->refresh();
        });
        toggle->setPosition({ 115.f, 74.f });
        m_buttonMenu->addChild(toggle);

        auto hint = CCLabelBMFont::create("Buffer duration (ticks)", "chatFont.fnt");
        hint->setScale(.6f);
        hint->setPosition({ 115.f, 49.f });
        m_mainLayer->addChild(hint);

        for (int i = 0; i < 5; ++i) {
            int value = 1 << i; // 1, 2, 4, 8, 16
            CCLabelBMFont* label = nullptr;
            auto button = makeButton(
                std::to_string(value).c_str(), 34.f, m_tickBgs[i], label,
                [this, value](auto) {
                    s_ticks = value;
                    Mod::get()->setSavedValue("ticks", s_ticks);
                    this->refresh();
                }
            );
            button->setPosition({ 39.f + 38.f * i, 27.f });
            m_buttonMenu->addChild(button);
        }

        // restore where the panel was last dragged to
        m_mainLayer->setPosition(m_mainLayer->getPosition() + ccp(
            Mod::get()->getSavedValue<float>("panel-x", 0.f),
            Mod::get()->getSavedValue<float>("panel-y", 0.f)
        ));

        this->refresh();
        return true;
    }

    void refresh() {
        m_toggleBg->setColor(s_enabled ? ccColor3B { 0, 150, 90 } : ccColor3B { 120, 45, 50 });
        m_toggleLabel->setString(s_enabled ? "Input Buffer: ON" : "Input Buffer: OFF");
        for (int i = 0; i < 5; ++i) {
            m_tickBgs[i]->setColor((1 << i) == s_ticks
                ? ccColor3B { 0, 150, 90 } : ccColor3B { 45, 47, 54 });
        }
    }

    // Buttons take touches first; anything else inside the panel drags it.
    bool ccTouchBegan(CCTouch* touch, CCEvent* event) override {
        if (!Popup::ccTouchBegan(touch, event)) return false;
        auto point = m_mainLayer->convertTouchToNodeSpace(touch);
        auto size = m_mainLayer->getContentSize();
        m_dragging = CCRect(0.f, 0.f, size.width, size.height).containsPoint(point);
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_dragging) return;
        auto delta = touch->getDelta();
        m_mainLayer->setPosition(m_mainLayer->getPosition() + delta);
        auto mod = Mod::get();
        mod->setSavedValue("panel-x", mod->getSavedValue<float>("panel-x", 0.f) + delta.x);
        mod->setSavedValue("panel-y", mod->getSavedValue<float>("panel-y", 0.f) + delta.y);
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override { m_dragging = false; }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_dragging = false; }

public:
    static BufferPopup* create() {
        auto ret = new BufferPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        CCLayerColor* bg = nullptr;
        CCLabelBMFont* label = nullptr;
        auto button = makeButton("Buffer", 56.f, bg, label, [](auto) {
            BufferPopup::create()->show();
        });
        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setID("menu"_spr);
        auto win = CCDirector::sharedDirector()->getWinSize();
        button->setPosition({ 40.f, win.height - 20.f });
        menu->addChild(button);
        this->addChild(menu, 10);
    }
};
