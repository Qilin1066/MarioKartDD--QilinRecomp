#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace qilin::host {

// Keep the first instance of each system name and reserve all of those names
// before looking for suffixes. An actual "Monitor (2)" can appear anywhere.
inline std::vector<std::string> distinct_device_names(const std::vector<std::string>& raw) {
    std::unordered_set<std::string> taken(raw.begin(), raw.end());
    std::unordered_map<std::string, unsigned> next;
    std::vector<std::string> names = raw;
    for (std::string& name : names) {
        if (name.empty()) continue;
        auto [entry, first] = next.try_emplace(name, 2);
        if (first) continue;
        std::string candidate;
        do {
            candidate = name + " (" + std::to_string(entry->second++) + ")";
        } while (!taken.insert(candidate).second);
        name = candidate;
    }
    return names;
}

}  // namespace qilin::host
