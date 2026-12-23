#pragma once
// ============================================================================
// What a project shows of the editor. Everything the engine has is compiled into
// the editor and into every game, and always works: a feature that is off only
// takes its menu entries and windows out of the way.
// ============================================================================
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::project {

enum class Feature : uint32_t { Animation, Networking, AI, Terrain, Count };

struct FeatureInfo {
    Feature     id;
    const char* key;         // stable identifier written to the manifest
    const char* name;        // human display name
    const char* desc;        // one-line description for the launcher UI
    bool        default_on;  // ticked by default in a new project
};

// All of them, in the order they are shown in.
const std::vector<FeatureInfo>& feature_table();
const FeatureInfo*              feature_by_key(const std::string& key);

// A set of enabled features (bitmask over Feature).
class FeatureSet {
public:
    bool has(Feature f) const { return (mask_ >> uint32_t(f)) & 1u; }
    void set(Feature f, bool on) {
        const uint32_t bit = 1u << uint32_t(f);
        if (on) mask_ |= bit; else mask_ &= ~bit;
    }
    void enable(Feature f) { set(f, true); }

    uint32_t raw() const { return mask_; }
    void     set_raw(uint32_t m) { mask_ = m; }

    static FeatureSet defaults();  // the default_on subset
    static FeatureSet all();       // everything on (used by non-launcher runtime modes)
    static FeatureSet none() { return FeatureSet{}; }

private:
    uint32_t mask_ = 0;
};

} // namespace schizo::project
