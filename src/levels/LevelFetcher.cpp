#include "LevelFetcher.hpp"

#include "CompletionChecker.hpp"
#include "LevelFilter.hpp"

#include <algorithm>
#include <chrono>
#include <unordered_map>

using namespace geode::prelude;

namespace warmup {
    namespace {
        using Clock = std::chrono::steady_clock;

        constexpr int MAX_PAGES = 3;
        constexpr float REQUEST_GAP = 2.f;   // seconds between server requests
        constexpr float TIMEOUT = 15.f;
        constexpr auto CACHE_TIME = std::chrono::minutes(5);

        struct CachedPage {
            LevelFetcher::Levels levels;
            Clock::time_point time;
        };

        // Never destroyed, so no game objects are released while the game exits.
        std::unordered_map<std::string, CachedPage>& pageCache() {
            static auto cache = new std::unordered_map<std::string, CachedPage>();
            return *cache;
        }

        Clock::time_point s_lastRequest;
    }

    LevelFetcher* LevelFetcher::create() {
        auto fetcher = new LevelFetcher();
        if (fetcher->init()) {
            fetcher->autorelease();
            return fetcher;
        }
        delete fetcher;
        return nullptr;
    }

    LevelFetcher::~LevelFetcher() {
        this->detach();
    }

    void LevelFetcher::onExit() {
        this->detach();
        CCNode::onExit();
    }

    void LevelFetcher::detach() {
        auto manager = GameLevelManager::sharedState();
        if (manager->m_levelManagerDelegate == this) {
            manager->m_levelManagerDelegate = nullptr;
        }
    }

    void LevelFetcher::fetch(Difficulty difficulty, size_t wanted, Callback callback) {
        if (m_busy) return;
        m_busy = true;
        m_difficulty = difficulty;
        m_wanted = wanted;
        m_callback = std::move(callback);
        m_results.clear();
        m_page = 0;
        this->nextPage();
    }

    void LevelFetcher::nextPage() {
        auto search = GJSearchObject::create(SearchType::Search);
        search->m_page = m_page;
        search->m_starFilter = true;
        search->m_length = "0,1,2,3,4"; // every length except Platformer (5)
        if (m_difficulty == Difficulty::Hard) {
            search->m_difficulty = "3";
        }
        else {
            search->m_difficulty = "-2"; // demon
            // Easy Demon = 1 ... Insane Demon = 4
            search->m_demonFilter = static_cast<GJDifficulty>(static_cast<int>(m_difficulty));
        }
        m_search = search;
        m_key = search->getKey();

        auto cached = pageCache().find(m_key);
        if (cached != pageCache().end() && Clock::now() - cached->second.time < CACHE_TIME) {
            auto levels = cached->second.levels;
            this->addPage(levels);
            return;
        }

        auto elapsed = std::chrono::duration<float>(Clock::now() - s_lastRequest).count();
        if (elapsed < REQUEST_GAP) {
            this->scheduleOnce(schedule_selector(LevelFetcher::sendRequest), REQUEST_GAP - elapsed);
        }
        else {
            this->sendRequest(0.f);
        }
    }

    void LevelFetcher::sendRequest(float) {
        s_lastRequest = Clock::now();
        this->scheduleOnce(schedule_selector(LevelFetcher::onTimeout), TIMEOUT);

        auto manager = GameLevelManager::sharedState();
        manager->m_levelManagerDelegate = this;
        manager->getOnlineLevels(m_search);
    }

    void LevelFetcher::loadLevelsFinished(CCArray* levels, char const* key) {
        if (!m_busy || !key || m_key != key) return;
        this->unschedule(schedule_selector(LevelFetcher::onTimeout));
        this->detach();

        Levels page;
        if (levels) {
            for (auto level : CCArrayExt<GJGameLevel*>(levels)) {
                page.emplace_back(level);
            }
        }
        if (!page.empty()) pageCache()[m_key] = { page, Clock::now() };
        this->addPage(page);
    }

    void LevelFetcher::loadLevelsFinished(CCArray* levels, char const* key, int) {
        this->loadLevelsFinished(levels, key);
    }

    void LevelFetcher::loadLevelsFailed(char const* key) {
        if (!m_busy || !key || m_key != key) return;
        this->unschedule(schedule_selector(LevelFetcher::onTimeout));
        this->detach();
        this->finish("No results or network error");
    }

    void LevelFetcher::loadLevelsFailed(char const* key, int) {
        this->loadLevelsFailed(key);
    }

    void LevelFetcher::onTimeout(float) {
        this->detach();
        this->finish("The server did not answer in time");
    }

    void LevelFetcher::addPage(Levels const& page) {
        for (auto const& level : page) m_results.push_back(level);

        auto fresh = std::count_if(m_results.begin(), m_results.end(), [this](auto const& level) {
            return matches(level, m_difficulty) && !isCompleted(level);
        });

        if (!page.empty() && static_cast<size_t>(fresh) < m_wanted && ++m_page < MAX_PAGES) {
            this->nextPage();
        }
        else {
            this->finish(m_results.empty() ? "No levels found" : "");
        }
    }

    void LevelFetcher::finish(std::string const& error) {
        m_busy = false;
        // Levels from earlier pages are still usable if a later page failed.
        if (m_callback) m_callback(m_results, m_results.empty() ? error : "");
    }
}
