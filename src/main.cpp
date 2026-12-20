#include <Geode/Geode.hpp>
#include <Geode/modify/LevelCell.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "Estimator.hpp"
#include "Tiers.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------------------
// Saved content estimates (level ID -> difficulty points), filled when a level is downloaded
// ---------------------------------------------------------------------------
namespace saved {
static std::unordered_map<int, float> s_points;
static bool s_loaded = false;

static void load() {
    if (s_loaded) return;
    s_loaded = true;
    auto text = utils::file::readString(Mod::get()->getSaveDir() / "estimates.json");
    if (!text) return;
    auto json = matjson::parse(text.unwrap());
    if (!json || !json.unwrap().isObject()) return;
    for (auto& [key, val] : json.unwrap()) {
        int id = utils::numFromString<int>(key).unwrapOr(0);
        if (id > 0 && val.isNumber()) s_points[id] = (float)val.asDouble().unwrapOr(-1);
    }
}

static void save() {
    auto obj = matjson::Value::object();
    for (auto& [id, p] : s_points) obj[std::to_string(id)] = p;
    (void)utils::file::writeString(Mod::get()->getSaveDir() / "estimates.json", obj.dump(0));
}

static double get(int id) {
    load();
    auto it = s_points.find(id);
    return it == s_points.end() ? -1.0 : it->second;
}

static void set(int id, double p) {
    load();
    s_points[id] = (float)p;
    save();
}
}  // namespace saved

static bool isUnrated(GJGameLevel* level) {
    return level && level->m_levelID.value() > 0 && level->m_stars.value() == 0;
}

static est::Estimate estimateFor(GJGameLevel* level) {
    if (!Mod::get()->getSettingValue<bool>("show-estimates") || !isUnrated(level)) return {};
    double content = Mod::get()->getSettingValue<bool>("analyze-levels") ? saved::get(level->m_levelID.value()) : -1.0;
    return est::combine(level->m_starsRequested, content);
}

static CCPoint tierOffset(bool longName) {
    return longName ? CCPoint(-0.25f, -3.5f) : CCPoint(0.f, 1.25f);
}

static CCLabelBMFont* makeTag(const char* text, float scale) {
    auto label = CCLabelBMFont::create(text, "bigFont.fnt");
    label->setScale(scale);
    label->setColor(ccColor3B{120, 225, 255});
    return label;
}

// ---------------------------------------------------------------------------
// Level browser cells
// ---------------------------------------------------------------------------
class $modify(MDLevelCell, LevelCell) {
    void loadFromLevel(GJGameLevel* level) {
        LevelCell::loadFromLevel(level);
        decorate();
    }

    void decorate() {
        if (!m_level || !m_mainLayer) return;
        auto container = m_mainLayer->getChildByID("difficulty-container");
        if (!container) return;
        auto spr = typeinfo_cast<GJDifficultySprite*>(container->getChildByID("difficulty-sprite"));
        if (!spr) return;
        if (auto old = container->getChildByID("tier-sprite"_spr)) old->removeFromParent();
        if (auto old = container->getChildByID("estimate-tag"_spr)) old->removeFromParent();

        if (Mod::get()->getSettingValue<bool>("show-tiers")) {
            if (auto entry = tiers::find(m_level->m_levelID.value())) {
                auto icon = CCSprite::create(fmt::format("tier{:02d}_btn_001.png"_spr, entry->tier).c_str());
                if (icon) {
                    icon->setID("tier-sprite"_spr);
                    icon->setScale(spr->getScale());
                    icon->setPosition(spr->getPosition() + tierOffset(false) * spr->getScale());
                    container->addChild(icon, spr->getZOrder());
                    spr->setOpacity(0);
                    return;
                }
            }
        }

        auto e = estimateFor(m_level);
        if (!e.valid) return;
        spr->updateDifficultyFrame(e.face, GJDifficultyName::Short);
        auto tag = makeTag("EST", 0.3f);
        tag->setID("estimate-tag"_spr);
        auto box = spr->boundingBox();
        tag->setPosition(CCPoint(box.getMaxX() - 2.f, box.getMaxY() - 2.f));
        container->addChild(tag, spr->getZOrder() + 2);
    }
};

// ---------------------------------------------------------------------------
// Level page
// ---------------------------------------------------------------------------
static void analyzeInBackground(GJGameLevel* level);

class $modify(MDLevelInfoLayer, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        decorate();
        analyzeInBackground(m_level);
        return true;
    }

    void levelDownloadFinished(GJGameLevel* level) {
        LevelInfoLayer::levelDownloadFinished(level);
        decorate();
        analyzeInBackground(m_level);
    }

    void updateLabelValues() {
        LevelInfoLayer::updateLabelValues();
        decorate();
    }

    void decorate() {
        if (!m_level || !m_difficultySprite) return;
        auto spr = m_difficultySprite;
        for (auto id : {"tier-sprite"_spr, "estimate-label"_spr}) {
            if (auto old = this->getChildByID(id)) old->removeFromParent();
        }
        spr->setOpacity(255);

        auto menu = this->getChildByID("left-side-menu");
        auto oldBtn = menu ? menu->getChildByID("tier-info-button"_spr) : nullptr;

        if (Mod::get()->getSettingValue<bool>("show-tiers")) {
            if (auto entry = tiers::find(m_level->m_levelID.value())) {
                auto icon = CCSprite::create(fmt::format("tier{:02d}_btn2_001.png"_spr, entry->tier).c_str());
                if (icon) {
                    icon->setID("tier-sprite"_spr);
                    icon->setScale(spr->getScale());
                    icon->setPosition(spr->getPosition() + tierOffset(true) * spr->getScale());
                    this->addChild(icon, spr->getZOrder());
                    spr->setOpacity(0);
                }
                if (menu && !oldBtn) {
                    auto face = CCSprite::create(fmt::format("tier{:02d}_icon_001.png"_spr, entry->tier).c_str());
                    CCNode* top = face ? static_cast<CCNode*>(face) : CCSprite::createWithSpriteFrameName("GJ_infoIcon_001.png");
                    top->setScale(face ? 0.42f : 1.f);
                    auto btn = CCMenuItemSpriteExtra::create(
                        CircleButtonSprite::create(top, CircleBaseColor::Gray), this, menu_selector(MDLevelInfoLayer::onTierInfo));
                    btn->setID("tier-info-button"_spr);
                    menu->addChild(btn);
                    menu->updateLayout();
                }
                return;
            }
        }
        if (oldBtn) {
            oldBtn->removeFromParent();
            menu->updateLayout();
        }

        auto e = estimateFor(m_level);
        if (!e.valid) return;
        spr->updateDifficultyFrame(e.face, GJDifficultyName::Long);
        auto text = e.stars >= 10 ? fmt::format("Estimated: {}", e.name) : fmt::format("Estimated: {} ({}*)", e.name, e.stars);
        auto label = makeTag(text.c_str(), 0.3f);
        label->setID("estimate-label"_spr);
        // under the face, and under any coins shown there
        float bottom = spr->boundingBox().getMinY();
        for (auto id : {"coin-icon-1", "coin-icon-2", "coin-icon-3"}) {
            if (auto coin = this->getChildByID(id); coin && coin->isVisible()) bottom = std::min(bottom, coin->boundingBox().getMinY());
        }
        label->setPosition(CCPoint(spr->getPositionX(), bottom - 7.f));
        this->addChild(label, spr->getZOrder() + 2);
    }

    void onTierInfo(CCObject*) {
        auto entry = tiers::find(m_level->m_levelID.value());
        if (!entry) return;
        std::string ladder;
        for (int t = 20; t >= 1; t--) {
            ladder += fmt::format("{}{} Demon</c> - {}\n", t == entry->tier ? "<cy>> " : "<cl>", tiers::kNames[t - 1], tiers::rangeText(t));
        }
        auto body = fmt::format(
            "<cy>{} Demon</c> (tier {} of 20 above Extreme)\n{} <cg>#{}</c>{}\n\n{}",
            tiers::kNames[entry->tier - 1], entry->tier,
            entry->ill ? "Impossible Levels List" : "Demonlist", entry->position,
            entry->ill ? "\n<co>Unverified: nobody has beaten this level.</c>" : "",
            ladder);
        FLAlertLayer::create(nullptr, "More Demons", body, "OK", nullptr, 380.f, true, 260.f, 0.6f)->show();
    }
};

// Reads the downloaded level on a worker thread, stores the estimate, then refreshes the open page.
static std::mutex s_busyMutex;
static std::unordered_map<int, bool> s_busy;

static void analyzeInBackground(GJGameLevel* level) {
    if (!level || !isUnrated(level)) return;
    if (!Mod::get()->getSettingValue<bool>("show-estimates") || !Mod::get()->getSettingValue<bool>("analyze-levels")) return;
    if (level->isPlatformer() || level->m_levelString.empty()) return;
    int id = level->m_levelID.value();
    if (saved::get(id) >= 0) return;
    {
        std::lock_guard lock(s_busyMutex);
        if (s_busy[id]) return;
        s_busy[id] = true;
    }
    std::string raw = level->m_levelString;
    std::thread([raw = std::move(raw), id]() {
        double points = -1;
        try {
            std::string data = raw;
            if (raw.rfind("H4sI", 0) == 0 || raw.rfind("eJ", 0) == 0) {
                data = cocos2d::ZipUtils::decompressString(raw, false, 0);
            }
            points = est::contentPoints(est::analyze(data));
        } catch (...) {
            points = -1;
        }
        queueInMainThread([id, points]() {
            {
                std::lock_guard lock(s_busyMutex);
                s_busy.erase(id);
            }
            if (points < 0) return;
            saved::set(id, points);
            auto scene = CCDirector::get()->getRunningScene();
            if (!scene) return;
            if (auto layer = scene->getChildByType<LevelInfoLayer>(0)) {
                if (layer->m_level && layer->m_level->m_levelID.value() == id) {
                    static_cast<MDLevelInfoLayer*>(layer)->decorate();
                }
            }
        });
    }).detach();
}

$on_game(Loaded) {
    tiers::start();
}
