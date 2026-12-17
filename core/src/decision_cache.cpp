#include "lucent/decision_cache.hpp"
#include "lucent/sqlite_store.hpp"

#include <algorithm>
#include <cctype>

namespace lucent {

void DecisionCache::load_from_store(const SqliteStore& db, size_t limit) {
    clear();
    auto rows = db.list_decision_cache(limit);
    for (const auto& e : rows) {
        put(e, nullptr);
    }
}

void DecisionCache::clear() {
    entries_.clear();
    insertion_order_.clear();
    lookups_ = 0;
    hits_ = 0;
}

std::string DecisionCache::to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string DecisionCache::normalize_key(const std::string& context_cluster, const std::string& target) {
    return to_lower_ascii(context_cluster) + "::" + to_lower_ascii(target);
}

std::optional<GuardEntry> DecisionCache::lookup(const std::string& context_cluster, const std::string& target) const {
    ++lookups_;
    const std::string key = normalize_key(context_cluster, target);
    if (auto it = entries_.find(key); it != entries_.end()) {
        ++hits_;
        GuardEntry res = it->second;
        if (res.source.empty()) res.source = "cache";
        return res;
    }

    const std::string wild = normalize_key("*", target);
    if (auto it = entries_.find(wild); it != entries_.end()) {
        ++hits_;
        GuardEntry res = it->second;
        if (res.source.empty()) res.source = "cache";
        return res;
    }

    return std::nullopt;
}

void DecisionCache::put(const GuardEntry& entry, SqliteStore* db) {
    const std::string key = normalize_key(entry.context_cluster, entry.target);
    if (entries_.find(key) == entries_.end()) {
        insertion_order_.push_back(key);
    }
    entries_[key] = entry;
    if (db && db->is_open()) {
        GuardEntry norm = entry;
        norm.context_cluster = to_lower_ascii(entry.context_cluster);
        norm.target = to_lower_ascii(entry.target);
        db->upsert_decision_cache(norm);
    }
}

void DecisionCache::remove(const std::string& context_cluster, const std::string& target, SqliteStore* db) {
    const std::string key = normalize_key(context_cluster, target);
    entries_.erase(key);
    insertion_order_.erase(std::remove(insertion_order_.begin(), insertion_order_.end(), key), insertion_order_.end());
    if (db && db->is_open()) {
        db->delete_decision_cache_entry(to_lower_ascii(context_cluster), to_lower_ascii(target));
    }
}

std::vector<GuardEntry> DecisionCache::list_entries(size_t max_count) const {
    std::vector<GuardEntry> out;
    out.reserve(std::min(max_count, insertion_order_.size()));
    for (auto it = insertion_order_.rbegin(); it != insertion_order_.rend() && out.size() < max_count; ++it) {
        if (auto found = entries_.find(*it); found != entries_.end()) {
            out.push_back(found->second);
        }
    }
    return out;
}

int DecisionCache::hit_rate_percent() const noexcept {
    if (lookups_ == 0) return 0;
    return static_cast<int>((hits_ * 100) / lookups_);
}

} // namespace lucent
