#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <random>

using namespace geode::prelude;

namespace {
    constexpr auto GDDP_URL = "https://raw.githubusercontent.com/Minemaker0430/gddp-mod-database/main/main-list.json";
    constexpr auto LIST_URL = "https://api.demonlist.org/level/classic/list";

    struct Difficulty { char const* name; int gd; int minTier; int maxTier; };
    // gd = GJGameLevel::m_demonDifficulty; tiers = GDDP range that is searched
    constexpr Difficulty DIFFS[] = {
        {"Easy", 3, 0, 3}, {"Medium", 4, 1, 5}, {"Hard", 0, 3, 7},
        {"Insane", 5, 5, 10}, {"Extreme", 6, 8, 15}
    };

    struct Skill { char const* name; char const* tag; char const* xp; };
    constexpr Skill SKILLS[] = {
        {"Any", "", ""}, {"Duals", "duals", "duals"}, {"Wave", "wave", "wave"},
        {"Ship", "ship", "ship"}, {"Memory", "memory", "memory"},
        {"Fast paced", "fast-paced", "fastPaced"}, {"Timings", "timings", "timings"},
        {"Nerve control", "nerve-control", "nerve"}, {"High CPS", "high-cps", "cps"},
        {"Chokepoints", "chokepoints", "chokepoints"}, {"Swing", "swing", "swing"},
        {"Ball", "ball", ""}, {"UFO", "ufo", ""}, {"Flow", "flow", ""}, {"Learny", "learny", ""}
    };

    std::mt19937& rng() {
        static std::mt19937 gen{std::random_device{}()};
        return gen;
    }

    bool hasSkill(matjson::Value const& level, Skill const& skill) {
        if (!*skill.tag) return true;
        if (level.contains("skillsets"))
            for (auto const& s : level["skillsets"])
                if (s.asString().unwrapOrDefault() == skill.tag) return true;
        return *skill.xp && level.contains("xp") && level["xp"][skill.xp].asInt().unwrapOr(0) >= 2;
    }
}

class PickerPopup : public Popup, public LevelManagerDelegate {
protected:
    int m_diff = 0;
    int m_skill = 0;
    bool m_busy = false;
    int m_batches = 0;
    TextInput* m_from = nullptr;
    TextInput* m_to = nullptr;
    CCLabelBMFont* m_diffLabel = nullptr;
    CCLabelBMFont* m_skillLabel = nullptr;
    CCLabelBMFont* m_status = nullptr;
    matjson::Value m_db;
    std::vector<std::string> m_candidates;
    std::vector<std::string> m_found;
    async::TaskHolder<web::WebResponse> m_dbTask;
    async::TaskHolder<web::WebResponse> m_listTask;

    CCLabelBMFont* label(char const* text, float x, float y, float scale) {
        auto l = CCLabelBMFont::create(text, "bigFont.fnt");
        l->setScale(scale);
        l->setPosition({x, y});
        m_mainLayer->addChild(l);
        return l;
    }

    void arrow(float x, float y, bool right, std::function<void()> action) {
        auto spr = CCSprite::createWithSpriteFrameName("GJ_arrow_01_001.png");
        spr->setFlipX(right);
        spr->setScale(.5f);
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [action](auto) { action(); });
        btn->setPosition({x, y});
        m_buttonMenu->addChild(btn);
    }

    CCLabelBMFont* selector(char const* title, float y, int* value, int count) {
        label(title, 55.f, y, .4f);
        auto text = label("", 215.f, y, .5f);
        auto step = [this, value, count](int d) {
            if (m_busy) return;
            *value = (*value + d + count) % count;
            refresh();
        };
        arrow(130.f, y, false, [step] { step(-1); });
        arrow(300.f, y, true, [step] { step(1); });
        return text;
    }

    void refresh() {
        m_diffLabel->setString(DIFFS[m_diff].name);
        m_skillLabel->setString(SKILLS[m_skill].name);
    }

    void status(std::string const& text) {
        m_status->setString(text.c_str());
        m_status->limitLabelWidth(320.f, .4f, .1f);
    }

    void fail(std::string const& text) {
        m_busy = false;
        status(text);
    }

    bool init() override {
        if (!Popup::init(350.f, 250.f)) return false;
        this->setTitle("Demon Picker");

        m_diffLabel = selector("Demon", 195.f, &m_diff, std::size(DIFFS));
        m_skillLabel = selector("Skill", 160.f, &m_skill, std::size(SKILLS));

        label("Top (Extreme only, optional)", 175.f, 128.f, .35f);
        auto input = [this](char const* hint, float x) {
            auto in = TextInput::create(80.f, hint, "bigFont.fnt");
            in->setCommonFilter(CommonFilter::Uint);
            in->setMaxCharCount(4);
            in->setPosition({x, 100.f});
            m_mainLayer->addChild(in);
            return in;
        };
        m_from = input("from", 120.f);
        m_to = input("to", 230.f);

        m_status = label("", 175.f, 68.f, .4f);

        auto find = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Find"), [this](auto) { search(); });
        find->setPosition({175.f, 34.f});
        m_buttonMenu->addChild(find);

        refresh();
        return true;
    }

    void search() {
        if (m_busy) return;
        m_busy = true;
        m_candidates.clear();
        m_found.clear();
        m_batches = 0;
        status("Loading...");

        if (m_db.contains("level-data")) return pick();
        auto req = web::WebRequest();
        m_dbTask.spawn(req.get(GDDP_URL), [this](web::WebResponse res) {
            auto json = res.json();
            if (!res.ok() || json.isErr() || !json.unwrap().contains("level-data"))
                return fail("Can't load Demon Progression data");
            m_db = json.unwrap();
            pick();
        });
    }

    void pick() {
        auto from = numFromString<int>(m_from->getString()).unwrapOr(0);
        auto to = numFromString<int>(m_to->getString()).unwrapOr(0);
        if (DIFFS[m_diff].gd == 6 && (from > 0 || to > 0)) {
            if (from <= 0) from = 1;
            if (to <= 0) to = from;
            if (from > to) std::swap(from, to);
            return pickFromList(from, to);
        }

        auto const& diff = DIFFS[m_diff];
        for (auto const& level : m_db["level-data"]) {
            auto key = level.getKey();
            if (!key) continue;
            auto tier = level["difficulty"].asInt().unwrapOr(-1);
            if (tier < diff.minTier || tier > diff.maxTier) continue;
            if (hasSkill(level, SKILLS[m_skill])) m_candidates.push_back(*key);
        }
        std::shuffle(m_candidates.begin(), m_candidates.end(), rng());
        nextBatch();
    }

    void pickFromList(int from, int to) {
        auto req = web::WebRequest();
        m_listTask.spawn(req.get(LIST_URL), [this, from, to](web::WebResponse res) {
            auto json = res.json();
            if (!res.ok() || json.isErr()) return fail("Can't load Global Demonlist");
            auto root = json.unwrap();
            auto levels = root["data"]["levels"];
            auto db = m_db["level-data"];
            auto const& skill = SKILLS[m_skill];
            for (auto const& level : levels) {
                int place = level["placement"].asInt().unwrapOr(0);
                int id = level["ingame_id"].asInt().unwrapOr(0);
                if (id <= 0 || place < from || place > to) continue;
                auto key = std::to_string(id);
                // skill tags only exist for levels that Demon Progression knows
                if (*skill.tag && (!db.contains(key) || !hasSkill(db[key], skill))) continue;
                m_found.push_back(key);
            }
            std::shuffle(m_found.begin(), m_found.end(), rng());
            open();
        });
    }

    void nextBatch() {
        if (m_found.size() >= 10 || m_candidates.empty() || m_batches >= 8) return open();
        ++m_batches;
        std::vector<std::string> batch;
        while (batch.size() < 10 && !m_candidates.empty()) {
            batch.push_back(m_candidates.back());
            m_candidates.pop_back();
        }
        status(fmt::format("Checking difficulty... {}", m_batches));
        auto glm = GameLevelManager::sharedState();
        glm->m_levelManagerDelegate = this;
        auto object = GJSearchObject::create(SearchType::Type19, string::join(batch, ","));
        if (auto stored = glm->getStoredOnlineLevels(object->getKey())) loadLevelsFinished(stored, "");
        else glm->getOnlineLevels(object);
    }

    void loadLevelsFinished(CCArray* levels, char const*) override {
        if (!m_busy) return;
        for (auto level : CCArrayExt<GJGameLevel*>(levels)) {
            if (m_found.size() < 10 && level->m_demonDifficulty == DIFFS[m_diff].gd)
                m_found.push_back(std::to_string(level->m_levelID.value()));
        }
        nextBatch();
    }
    void loadLevelsFinished(CCArray* levels, char const* key, int) override {
        loadLevelsFinished(levels, key);
    }
    void loadLevelsFailed(char const*) override {
        if (!m_busy) return;
        if (m_found.empty()) return fail("GD servers did not answer, try again");
        open();
    }
    void loadLevelsFailed(char const* key, int) override {
        loadLevelsFailed(key);
    }

    void release_() {
        auto glm = GameLevelManager::sharedState();
        if (glm->m_levelManagerDelegate == this) glm->m_levelManagerDelegate = nullptr;
    }

    void open() {
        release_();
        if (m_found.empty()) return fail("Nothing found, change the filters");
        if (m_found.size() > 10) m_found.resize(10);
        m_busy = false;
        status(fmt::format("Found: {}", m_found.size()));
        auto object = GJSearchObject::create(SearchType::Type19, string::join(m_found, ","));
        CCDirector::get()->pushScene(CCTransitionFade::create(.5f, LevelBrowserLayer::scene(object)));
    }

    void onClose(CCObject* sender) override {
        m_busy = false;
        release_();
        Popup::onClose(sender);
    }

public:
    static PickerPopup* create() {
        auto ret = new PickerPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(PickerMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto menu = this->getChildByID("bottom-menu");
        if (!menu) return true;
        auto spr = CircleButtonSprite::createWithSpriteFrameName("GJ_demonIcon_001.png");
        if (!spr) return true;
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(PickerMenuLayer::onPicker));
        btn->setID("picker-button"_spr);
        menu->addChild(btn);
        menu->updateLayout();
        return true;
    }

    void onPicker(CCObject*) {
        if (auto popup = PickerPopup::create()) popup->show();
    }
};
