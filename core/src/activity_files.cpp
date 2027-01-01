#include "lucent/activity_files.hpp"
#include "lucent/activity.hpp"
#include "lucent/rule_match.hpp"
#include "lucent/text_util.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <unordered_set>

namespace lucent {

namespace {

namespace fs = std::filesystem;

constexpr size_t kOpenMonths = 3;
constexpr size_t kTimelineMax = 600;
constexpr size_t kExactTimelineDays = 7; // longer ranges draw one piece per hour

constexpr const char* kMonthSchema = R"SQL(
    CREATE TABLE IF NOT EXISTS about (key TEXT PRIMARY KEY, value) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS windows (
        id INTEGER PRIMARY KEY, hash INTEGER NOT NULL, app TEXT NOT NULL, title TEXT NOT NULL,
        domain TEXT NOT NULL, url TEXT NOT NULL, away INTEGER NOT NULL);
    CREATE INDEX IF NOT EXISTS windows_hash ON windows(hash);
    CREATE TABLE IF NOT EXISTS events (
        day INTEGER NOT NULL, id INTEGER NOT NULL, start INTEGER NOT NULL, secs INTEGER NOT NULL,
        win INTEGER NOT NULL, PRIMARY KEY (day, id)) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS reasons (
        id INTEGER PRIMARY KEY, rule TEXT NOT NULL, kind TEXT NOT NULL, text TEXT NOT NULL, app TEXT NOT NULL,
        UNIQUE (rule, kind, text, app));
    CREATE TABLE IF NOT EXISTS spans (
        day INTEGER NOT NULL, id INTEGER NOT NULL, start INTEGER NOT NULL, secs INTEGER NOT NULL,
        exempt INTEGER NOT NULL, reason INTEGER NOT NULL, PRIMARY KEY (day, id)) WITHOUT ROWID;
    INSERT OR IGNORE INTO about VALUES ('version', 1), ('changes', 0);
)SQL";

constexpr const char* kTotalsSchema = R"SQL(
    CREATE TABLE IF NOT EXISTS files (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, changes INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS items (
        id INTEGER PRIMARY KEY, app TEXT NOT NULL, domain TEXT NOT NULL, away INTEGER NOT NULL, UNIQUE (app, domain, away));
    CREATE TABLE IF NOT EXISTS categories (id INTEGER PRIMARY KEY, name TEXT NOT NULL, bucket INTEGER NOT NULL, UNIQUE (name, bucket));
    CREATE TABLE IF NOT EXISTS window_categories (
        file INTEGER NOT NULL, win INTEGER NOT NULL, cat INTEGER NOT NULL, PRIMARY KEY (file, win)) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS hours (
        file INTEGER NOT NULL, day INTEGER NOT NULL, hour INTEGER NOT NULL, item INTEGER NOT NULL, cat INTEGER NOT NULL,
        secs INTEGER NOT NULL, PRIMARY KEY (file, day, hour, item, cat)) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS used (
        month INTEGER NOT NULL, day INTEGER NOT NULL, rule TEXT NOT NULL, secs INTEGER NOT NULL,
        PRIMARY KEY (month, day, rule)) WITHOUT ROWID;
)SQL";

constexpr size_t kPreparedMax = 64;

bool exec(const SqlConnection& c, const std::string& sql) {
    return c.db && sqlite3_exec(c.db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

// One prepared statement, kept by its connection for the next use. A statement that did not compile binds nothing and has no rows.
class Stmt {
public:
    Stmt(SqlConnection& c, const std::string& sql) {
        if (!c.db) return;
        if (const auto it = c.prepared.find(sql); it != c.prepared.end() && !it->second.busy) {
            kept_ = &it->second;
            kept_->busy = true;
            st_ = kept_->st;
        } else if (sqlite3_prepare_v2(c.db, sql.c_str(), -1, &st_, nullptr) != SQLITE_OK) {
            st_ = nullptr;
        } else if (it == c.prepared.end() && c.prepared.size() < kPreparedMax) {
            kept_ = &c.prepared.emplace(sql, SqlConnection::Prepared{st_, true}).first->second;
        }
    }
    ~Stmt() {
        if (!kept_) {
            sqlite3_finalize(st_);
            return;
        }
        sqlite3_reset(st_);
        sqlite3_clear_bindings(st_);
        kept_->busy = false;
    }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    template <class... A> Stmt& bind(const A&... args) {
        if (st_) {
            sqlite3_reset(st_);
            int i = 0;
            (put(++i, args), ...);
        }
        return *this;
    }
    bool row() { return st_ && sqlite3_step(st_) == SQLITE_ROW; }
    bool run() { return st_ && sqlite3_step(st_) == SQLITE_DONE; }
    int64_t num(int col) const { return sqlite3_column_int64(st_, col); }
    int small(int col) const { return sqlite3_column_int(st_, col); }
    std::string text(int col) const {
        const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(st_, col));
        return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(st_, col))) : std::string();
    }

private:
    void put(int i, int64_t v) { sqlite3_bind_int64(st_, i, v); }
    void put(int i, int v) { sqlite3_bind_int(st_, i, v); }
    void put(int i, bool v) { sqlite3_bind_int(st_, i, v ? 1 : 0); }
    void put(int i, const std::string& v) { sqlite3_bind_text(st_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT); }
    sqlite3_stmt* st_ = nullptr;
    SqlConnection::Prepared* kept_ = nullptr;
};

fs::path to_path(const std::string& utf8) {
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string from_path(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

void remove_db(const std::string& path) {
    std::error_code ec;
    for (const char* tail : {"", "-wal", "-shm"}) fs::remove(to_path(path + tail), ec);
}

int64_t hash_of(const ActivityEvent& ev) {
    uint64_t h = 1469598103934665603ULL;
    const auto mix = [&h](const std::string& s) {
        for (const char c : s) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        h = (h ^ 0x1FU) * 1099511628211ULL;
    };
    mix(ev.app_exe);
    mix(ev.window_title);
    mix(ev.domain);
    mix(ev.url);
    return static_cast<int64_t>(h);
}

// An event's id names its month, its day and its number in that day
int64_t event_id(int month, int day, int64_t n) {
    return (static_cast<int64_t>(month) << 36) | (static_cast<int64_t>(day) << 31) | n;
}

std::string and_days(const std::string& days) {
    return days.empty() ? std::string() : " AND day IN (" + days + ")";
}

} // namespace

bool SqlConnection::open(const std::string& path, const char* schema) {
    close();
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db, 3000);
        if (exec(*this, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA temp_store=MEMORY;") && exec(*this, schema)) return true;
    }
    close();
    return false;
}

void SqlConnection::close() {
    for (auto& [sql, p] : prepared) sqlite3_finalize(p.st);
    prepared.clear();
    sqlite3_close(db);
    db = nullptr;
}

ActivityFiles::~ActivityFiles() {
    close();
}

bool ActivityFiles::parse_day(const std::string& b, Day& out) {
    if (b.size() != 10 || b[4] != '-' || b[7] != '-') return false;
    for (const size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
        if (b[i] < '0' || b[i] > '9') return false;
    }
    const int m = (b[5] - '0') * 10 + b[6] - '0';
    out.day = (b[8] - '0') * 10 + b[9] - '0';
    out.month = ((b[0] - '0') * 1000 + (b[1] - '0') * 100 + (b[2] - '0') * 10 + b[3] - '0') * 12 + m - 1;
    return m >= 1 && m <= 12 && out.day >= 1 && out.day <= 31;
}

std::string ActivityFiles::day_name(int month, int day) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", month / 12, month % 12 + 1, day);
    return buf;
}

std::string ActivityFiles::file_name(const std::string& device, int month) {
    std::string out;
    for (const char c : device) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
        out += plain ? c : '_';
    }
    return out + "-" + day_name(month, 1).substr(0, 7);
}

std::string ActivityFiles::path_of(const std::string& name) const {
    return memory_ ? std::string(":memory:") : dir_ + "/" + name + ".db";
}

// ---------------------------------------------------------------------------------------------
// Opening, closing and keeping the totals in step
// ---------------------------------------------------------------------------------------------

bool ActivityFiles::open(const std::string& db_path, const std::string& device, const std::vector<CategoryRule>& rules) {
    close();
    device_ = device;
    memory_ = db_path == ":memory:" || db_path.rfind("file:", 0) == 0;
    if (!memory_) {
        const fs::path base = to_path(db_path).parent_path();
        dir_ = from_path(base / "activity");
        totals_path_ = from_path(base / "activity-totals.db");
        std::error_code ec;
        fs::create_directories(to_path(dir_), ec);
        for (const auto& entry : fs::directory_iterator(to_path(dir_), ec)) {
            if (entry.path().extension() != ".db") continue;
            const std::string name = from_path(entry.path().stem());
            Day first;
            if (name.size() < 9 || name[name.size() - 8] != '-' || !parse_day(name.substr(name.size() - 7) + "-01", first)) continue;
            files_[name] = File{name.substr(0, name.size() - 8), first.month, 0};
        }
    }
    if (!open_totals()) return false;
    forget_missing();
    for (auto& [name, file] : files_) {
        if (!in_step(name, file)) rebuild(name, rules);
    }
    return true;
}

bool ActivityFiles::open_totals() {
    const std::string path = memory_ ? std::string(":memory:") : totals_path_;
    if (!totals_.open(path, kTotalsSchema)) {
        if (memory_) return false;
        remove_db(path); // unreadable: everything in it can be worked out again
        if (!totals_.open(path, kTotalsSchema)) return false;
    }
    load_ids();
    return true;
}

void ActivityFiles::load_ids() {
    items_.assign(1, {});
    categories_.assign(1, {});
    item_ids_.clear();
    category_ids_.clear();
    const auto keep = [](auto& list, int id, auto value) {
        if (static_cast<size_t>(id) >= list.size()) list.resize(static_cast<size_t>(id) + 1);
        list[static_cast<size_t>(id)] = std::move(value);
    };
    Stmt items(totals_, "SELECT id, app, domain, away FROM items;");
    while (items.row()) {
        Item it{items.text(1), items.text(2), items.small(3) != 0};
        item_ids_[it.app + '\x1F' + it.domain + (it.away ? "\x1F" : "")] = items.small(0);
        keep(items_, items.small(0), std::move(it));
    }
    Stmt cats(totals_, "SELECT id, name, bucket FROM categories;");
    while (cats.row()) {
        Category c{cats.text(1), static_cast<LifeBucket>(cats.small(2))};
        category_ids_[c.name + '\x1F' + std::to_string(cats.small(2))] = cats.small(0);
        keep(categories_, cats.small(0), std::move(c));
    }
}

// Totals of month files that were deleted or moved away.
void ActivityFiles::forget_missing() {
    std::vector<std::pair<int, std::string>> gone;
    {
        Stmt all(totals_, "SELECT id, name FROM files;");
        while (all.row()) {
            if (files_.count(all.text(1)) == 0) gone.emplace_back(all.small(0), all.text(1));
        }
    }
    for (const auto& [id, name] : gone) {
        const std::string n = std::to_string(id);
        exec(totals_, "BEGIN; DELETE FROM window_categories WHERE file=" + n + "; DELETE FROM hours WHERE file=" + n +
                          "; DELETE FROM files WHERE id=" + n + "; COMMIT;");
        Day first;
        if (name.size() < 7 || !parse_day(name.substr(name.size() - 7) + "-01", first)) continue;
        const bool other = std::any_of(files_.begin(), files_.end(), [&](const auto& f) { return f.second.month == first.month; });
        if (!other) exec(totals_, "DELETE FROM used WHERE month=" + std::to_string(first.month) + ";");
    }
}

void ActivityFiles::close_months() {
    for (auto& [name, m] : months_) m.db.close();
    months_.clear();
}

void ActivityFiles::close() {
    close_months();
    totals_.close();
    files_.clear();
    last_span_.clear();
}

bool ActivityFiles::clear() {
    if (!totals_) return false;
    std::vector<std::string> names;
    for (const auto& [name, file] : files_) names.push_back(name);
    close();
    bool ok = true;
    if (!memory_) {
        for (const std::string& name : names) {
            const std::string path = path_of(name);
            remove_db(path);
            std::error_code ec;
            if (!fs::exists(to_path(path), ec)) continue;
            // Something else has it open: empty it instead
            SqlConnection db;
            ok = db.open(path, kMonthSchema) &&
                 exec(db, "DELETE FROM events; DELETE FROM spans; DELETE FROM windows; DELETE FROM reasons; VACUUM;") && ok;
            db.close();
        }
        remove_db(totals_path_);
    }
    return open_totals() && ok &&
           exec(totals_, "DELETE FROM files; DELETE FROM window_categories; DELETE FROM hours; DELETE FROM used;");
}

ActivityFiles::Month* ActivityFiles::month(const std::string& name) {
    if (const auto it = months_.find(name); it != months_.end()) {
        it->second.used = ++clock_;
        return &it->second;
    }
    const auto file = files_.find(name);
    if (file == files_.end()) return nullptr;
    while (!memory_ && months_.size() >= kOpenMonths) {
        const auto oldest = std::min_element(months_.begin(), months_.end(),
                                             [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
        oldest->second.db.close();
        months_.erase(oldest);
    }
    Month m;
    if (!m.db.open(path_of(name), kMonthSchema)) return nullptr;
    m.file = file->second.id;
    m.month = file->second.month;
    m.used = ++clock_;
    return &months_.emplace(name, std::move(m)).first->second;
}

ActivityFiles::Month* ActivityFiles::month_for(const std::string& device, int month_no) {
    if (!totals_) return nullptr;
    const std::string name = file_name(device.empty() ? device_ : device, month_no);
    if (files_.count(name) == 0) {
        Stmt add(totals_, "INSERT INTO files (name, changes) VALUES (?, 0) ON CONFLICT(name) DO UPDATE SET changes=0 RETURNING id;");
        if (!add.bind(name).row()) return nullptr;
        files_[name] = File{device.empty() ? device_ : device, month_no, add.small(0)};
    }
    return month(name);
}

template <class F>
bool ActivityFiles::change(Month& m, F&& write) {
    if (!exec(m.db, "BEGIN IMMEDIATE;")) return false;
    if (!exec(totals_, "BEGIN IMMEDIATE;")) {
        exec(m.db, "ROLLBACK;");
        return false;
    }
    new_hours_.clear();
    bool ok = write();
    for (const auto& [key, secs] : new_hours_) {
        if (!ok) break;
        if (secs == 0) continue;
        const auto& [day, hour, item, cat] = key;
        Stmt add(totals_, "INSERT INTO hours (file, day, hour, item, cat, secs) VALUES (?1,?2,?3,?4,?5,?6) "
                          "ON CONFLICT(file, day, hour, item, cat) DO UPDATE SET secs=secs+?6;");
        ok = add.bind(m.file, day, hour, item, cat, secs).run();
    }
    new_hours_.clear();
    // Both count the changes made: unequal counts mean one of the two was not written
    ok = ok && exec(m.db, "UPDATE about SET value=value+1 WHERE key='changes';");
    int64_t changes = 0;
    if (ok) {
        Stmt now(m.db, "SELECT value FROM about WHERE key='changes';");
        ok = now.row();
        if (ok) changes = now.num(0);
    }
    ok = ok && Stmt(totals_, "UPDATE files SET changes=? WHERE id=?;").bind(changes, m.file).run();
    if (ok && exec(m.db, "COMMIT;")) {
        if (!exec(totals_, "COMMIT;")) exec(totals_, "ROLLBACK;"); // put right at the next start
        return true;
    }
    exec(m.db, "ROLLBACK;");
    exec(totals_, "ROLLBACK;");
    m.cats_loaded = false;
    m.cats.clear();
    load_ids(); // the new ones went with the transaction
    return false;
}

bool ActivityFiles::in_step(const std::string& name, File& file) {
    int64_t known = -1;
    {
        Stmt get(totals_, "SELECT id, changes FROM files WHERE name=?;");
        if (get.bind(name).row()) {
            file.id = get.small(0);
            known = get.num(1);
        }
    }
    if (file.id == 0) {
        Stmt add(totals_, "INSERT INTO files (name, changes) VALUES (?, -1) RETURNING id;");
        if (add.bind(name).row()) file.id = add.small(0);
    }
    Month* m = month(name);
    if (!m) return true; // unreadable: left alone
    Stmt now(m->db, "SELECT value FROM about WHERE key='changes';");
    return now.row() && now.num(0) == known;
}

bool ActivityFiles::rebuild(const std::string& name, const std::vector<CategoryRule>& rules) {
    Month* m = month(name);
    if (!m) return false;
    const bool own = files_[name].device == device_;
    std::vector<std::pair<int, std::string>> limits;
    {
        Stmt used(m->db, "SELECT DISTINCT day, rule FROM spans JOIN reasons ON reasons.id=reason;");
        while (used.row()) limits.emplace_back(used.small(0), used.text(1));
    }
    return change(*m, [&]() {
        const std::string id = std::to_string(m->file);
        bool ok = exec(totals_, "DELETE FROM window_categories WHERE file=" + id + "; DELETE FROM hours WHERE file=" + id + ";");
        m->cats.clear();
        m->cats_loaded = true;
        std::vector<int> item(1, 0);
        Stmt wins(m->db, "SELECT id, app, title, domain, url, away FROM windows ORDER BY id;");
        while (own && ok && wins.row()) {
            const int w = wins.small(0);
            const bool away = wins.small(5) != 0;
            const ClassifiedActivity c = ActivityTracker::classify(wins.text(1), wins.text(2), wins.text(3), wins.text(4), away, rules);
            ok = set_cat(*m, w, category_id(c.category, c.bucket));
            item.resize(static_cast<size_t>(w) + 1);
            item[static_cast<size_t>(w)] = item_id(wins.text(1), wins.text(3), away);
        }
        Stmt evs(m->db, "SELECT day, start, secs, win FROM events;");
        while (own && ok && evs.row()) {
            const int w = evs.small(3);
            if (static_cast<size_t>(w) >= item.size()) continue;
            add_hours(evs.small(0), evs.num(1), evs.num(2), item[static_cast<size_t>(w)], cat_of(*m, w), 1);
        }
        for (const auto& [day, rule] : limits) ok = ok && update_used(m->month, day, rule);
        return ok;
    });
}

// ---------------------------------------------------------------------------------------------
// Categories, items and hours
// ---------------------------------------------------------------------------------------------

int ActivityFiles::category_id(const std::string& name, LifeBucket bucket) {
    const std::string shown = name.empty() ? "Uncategorized" : name;
    int& id = category_ids_[shown + '\x1F' + std::to_string(static_cast<int>(bucket))];
    if (id == 0) {
        Stmt add(totals_, "INSERT INTO categories (name, bucket) VALUES (?1, ?2) ON CONFLICT(name, bucket) DO UPDATE SET bucket=?2 RETURNING id;");
        if (!add.bind(shown, static_cast<int>(bucket)).row()) return 0;
        id = add.small(0);
        if (static_cast<size_t>(id) >= categories_.size()) categories_.resize(static_cast<size_t>(id) + 1);
        categories_[static_cast<size_t>(id)] = Category{shown, bucket};
    }
    return id;
}

int ActivityFiles::item_id(const std::string& app, const std::string& domain, bool away) {
    int& id = item_ids_[app + '\x1F' + domain + (away ? "\x1F" : "")];
    if (id == 0) {
        Stmt add(totals_, "INSERT INTO items (app, domain, away) VALUES (?1, ?2, ?3) ON CONFLICT(app, domain, away) DO UPDATE SET away=?3 RETURNING id;");
        if (!add.bind(app, domain, away).row()) return 0;
        id = add.small(0);
        if (static_cast<size_t>(id) >= items_.size()) items_.resize(static_cast<size_t>(id) + 1);
        items_[static_cast<size_t>(id)] = Item{app, domain, away};
    }
    return id;
}

void ActivityFiles::load_cats(Month& m) {
    if (m.cats_loaded) return;
    m.cats.clear();
    m.cats_loaded = true;
    Stmt all(totals_, "SELECT win, cat FROM window_categories WHERE file=?;");
    all.bind(m.file);
    while (all.row()) {
        const auto w = static_cast<size_t>(all.small(0));
        if (w >= m.cats.size()) m.cats.resize(w + 1);
        m.cats[w] = all.small(1);
    }
}

int ActivityFiles::cat_of(Month& m, int win) {
    load_cats(m);
    return static_cast<size_t>(win) < m.cats.size() ? m.cats[static_cast<size_t>(win)] : 0;
}

bool ActivityFiles::set_cat(Month& m, int win, int cat) {
    load_cats(m);
    if (static_cast<size_t>(win) >= m.cats.size()) m.cats.resize(static_cast<size_t>(win) + 1);
    m.cats[static_cast<size_t>(win)] = cat;
    return cat > 0 && Stmt(totals_, "INSERT OR REPLACE INTO window_categories (file, win, cat) VALUES (?,?,?);").bind(m.file, win, cat).run();
}

void ActivityFiles::add_hours(int day, int64_t start, int64_t secs, int item, int cat, int sign) {
    const int64_t end = start + secs;
    for (int64_t t = start; t < end;) {
        if (t < hour_start_ || t >= hour_start_ + 3600) {
            const std::time_t tt = static_cast<std::time_t>(t);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &tt);
#else
            localtime_r(&tt, &tm);
#endif
            hour_start_ = t - tm.tm_min * 60 - tm.tm_sec;
        }
        const int64_t next = std::min(end, hour_start_ + 3600);
        new_hours_[{day, hour_start_, item, cat}] += sign * (next - t);
        t = next;
    }
}

// ---------------------------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------------------------

int ActivityFiles::window_id(Month& m, const ActivityEvent& ev) {
    const int64_t hash = hash_of(ev);
    Stmt find(m.db, "SELECT id FROM windows WHERE hash=? AND app=? AND title=? AND domain=? AND url=? AND away=?;");
    if (find.bind(hash, ev.app_exe, ev.window_title, ev.domain, ev.url, ev.is_afk).row()) return find.small(0);
    Stmt add(m.db, "INSERT INTO windows (hash, app, title, domain, url, away) VALUES (?,?,?,?,?,?);");
    if (!add.bind(hash, ev.app_exe, ev.window_title, ev.domain, ev.url, ev.is_afk).run()) return 0;
    const int id = static_cast<int>(sqlite3_last_insert_rowid(m.db.db));
    // From here on the window's category only changes with the rules (reclassify)
    return set_cat(m, id, category_id(ev.category, ev.bucket)) ? id : 0;
}

bool ActivityFiles::put_event(Month& m, ActivityEvent& ev, int day) {
    const int item = item_id(ev.app_exe, ev.domain, ev.is_afk);
    const int64_t secs = ev.end_epoch_s - ev.start_epoch_s;
    if (ev.id > 0) {
        const int64_t n = ev.id & 0x7FFFFFFF;
        int64_t old_start = 0, old_secs = 0;
        int old_win = 0;
        Window was;
        {
            Stmt get(m.db, "SELECT start, secs, win FROM events WHERE day=? AND id=?;");
            if (get.bind(day, n).row()) {
                old_start = get.num(0);
                old_secs = get.num(1);
                old_win = get.small(2);
            }
        }
        if (old_win > 0 && window(m, old_win, was)) {
            add_hours(day, old_start, old_secs, item_id(was.app, was.domain, was.away), cat_of(m, old_win), -1);
            if (secs <= 0) return Stmt(m.db, "DELETE FROM events WHERE day=? AND id=?;").bind(day, n).run();
            const int win = window_id(m, ev);
            if (win == 0) return false;
            add_hours(day, ev.start_epoch_s, secs, item, cat_of(m, win), 1);
            return Stmt(m.db, "UPDATE events SET start=?, secs=?, win=? WHERE day=? AND id=?;").bind(ev.start_epoch_s, secs, win, day, n).run();
        }
        ev.id = 0; // gone, as after deleting all data: stored anew
    }
    if (secs <= 0) return true;
    const int win = window_id(m, ev);
    if (win == 0) return false;
    Stmt add(m.db, "INSERT INTO events (day, id, start, secs, win) VALUES "
                   "(?1, (SELECT IFNULL(MAX(id), 0) + 1 FROM events WHERE day=?1), ?2, ?3, ?4) RETURNING id;");
    if (!add.bind(day, ev.start_epoch_s, secs, win).row()) return false;
    ev.id = event_id(m.month, day, add.num(0));
    add_hours(day, ev.start_epoch_s, secs, item, cat_of(m, win), 1);
    return true;
}

bool ActivityFiles::upsert_event(ActivityEvent& ev) {
    Day d;
    if (!parse_day(ev.day_bucket, d) || (ev.id <= 0 && ev.end_epoch_s <= ev.start_epoch_s)) return false;
    Month* m = month_for(device_, d.month);
    if (!m) return false;
    const int64_t id = ev.id;
    if (change(*m, [&]() { return put_event(*m, ev, d.day); })) return true;
    ev.id = id;
    return false;
}

int ActivityFiles::insert_events(const std::vector<ActivityEvent>& events) {
    std::map<int, std::vector<std::pair<int, const ActivityEvent*>>> by_month;
    for (const auto& ev : events) {
        Day d;
        if (parse_day(ev.day_bucket, d) && ev.end_epoch_s > ev.start_epoch_s) by_month[d.month].emplace_back(d.day, &ev);
    }
    int added = 0;
    for (const auto& [no, list] : by_month) {
        Month* m = month_for(device_, no);
        if (m && change(*m, [&, &rows = list]() {
                for (const auto& [day, ev] : rows) {
                    ActivityEvent copy = *ev;
                    copy.id = 0;
                    if (!put_event(*m, copy, day)) return false;
                }
                return true;
            })) added += static_cast<int>(list.size());
    }
    return added;
}

bool ActivityFiles::put_span(Month& m, const UsageSpan& s, int day, int64_t id) {
    Stmt why(m.db, "INSERT INTO reasons (rule, kind, text, app) VALUES (?1,?2,?3,?4) "
                   "ON CONFLICT(rule, kind, text, app) DO UPDATE SET app=?4 RETURNING id;");
    if (!why.bind(s.service_id, s.match_kind, s.match_text, s.match_app).row()) return false;
    const int reason = why.small(0);
    if (id > 0) {
        return Stmt(m.db, "UPDATE spans SET start=?, secs=?, exempt=?, reason=? WHERE day=? AND id=?;")
                   .bind(s.start_epoch_s, s.end_epoch_s - s.start_epoch_s, s.contextual_exempt, reason, day, id).run() &&
               sqlite3_changes(m.db.db) > 0;
    }
    Stmt add(m.db, "INSERT INTO spans (day, id, start, secs, exempt, reason) VALUES "
                   "(?1, (SELECT IFNULL(MAX(id), 0) + 1 FROM spans WHERE day=?1), ?2, ?3, ?4, ?5) RETURNING id;");
    if (!add.bind(day, s.start_epoch_s, s.end_epoch_s - s.start_epoch_s, s.contextual_exempt, reason).row()) return false;
    last_span_id_ = add.num(0);
    return true;
}

bool ActivityFiles::add_span(const UsageSpan& s) {
    Day d;
    if (s.end_epoch_s <= s.start_epoch_s || !parse_day(s.day_bucket, d)) return false;
    Month* m = month_for(s.device_id, d.month);
    if (!m) return false;
    const std::string name = file_name(s.device_id.empty() ? device_ : s.device_id, d.month);
    const bool again = !s.span_id.empty() && s.span_id == last_span_ && name == last_span_file_ && d.day == last_span_day_;
    const int64_t id = again ? last_span_id_ : 0;
    const bool ok = change(*m, [&]() {
        return put_span(*m, s, d.day, id) && update_used(d.month, d.day, s.service_id);
    });
    if (ok) {
        last_span_ = s.span_id;
        last_span_file_ = name;
        last_span_day_ = d.day;
    } else {
        last_span_.clear();
    }
    return ok;
}

// Time counts once however many spans or devices cover it (interval union), and not while a block allows it.
bool ActivityFiles::update_used(int month_no, int day, const std::string& rule_id) {
    std::vector<std::string> names;
    for (const auto& [name, file] : files_) {
        if (file.month == month_no) names.push_back(name);
    }
    std::vector<std::pair<int64_t, int64_t>> parts;
    for (const std::string& name : names) {
        // A second connection would not see what the open transaction wrote, and opening one could close it
        const auto it = months_.find(name);
        SqlConnection other;
        if (it == months_.end() && !other.open(path_of(name), kMonthSchema)) continue;
        {
            Stmt get(it != months_.end() ? it->second.db : other, "SELECT start, start+secs FROM spans JOIN reasons ON reasons.id=reason WHERE day=? AND exempt=0 AND rule=?;");
            get.bind(day, rule_id);
            while (get.row()) parts.emplace_back(get.num(0), get.num(1));
        }
        other.close();
    }
    std::sort(parts.begin(), parts.end());
    int64_t total = 0, reached = INT64_MIN;
    for (const auto& [a, b] : parts) {
        if (b <= reached) continue;
        total += b - std::max(a, reached);
        reached = b;
    }
    return Stmt(totals_, "INSERT OR REPLACE INTO used (month, day, rule, secs) VALUES (?,?,?,?);").bind(month_no, day, rule_id, total).run();
}

bool ActivityFiles::import_month(const std::string& token, const std::vector<ActivityEvent>& events,
                                 const std::vector<UsageSpan>& spans, const std::vector<CategoryRule>& rules) {
    Day d;
    if (!parse_day(!events.empty() ? events.front().day_bucket : !spans.empty() ? spans.front().day_bucket : std::string(), d)) return false;
    Month* m = month_for(device_, d.month);
    if (!m) return false;
    const std::string key = "import " + token;
    if (Stmt(m->db, "SELECT 1 FROM about WHERE key=?;").bind(key).row()) return true;

    const auto stored = [&](const char* sql) {
        Stmt get(m->db, sql);
        return get.row() ? get.num(0) : int64_t{-1};
    };
    constexpr const char* kEventSecs = "SELECT IFNULL(SUM(secs), 0) FROM events;";
    constexpr const char* kSpanCount = "SELECT COUNT(*) FROM spans;";
    const int64_t before = stored(kEventSecs), spans_before = stored(kSpanCount);
    int64_t expected = 0;
    return change(*m, [&]() {
        for (const auto& ev : events) {
            Day day;
            ActivityEvent copy = ev;
            copy.id = 0;
            if (!parse_day(ev.day_bucket, day) || day.month != d.month) return false;
            const ClassifiedActivity c = ActivityTracker::classify(ev.app_exe, ev.window_title, ev.domain, ev.url, ev.is_afk, rules);
            copy.category = c.category;
            copy.bucket = c.bucket;
            if (!put_event(*m, copy, day.day)) return false;
            expected += ev.end_epoch_s - ev.start_epoch_s;
        }
        std::unordered_set<std::string> limits;
        for (const auto& s : spans) {
            Day day;
            if (!parse_day(s.day_bucket, day) || day.month != d.month || !put_span(*m, s, day.day, 0)) return false;
            limits.insert(std::to_string(day.day) + "|" + s.service_id);
        }
        for (const std::string& l : limits) {
            const size_t bar = l.find('|');
            if (!update_used(d.month, std::stoi(l.substr(0, bar)), l.substr(bar + 1))) return false;
        }
        // Read back before the old copy may go
        return stored(kEventSecs) == before + expected && stored(kSpanCount) == spans_before + static_cast<int64_t>(spans.size()) &&
               Stmt(m->db, "INSERT INTO about (key, value) VALUES (?, 1);").bind(key).run();
    });
}

int ActivityFiles::reclassify(const std::vector<CategoryRule>& rules) {
    std::vector<std::string> names;
    for (const auto& [name, file] : files_) {
        if (file.device == device_) names.push_back(name);
    }
    int moved = 0;
    for (const std::string& name : names) {
        Month* m = month(name);
        if (!m) continue;
        struct Move { int item, from, to; };
        std::unordered_map<int, Move> moves;
        {
            Stmt wins(m->db, "SELECT id, app, title, domain, url FROM windows WHERE away=0;");
            while (wins.row()) {
                const std::string app = wins.text(1), domain = wins.text(3);
                const ClassifiedActivity c = ActivityTracker::classify(app, wins.text(2), domain, wins.text(4), false, rules);
                const int was = cat_of(*m, wins.small(0));
                const auto& old = categories_[static_cast<size_t>(was)];
                if (was > 0 && old.name == c.category && old.bucket == c.bucket) continue;
                moves[wins.small(0)] = Move{item_id(app, domain, false), was, category_id(c.category, c.bucket)};
            }
        }
        if (moves.empty()) continue;
        int count = 0;
        const bool ok = change(*m, [&]() {
            Stmt evs(m->db, "SELECT day, start, secs, win FROM events;");
            while (evs.row()) {
                const auto it = moves.find(evs.small(3));
                if (it == moves.end()) continue;
                const Move& mv = it->second;
                add_hours(evs.small(0), evs.num(1), evs.num(2), mv.item, mv.from, -1);
                add_hours(evs.small(0), evs.num(1), evs.num(2), mv.item, mv.to, 1);
                ++count;
            }
            for (const auto& [win, mv] : moves) {
                if (!set_cat(*m, win, mv.to)) return false;
            }
            return true;
        });
        if (ok) moved += count;
    }
    return moved;
}

// ---------------------------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------------------------

bool ActivityFiles::window(Month& m, int id, Window& out) {
    Stmt get(m.db, "SELECT app, title, domain, url, away FROM windows WHERE id=?;");
    if (!get.bind(id).row()) return false;
    out = Window{get.text(0), get.text(1), get.text(2), get.text(3), get.small(4) != 0};
    return true;
}

std::vector<std::pair<std::string, std::string>> ActivityFiles::own_months(const std::vector<std::string>& days) const {
    std::vector<std::pair<std::string, std::string>> out;
    std::map<int, std::string> wanted;
    for (const auto& b : days) {
        Day d;
        if (!parse_day(b, d)) continue;
        std::string& list = wanted[d.month];
        list += (list.empty() ? "" : ",") + std::to_string(d.day);
    }
    for (const auto& [name, file] : files_) {
        if (file.device != device_) continue;
        if (days.empty()) out.emplace_back(name, "");
        else if (const auto it = wanted.find(file.month); it != wanted.end()) out.emplace_back(name, it->second);
    }
    return out;
}

std::vector<ActivityEvent> ActivityFiles::events(const std::vector<std::string>& days, const std::string& filter) {
    std::vector<ActivityEvent> out;
    if (!totals_) return out;
    const std::string typed = text::to_lower_ascii(filter);
    const auto has = [&](const std::string& s) { return text::to_lower_ascii(s).find(typed) != std::string::npos; };
    for (const auto& [name, in_month] : own_months(days)) {
        Month* m = month(name);
        if (!m) continue;
        std::unordered_map<int, Window> seen;
        Stmt evs(m->db, "SELECT day, id, start, secs, win FROM events WHERE 1=1" + and_days(in_month) + " ORDER BY start, day, id;");
        while (evs.row()) {
            const int win = evs.small(4);
            auto [it, fresh] = seen.try_emplace(win);
            if (fresh) window(*m, win, it->second);
            const Window& w = it->second;
            const Category& c = categories_[static_cast<size_t>(cat_of(*m, win))];
            if (!typed.empty() && !has(w.app) && !has(w.title) && !has(w.domain) && !has(c.name)) continue;
            out.push_back(ActivityEvent{event_id(m->month, evs.small(0), evs.num(1)), day_name(m->month, evs.small(0)), evs.num(2),
                                        evs.num(2) + evs.num(3), w.app, w.title, w.domain, w.url, c.name, c.bucket, w.away});
        }
    }
    return out;
}

std::vector<ActivityEvent> ActivityFiles::window_totals(const std::vector<std::string>& days) {
    std::vector<ActivityEvent> out;
    if (!totals_) return out;
    for (const auto& [name, in_month] : own_months(days)) {
        Month* m = month(name);
        if (!m) continue;
        Stmt all(m->db, "SELECT win, secs, app, title, domain, url, away FROM (SELECT win, SUM(secs) AS secs FROM events WHERE 1=1" +
                            and_days(in_month) + " GROUP BY win) JOIN windows ON windows.id=win;");
        while (all.row()) {
            const Category& c = categories_[static_cast<size_t>(cat_of(*m, all.small(0)))];
            out.push_back(ActivityEvent{0, {}, 0, all.num(1), all.text(2), all.text(3), all.text(4), all.text(5), c.name, c.bucket, all.small(6) != 0});
        }
    }
    return out;
}

std::vector<ActivityEvent> ActivityFiles::hour_totals(const std::vector<std::string>& days) {
    std::vector<ActivityEvent> out;
    if (!totals_) return out;
    for (const auto& [name, in_month] : own_months(days)) {
        const File& f = files_[name];
        Stmt all(totals_, "SELECT day, hour, cat, away, SUM(secs) FROM hours JOIN items ON items.id=item WHERE file=?" + and_days(in_month) +
                              " GROUP BY day, hour, cat, away;");
        all.bind(f.id);
        while (all.row()) {
            if (all.num(4) <= 0) continue;
            const Category& c = categories_[static_cast<size_t>(all.small(2))];
            out.push_back(ActivityEvent{0, day_name(f.month, all.small(0)), all.num(1), all.num(1) + all.num(4), {}, {}, {}, {},
                                        c.name, c.bucket, all.small(3) != 0});
        }
    }
    return out;
}

ActivitySummary ActivityFiles::summary(const std::vector<std::string>& days, const std::string& filter, size_t max_items) {
    if (!totals_) return {};
    const std::string typed = text::to_lower_ascii(filter);
    const bool exact = !days.empty() && days.size() <= kExactTimelineDays;
    std::map<std::pair<int, int>, int64_t> time; // by item and category
    std::vector<Piece> pieces;
    const auto months = own_months(days);

    for (const auto& [name, in_month] : months) {
        const std::string& file_key = files_.find(name)->first;
        const int file = files_[name].id;
        if (typed.empty()) {
            Stmt sums(totals_, "SELECT item, cat, SUM(secs) FROM hours WHERE file=?" + and_days(in_month) + " GROUP BY item, cat;");
            sums.bind(file);
            while (sums.row()) time[{sums.small(0), sums.small(1)}] += sums.num(2);
        }
        if (typed.empty() && !exact) {
            // The category with the most time in each hour, and its top item
            Stmt hours(totals_, "SELECT hour, cat, item, SUM(secs) FROM hours WHERE file=?" + and_days(in_month) +
                                    " GROUP BY hour, cat, item ORDER BY hour, cat, 4 DESC;");
            hours.bind(file);
            Piece best, cur;
            int64_t best_secs = 0, cur_secs = 0, total = 0;
            const auto end_cat = [&]() {
                if (cur_secs > best_secs) { best = cur; best_secs = cur_secs; }
                cur_secs = 0;
            };
            const auto end_hour = [&]() {
                end_cat();
                if (best_secs > 0) {
                    best.end = best.start + std::min<int64_t>(3600, total);
                    pieces.push_back(best);
                }
                best_secs = total = 0;
            };
            while (hours.row()) {
                if (hours.num(0) != cur.start) end_hour();
                else if (hours.small(1) != cur.cat) end_cat();
                if (cur_secs == 0) {
                    cur = Piece{hours.num(0), 0, hours.small(1), hours.small(2), nullptr, items_[static_cast<size_t>(hours.small(2))].away};
                }
                cur_secs += hours.num(3);
                total += hours.num(3);
            }
            end_hour();
            continue;
        }

        Month* m = month(name);
        if (!m) continue;
        load_cats(*m);
        std::unordered_map<int, int> item_of; // the windows the filter finds, and their items
        if (!typed.empty()) {
            std::vector<bool> cat_found(categories_.size());
            for (size_t i = 0; i < categories_.size(); ++i) cat_found[i] = text::to_lower_ascii(categories_[i].name).find(typed) != std::string::npos;
            Stmt wins(m->db, "SELECT id, app, domain, away, instr(lower(app), ?1) OR instr(lower(title), ?1) OR instr(lower(domain), ?1) FROM windows;");
            wins.bind(typed);
            while (wins.row()) {
                if (wins.small(4) == 0 && !cat_found[static_cast<size_t>(cat_of(*m, wins.small(0)))]) continue;
                item_of[wins.small(0)] = item_id(wins.text(1), wins.text(2), wins.small(3) != 0);
            }
            if (item_of.empty()) continue;
        }
        std::unordered_set<int> away;
        {
            Stmt gone(m->db, "SELECT id FROM windows WHERE away=1;");
            while (gone.row()) away.insert(gone.small(0));
        }
        Stmt evs(m->db, "SELECT start, secs, win FROM events WHERE 1=1" + and_days(in_month) + ";");
        while (evs.row()) {
            const int win = evs.small(2);
            const int cat = cat_of(*m, win);
            if (!typed.empty()) {
                const auto it = item_of.find(win);
                if (it == item_of.end()) continue;
                time[{it->second, cat}] += evs.num(1);
            }
            pieces.push_back(Piece{evs.num(0), evs.num(0) + evs.num(1), cat, win, &file_key, away.count(win) > 0});
        }
    }

    // The category with the most time names an app or site that is in several. SqliteStore names browsers by their rule.
    std::vector<ActivityEvent> totals;
    for (const auto& [key, secs] : time) {
        if (secs <= 0) continue;
        const Item& it = items_[static_cast<size_t>(key.first)];
        const Category& c = categories_[static_cast<size_t>(key.second)];
        totals.push_back(ActivityEvent{0, {}, 0, secs, it.app, {}, it.domain, {}, c.name, c.bucket, it.away});
    }
    std::stable_sort(totals.begin(), totals.end(), [](const ActivityEvent& a, const ActivityEvent& b) { return a.end_epoch_s > b.end_epoch_s; });
    ActivitySummary out = ActivityTracker::summarize(totals, nullptr, max_items);
    out.timeline = timeline_of(std::move(pieces));
    return out;
}

std::vector<ActivityEvent> ActivityFiles::timeline_of(std::vector<Piece> pieces) {
    std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.start < b.start; });
    if (pieces.size() > kTimelineMax) {
        // Too many to draw: neighbours in one category become one piece, then every few of those
        size_t n = 0;
        for (const Piece& p : pieces) {
            if (n > 0 && pieces[n - 1].cat == p.cat && pieces[n - 1].away == p.away && p.start - pieces[n - 1].end <= 300) {
                pieces[n - 1].end = std::max(pieces[n - 1].end, p.end);
            } else {
                pieces[n++] = p;
            }
        }
        const size_t step = (n + kTimelineMax - 1) / kTimelineMax;
        size_t kept = 0;
        for (size_t i = 0; i < n; i += step) {
            Piece p = pieces[i];
            p.end = std::max(p.end, pieces[std::min(n - 1, i + step - 1)].end);
            pieces[kept++] = p;
        }
        pieces.resize(kept);
    }
    std::vector<ActivityEvent> out;
    out.reserve(pieces.size());
    for (const Piece& p : pieces) {
        const Category& c = categories_[static_cast<size_t>(p.cat)];
        ActivityEvent ev{0, {}, p.start, p.end, {}, {}, {}, {}, c.name, c.bucket, p.away};
        Window w;
        if (!p.file) {
            const Item& it = items_[static_cast<size_t>(p.ref)];
            ev.app_exe = it.app;
            ev.domain = it.domain;
        } else if (Month* m = month(*p.file); m && window(*m, p.ref, w)) {
            ev.app_exe = w.app;
            ev.window_title = w.title;
            ev.domain = w.domain;
            ev.url = w.url;
        }
        out.push_back(std::move(ev));
    }
    return out;
}

std::vector<UsageSpan> ActivityFiles::spans(const std::vector<std::string>& days) {
    std::vector<UsageSpan> out;
    if (!totals_) return out;
    std::map<int, std::string> wanted;
    for (const auto& b : days) {
        Day d;
        if (parse_day(b, d)) wanted[d.month] += (wanted[d.month].empty() ? "" : ",") + std::to_string(d.day);
    }
    std::vector<std::string> names;
    for (const auto& [name, file] : files_) {
        if (days.empty() || wanted.count(file.month) > 0) names.push_back(name);
    }
    for (const std::string& name : names) {
        const File& f = files_[name];
        Month* m = month(name);
        if (!m) continue;
        Stmt all(m->db, "SELECT day, spans.id, start, secs, exempt, rule, kind, text, app FROM spans JOIN reasons ON reasons.id=reason WHERE 1=1" +
                            and_days(days.empty() ? std::string() : wanted[f.month]) + ";");
        while (all.row()) {
            const std::string day = day_name(f.month, all.small(0));
            out.push_back(UsageSpan{f.device + "-" + day + "-" + std::to_string(all.num(1)), all.text(5), f.device, day, all.num(2),
                                    all.num(2) + all.num(3), all.small(4) != 0, all.text(6), all.text(7), all.text(8)});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const UsageSpan& a, const UsageSpan& b) { return a.start_epoch_s < b.start_epoch_s; });
    return out;
}

std::vector<UsageSpan> ActivityFiles::limit_totals(const std::vector<std::string>& days) {
    std::vector<UsageSpan> out;
    if (!totals_) return out;
    const std::unordered_set<std::string> wanted(days.begin(), days.end());
    Stmt all(totals_, "SELECT month, day, rule, secs FROM used WHERE secs>0;");
    while (all.row()) {
        std::string day = day_name(all.small(0), all.small(1));
        if (!wanted.empty() && wanted.count(day) == 0) continue;
        UsageSpan s;
        s.service_id = all.text(2);
        s.day_bucket = std::move(day);
        s.end_epoch_s = all.num(3);
        out.push_back(std::move(s));
    }
    return out;
}

int64_t ActivityFiles::used_seconds(const std::string& rule_id, const std::string& day) {
    Day d;
    if (!totals_ || !parse_day(day, d)) return 0;
    Stmt get(totals_, "SELECT secs FROM used WHERE month=? AND day=? AND rule=?;");
    return get.bind(d.month, d.day, rule_id).row() ? get.num(0) : 0;
}

std::vector<std::string> ActivityFiles::seen_apps() {
    std::vector<std::string> out;
    if (!totals_) return out;
    Stmt all(totals_, "SELECT DISTINCT app FROM items WHERE away=0 AND app LIKE '%.%' ORDER BY app;");
    while (all.row()) {
        const auto [program, terminal] = rule_match::split_app(all.text(0));
        for (const std::string& app : {program, terminal}) {
            if (!app.empty() && std::find(out.begin(), out.end(), app) == out.end()) out.push_back(app);
        }
    }
    return out;
}

} // namespace lucent
