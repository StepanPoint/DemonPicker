#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <map>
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

struct PlanEntry {
    int id;
    int tier;
    int percent;
    std::string name;
};

struct Plan {
    std::vector<PlanEntry> levels;
    std::string summary;
};

// Reads local account progress for every level Demon Progression knows
static Plan buildPlan(matjson::Value const& db) {
    struct Item { PlanEntry e; bool done; int hard; std::vector<std::string> tags; };
    std::vector<Item> items;
    std::vector<int> doneTiers;
    std::map<std::string, int> trained;
    auto stats = GameStatsManager::sharedState();
    auto glm = GameLevelManager::sharedState();

    for (auto const& level : db["level-data"]) {
        auto key = level.getKey();
        if (!key) continue;
        int id = numFromString<int>(*key).unwrapOr(0);
        int tier = level["difficulty"].asInt().unwrapOr(-1);
        if (id <= 0 || tier < 0) continue;

        Item item{{id, tier, 0, level["name"].asString().unwrapOr(*key)}, false, 0, {}};
        if (auto saved = glm->getSavedLevel(id)) item.e.percent = saved->m_normalPercent.value();
        item.done = stats->hasCompletedOnlineLevel(id) || item.e.percent >= 100;
        if (level.contains("skillsets"))
            for (auto const& s : level["skillsets"]) item.tags.push_back(s.asString().unwrapOrDefault());
        if (level.contains("xp"))
            for (auto const& x : level["xp"]) item.hard += x.asInt().unwrapOr(0);

        if (item.done) {
            doneTiers.push_back(tier);
            for (auto const& t : item.tags) ++trained[t];
        }
        items.push_back(std::move(item));
    }

    // current tier = third hardest completion, so one lucky beat doesn't inflate it
    std::sort(doneTiers.rbegin(), doneTiers.rend());
    int current = doneTiers.empty() ? 0 : doneTiers[std::min<size_t>(2, doneTiers.size() - 1)];

    std::vector<std::pair<int, std::string>> weak;
    for (auto const& skill : SKILLS)
        if (*skill.xp) weak.push_back({trained[skill.tag], skill.tag});
    std::stable_sort(weak.begin(), weak.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
    weak.resize(3);

    auto isWeak = [&](Item const& item) {
        for (auto const& [count, tag] : weak)
            if (std::find(item.tags.begin(), item.tags.end(), tag) != item.tags.end()) return true;
        return false;
    };

    Plan plan;
    std::vector<int> used;
    auto add = [&](Item const& item) {
        plan.levels.push_back(item.e);
        used.push_back(item.e.id);
    };
    auto isUsed = [&](int id) { return std::find(used.begin(), used.end(), id) != used.end(); };

    // 1. unfinished demons with the most progress
    std::vector<Item const*> started;
    for (auto const& item : items)
        if (!item.done && item.e.percent >= 30 && item.e.tier <= current + 1) started.push_back(&item);
    std::stable_sort(started.begin(), started.end(), [](auto a, auto b) { return a->e.percent > b->e.percent; });
    for (size_t i = 0; i < started.size() && i < 3; ++i) add(*started[i]);

    // 2. steps: warm up on the current tier, then climb
    int const counts[] = {3, 4, 4, 3};
    for (int step = 0; step < 4; ++step) {
        std::vector<Item const*> pool;
        for (auto const& item : items)
            if (!item.done && item.e.tier == current + step && !isUsed(item.e.id)) pool.push_back(&item);
        std::stable_sort(pool.begin(), pool.end(), [&](auto a, auto b) {
            bool wa = isWeak(*a), wb = isWeak(*b);
            if (wa != wb) return wa;
            return a->hard < b->hard;
        });
        for (int i = 0; i < static_cast<int>(pool.size()) && i < counts[step]; ++i) add(*pool[i]);
    }

    plan.summary = fmt::format("Beaten: {} | Tier {} | Train: {}, {}, {}",
        doneTiers.size(), current + 1, weak[0].second, weak[1].second, weak[2].second);
    return plan;
}

class PlanPopup : public Popup {
protected:
    Plan m_plan;
    int m_page = 0;
    CCLabelBMFont* m_rows[8] = {};
    CCLabelBMFont* m_pageLabel = nullptr;

    CCLabelBMFont* text(float y, char const* font) {
        auto l = CCLabelBMFont::create("", font);
        l->setPosition({190.f, y});
        m_mainLayer->addChild(l);
        return l;
    }

    void button(char const* caption, float x, std::function<void()> action) {
        auto spr = ButtonSprite::create(caption);
        spr->setScale(.7f);
        auto btn = CCMenuItemExt::createSpriteExtra(spr, [action](auto) { action(); });
        btn->setPosition({x, 28.f});
        m_buttonMenu->addChild(btn);
    }

    int pages() const { return (static_cast<int>(m_plan.levels.size()) + 7) / 8; }

    void show_page() {
        for (int i = 0; i < 8; ++i) {
            size_t n = m_page * 8 + i;
            std::string line;
            if (n < m_plan.levels.size()) {
                auto const& e = m_plan.levels[n];
                line = fmt::format("{}. {}  (tier {}, {}%)", n + 1, e.name, e.tier + 1, e.percent);
            }
            m_rows[i]->setString(line.c_str());
            m_rows[i]->limitLabelWidth(340.f, .4f, .1f);
        }
        m_pageLabel->setString(fmt::format("{}/{}", m_page + 1, std::max(1, pages())).c_str());
    }

    void turn(int d) {
        int count = std::max(1, pages());
        m_page = (m_page + d + count) % count;
        show_page();
    }

    void openLevels() {
        std::vector<std::string> ids;
        for (size_t n = m_page * 8; n < m_plan.levels.size() && n < static_cast<size_t>(m_page * 8 + 8); ++n)
            ids.push_back(std::to_string(m_plan.levels[n].id));
        if (ids.empty()) return;
        auto object = GJSearchObject::create(SearchType::Type19, string::join(ids, ","));
        CCDirector::get()->pushScene(CCTransitionFade::create(.5f, LevelBrowserLayer::scene(object)));
    }

    bool init(Plan plan) {
        if (!Popup::init(380.f, 270.f)) return false;
        m_plan = std::move(plan);
        this->setTitle("Progression List");

        auto summary = text(228.f, "goldFont.fnt");
        summary->setString(m_plan.summary.c_str());
        summary->limitLabelWidth(350.f, .5f, .1f);

        for (int i = 0; i < 8; ++i) m_rows[i] = text(204.f - i * 19.f, "bigFont.fnt");
        m_pageLabel = text(52.f, "goldFont.fnt");
        m_pageLabel->setScale(.5f);

        button("Prev", 70.f, [this] { turn(-1); });
        button("Open", 190.f, [this] { openLevels(); });
        button("Next", 310.f, [this] { turn(1); });
        show_page();
        return true;
    }

public:
    static PlanPopup* create(Plan plan) {
        auto ret = new PlanPopup();
        if (ret->init(std::move(plan))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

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
        find->setPosition({100.f, 34.f});
        m_buttonMenu->addChild(find);

        auto plan = CCMenuItemExt::createSpriteExtra(
            ButtonSprite::create("Analyze"), [this](auto) { analyze(); });
        plan->setPosition({235.f, 34.f});
        m_buttonMenu->addChild(plan);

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

        withDatabase([this] { pick(); });
    }

    void withDatabase(std::function<void()> next) {
        if (m_db.contains("level-data")) return next();
        auto req = web::WebRequest();
        m_dbTask.spawn(req.get(GDDP_URL), [this, next](web::WebResponse res) {
            auto json = res.json();
            if (!res.ok() || json.isErr() || !json.unwrap().contains("level-data"))
                return fail("Can't load Demon Progression data");
            m_db = json.unwrap();
            next();
        });
    }

    void analyze() {
        if (m_busy) return;
        m_busy = true;
        status("Analyzing...");
        withDatabase([this] {
            auto plan = buildPlan(m_db);
            m_busy = false;
            if (plan.levels.empty()) return status("No levels left for your tier");
            status("");
            if (auto popup = PlanPopup::create(std::move(plan))) popup->show();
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
        auto spr = CCSprite::create("demon-btn.png"_spr);
        if (!spr) return true;
        spr->setScale(46.f / spr->getContentSize().width);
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
