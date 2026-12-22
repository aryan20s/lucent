#pragma once

#include "lucent/types.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace lucent {

// A database connection that keeps its prepared statements.
struct SqlConnection {
    struct Prepared {
        sqlite3_stmt* st = nullptr;
        bool busy = false;
    };
    sqlite3* db = nullptr;
    std::unordered_map<std::string, Prepared> prepared;

    explicit operator bool() const noexcept { return db != nullptr; }
    bool open(const std::string& path, const char* schema);
    void close();
};

// Recorded activity and the time counted toward daily limits, kept apart from the user's own data:
//  - activity/<device>-YYYY-MM.db: one file per device and month (of the 4 AM day, like day buckets). Each
//    distinct window is stored once and events refer to it by number. A finished month never changes.
//  - activity-totals.db: which category each window is in, time per hour, and use per limit and day. It is
//    worked out from the month files and the category rules, and rebuilt whenever it does not match them.
// Not thread-safe: SqliteStore calls it under its own lock.
class ActivityFiles {
public:
    ActivityFiles() = default;
    ~ActivityFiles();
    ActivityFiles(const ActivityFiles&) = delete;
    ActivityFiles& operator=(const ActivityFiles&) = delete;

    // `db_path` is the main database; the files go beside it, or in memory when it is in memory.
    // `rules` give windows their category wherever the totals have to be rebuilt.
    bool open(const std::string& db_path, const std::string& device, const std::vector<CategoryRule>& rules);
    void close();
    bool is_open() const noexcept { return totals_.db != nullptr; }
    // Deletes every month file and the totals.
    bool clear();

    // Adds the event (id 0, set on success) or updates it. An event updated to no length is removed.
    bool upsert_event(ActivityEvent& ev);
    int insert_events(const std::vector<ActivityEvent>& events);
    // Adds the span, or updates it when it is the one written last.
    bool add_span(const UsageSpan& span);

    // Adds one month from before activity had files of its own, exactly once per `token`.
    bool import_month(const std::string& token, const std::vector<ActivityEvent>& events,
                      const std::vector<UsageSpan>& spans, const std::vector<CategoryRule>& rules);

    // Empty `days` is all time, here and below.
    std::vector<ActivityEvent> events(const std::vector<std::string>& days, const std::string& filter);
    // Time per window over the days, each as one event of that length.
    std::vector<ActivityEvent> window_totals(const std::vector<std::string>& days);
    // Time per hour and category, each as one event starting with its hour.
    std::vector<ActivityEvent> hour_totals(const std::vector<std::string>& days);
    ActivitySummary summary(const std::vector<std::string>& days, const std::string& filter, size_t max_items);

    std::vector<UsageSpan> spans(const std::vector<std::string>& days);
    // Use per limit and day, each as one span of that length.
    std::vector<UsageSpan> limit_totals(const std::vector<std::string>& days);
    int64_t used_seconds(const std::string& rule_id, const std::string& day);

    // Puts every stored window in the category `rules` give it; returns how many events changed.
    int reclassify(const std::vector<CategoryRule>& rules);
    std::vector<std::string> seen_apps();

private:
    struct File {
        std::string device;
        int month = 0; // year * 12 + month - 1
        int id = 0;    // in the totals
    };
    struct Month {
        SqlConnection db;
        int file = 0;
        int month = 0;
        uint64_t used = 0;
        bool cats_loaded = false;
        std::vector<int> cats; // category by window id
    };
    struct Window {
        std::string app, title, domain, url;
        bool away = false;
    };
    struct Item {
        std::string app, domain;
        bool away = false;
    };
    struct Category {
        std::string name;
        LifeBucket bucket = LifeBucket::Rest;
    };
    struct Day {
        int month = 0;
        int day = 0;
    };
    // An event without its texts
    struct Piece {
        int64_t start = 0, end = 0;
        int cat = 0;
        int ref = 0; // window or item
        const std::string* file = nullptr;
        bool away = false;
    };
    using Files = std::map<std::string, File>; // by name without ".db", so months of a device are in order

    static bool parse_day(const std::string& bucket, Day& out);
    static std::string day_name(int month, int day);
    static std::string file_name(const std::string& device, int month);

    bool open_totals();
    void load_ids();
    void forget_missing();
    void close_months();
    std::string path_of(const std::string& name) const;
    Month* month(const std::string& name);
    Month* month_for(const std::string& device, int month);
    // Runs `write` in one transaction on the month and one on the totals, and marks both as in step.
    template <class F> bool change(Month& m, F&& write);
    bool in_step(const std::string& name, File& file);
    bool rebuild(const std::string& name, const std::vector<CategoryRule>& rules);

    int window_id(Month& m, const ActivityEvent& ev);
    bool put_event(Month& m, ActivityEvent& ev, int day);
    bool put_span(Month& m, const UsageSpan& span, int day, int64_t id);
    bool update_used(int month, int day, const std::string& rule_id);
    void load_cats(Month& m);
    int cat_of(Month& m, int window);
    bool set_cat(Month& m, int window, int cat);
    int category_id(const std::string& name, LifeBucket bucket);
    int item_id(const std::string& app, const std::string& domain, bool away);
    bool window(Month& m, int id, Window& out);
    // Adds (or takes away) an event's seconds, split at each local hour. change() writes the sums.
    void add_hours(int day, int64_t start, int64_t secs, int item, int cat, int sign);

    // The own files that hold any of `days`, with the days of the month wanted from each ("" for all).
    std::vector<std::pair<std::string, std::string>> own_months(const std::vector<std::string>& days) const;
    std::vector<ActivityEvent> timeline_of(std::vector<Piece> pieces);

    bool memory_ = false;
    std::string dir_;         // of the month files, in UTF-8
    std::string totals_path_;
    std::string device_;
    SqlConnection totals_;
    Files files_;
    std::map<std::string, Month> months_; // open ones: the few used last, or all of them in memory
    uint64_t clock_ = 0;
    std::vector<Item> items_;          // by id
    std::vector<Category> categories_; // by id
    std::unordered_map<std::string, int> item_ids_, category_ids_;
    std::map<std::tuple<int, int64_t, int, int>, int64_t> new_hours_; // by day, hour, item and category
    int64_t hour_start_ = 0; // the local hour looked up last
    // Where the span written last is, so its next update replaces it
    std::string last_span_, last_span_file_;
    int last_span_day_ = 0;
    int64_t last_span_id_ = 0;
};

} // namespace lucent
