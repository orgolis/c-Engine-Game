#pragma once
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::ecs {
struct StatBand {
    std::string source;
    float lower, upper, bonus;
};
struct RollBudget {
    int low = 0, high = 0, min_count = 0, max_count = 0;
    std::vector<std::string> stats;
};
struct ProjectStatRules {
    std::unordered_map<std::string, std::vector<StatBand>> bands;
    std::unordered_map<std::string, RollBudget> pools;
    std::vector<std::pair<std::string, std::string>> passive_gains;
    std::unordered_map<std::string, std::string> items;
};
inline ProjectStatRules& project_stats() {
    static ProjectStatRules rules;
    return rules;
}
inline void load_stat_rules(std::istream& in) {
    ProjectStatRules rules;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream row(line.substr(0, line.find('#')));
        std::string kind, key;
        if (!(row >> kind >> key)) continue;
        if (kind == "curve") {
            StatBand band{};
            if (row >> band.source >> band.lower >> band.upper >> band.bonus &&
                std::isfinite(band.bonus) && band.upper > band.lower)
                rules.bands[key].push_back(band);
        } else if (kind == "passive_gain") {
            std::string rate;
            if (row >> rate) rules.passive_gains.push_back({key, rate});
        } else if (kind == "pool") {
            RollBudget pool;
            if (!(row >> pool.low >> pool.high >> pool.min_count >> pool.max_count)) continue;
            for (std::string s; row >> s;)
                if (std::find(pool.stats.begin(), pool.stats.end(), s) == pool.stats.end()) pool.stats.push_back(s);
            if (pool.min_count >= 1 && pool.max_count >= pool.min_count && pool.max_count <= 32 &&
                pool.max_count <= static_cast<int>(pool.stats.size()) && pool.high >= pool.low &&
                pool.high <= 10000 && pool.low >= pool.max_count * (pool.max_count + 1) / 2)
                rules.pools[key] = std::move(pool);
        } else if (kind == "roll") {
            std::string pool;
            if (row >> pool) rules.items[key] = pool;
        }
    }
    project_stats() = std::move(rules);
}
template<class Attributes>
inline float stat_curve(const Attributes* attrs, const std::string& key) {
    if (!attrs || project_stats().bands.empty()) return 0;
    auto it = project_stats().bands.find(key);
    if (it == project_stats().bands.end()) return 0;
    float result = 0;
    for (const auto& b : it->second) {
        const float fraction = (attrs->get(b.source) - b.lower) / (b.upper - b.lower);
        result += std::clamp(fraction, 0.0f, 1.0f) * b.bonus;
    }
    return result;
}
} // namespace schizo::ecs
