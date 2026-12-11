#include "chat_utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <sstream>
#include <utility>
#include <variant>

namespace chat_ui_backend {

namespace {

bool is_ascii_space(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool to_local_tm(std::int64_t epoch_ms, std::tm& out) noexcept {
    if (epoch_ms <= 0) return false;
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
#if defined(_WIN32)
    return localtime_s(&out, &secs) == 0;
#else
    return localtime_r(&secs, &out) != nullptr;
#endif
}

// Local calendar day number (days since civil epoch) via Howard Hinnant's algorithm.
std::int64_t local_day_serial(const std::tm& t) noexcept {
    std::int64_t y = static_cast<std::int64_t>(t.tm_year) + 1900;
    const unsigned m = static_cast<unsigned>(t.tm_mon) + 1u;
    const unsigned d = static_cast<unsigned>(t.tm_mday);
    y -= (m <= 2u) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2u ? -3u : 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

std::string format_short_date(const std::tm& t) {
    static constexpr const char* kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    const int mon = (t.tm_mon >= 0 && t.tm_mon < 12) ? t.tm_mon : 0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s %d, %d", kMonths[mon], t.tm_mday, t.tm_year + 1900);
    return std::string(buf);
}

bool is_digit_str(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    for (unsigned char c : sv) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

// Parses `<stem>_<YYYYMMDD_HHMMSS>[.<NNN>].log`.
struct ParsedLogName {
    std::string stem;
    std::string stamp;
    int rotation = -1;  // -1 for active file without .NNN
};

bool parse_log_filename(std::string_view fname, ParsedLogName& out) {
    if (fname.size() < 20u || !fname.ends_with(".log")) return false;
    std::string_view core = fname.substr(0, fname.size() - 4u);

    int rotation = -1;
    if (core.size() > 4u && core[core.size() - 4u] == '.' && is_digit_str(core.substr(core.size() - 3u))) {
        const std::string_view rot_sv = core.substr(core.size() - 3u);
        rotation = (rot_sv[0] - '0') * 100 + (rot_sv[1] - '0') * 10 + (rot_sv[2] - '0');
        core = core.substr(0, core.size() - 4u);
    }

    // Need `_YYYYMMDD_HHMMSS` (16 chars) and at least 1 char stem.
    if (core.size() < 17u) return false;
    const std::size_t stamp_start = core.size() - 15u;
    if (core[stamp_start - 1u] != '_') return false;
    const std::string_view stamp = core.substr(stamp_start);
    if (stamp[8] != '_') return false;
    if (!is_digit_str(stamp.substr(0, 8)) || !is_digit_str(stamp.substr(9, 6))) return false;

    out.stem = std::string(core.substr(0, stamp_start - 1u));
    out.stamp = std::string(stamp);
    out.rotation = rotation;
    return !out.stem.empty();
}

// ── Minimal self-contained JSON DOM for debug data parsing & formatting ──────

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject>;
    Storage data{nullptr};

    const JsonValue* find(std::string_view key) const {
        const auto* obj = std::get_if<JsonObject>(&data);
        if (!obj) return nullptr;
        for (const auto& [k, v] : *obj) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    std::string as_string(std::string_view fallback = "") const {
        if (const auto* s = std::get_if<std::string>(&data)) return *s;
        return std::string(fallback);
    }

    std::int64_t as_int64(std::int64_t fallback = -1) const {
        if (const auto* i = std::get_if<std::int64_t>(&data)) return *i;
        if (const auto* d = std::get_if<double>(&data)) return static_cast<std::int64_t>(*d);
        return fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == src_.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws() {
        while (pos_ < src_.size() && is_ascii_space(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth || pos_ >= src_.size()) return false;
        skip_ws();
        if (pos_ >= src_.size()) return false;
        const char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parse_number(out);
        }
        return false;
    }

    bool parse_object(JsonValue& out, int depth) {
        ++pos_;  // '{'
        JsonObject obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (pos_ < src_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            obj.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) {
        ++pos_;  // '['
        JsonArray arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            arr.push_back(std::move(val));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    static bool parse_hex4(std::string_view sv, std::uint32_t& out) {
        if (sv.size() < 4) return false;
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = sv[static_cast<std::size_t>(i)];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        out = v;
        return true;
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                const char e = src_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) return false;
                        std::uint32_t cp = 0;
                        if (!parse_hex4(src_.substr(pos_, 4), cp)) return false;
                        pos_ += 4;
                        if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 6 <= src_.size() &&
                            src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                            std::uint32_t low = 0;
                            if (parse_hex4(src_.substr(pos_ + 2, 4), low) && low >= 0xDC00u && low <= 0xDFFFu) {
                                pos_ += 6;
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            }
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        bool has_digits = false;
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            has_digits = true;
            ++pos_;
        }
        if (!has_digits) return false;
        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        }
        const std::string token(src_.substr(start, pos_ - start));
        try {
            if (is_float) {
                out.data = std::stod(token);
            } else {
                out.data = static_cast<std::int64_t>(std::stoll(token));
            }
        } catch (...) {
            return false;
        }
        return true;
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

void json_escape_into(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void write_json_value(std::string& out, const JsonValue& v, int indent_step, int level) {
    if (std::holds_alternative<std::nullptr_t>(v.data)) {
        out += "null";
    } else if (const auto* b = std::get_if<bool>(&v.data)) {
        out += (*b ? "true" : "false");
    } else if (const auto* i = std::get_if<std::int64_t>(&v.data)) {
        out += std::to_string(*i);
    } else if (const auto* d = std::get_if<double>(&v.data)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", *d);
        out += buf;
    } else if (const auto* s = std::get_if<std::string>(&v.data)) {
        json_escape_into(out, *s);
    } else if (const auto* arr = std::get_if<JsonArray>(&v.data)) {
        if (arr->empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        for (std::size_t idx = 0; idx < arr->size(); ++idx) {
            if (idx > 0) out.push_back(',');
            if (indent_step > 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((level + 1) * indent_step), ' ');
            }
            write_json_value(out, (*arr)[idx], indent_step, level + 1);
        }
        if (indent_step > 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(level * indent_step), ' ');
        }
        out.push_back(']');
    } else if (const auto* obj = std::get_if<JsonObject>(&v.data)) {
        if (obj->empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        for (std::size_t idx = 0; idx < obj->size(); ++idx) {
            if (idx > 0) out.push_back(',');
            if (indent_step > 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>((level + 1) * indent_step), ' ');
            }
            json_escape_into(out, (*obj)[idx].first);
            out += (indent_step > 0 ? ": " : ":");
            write_json_value(out, (*obj)[idx].second, indent_step, level + 1);
        }
        if (indent_step > 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(level * indent_step), ' ');
        }
        out.push_back('}');
    }
}

}  // namespace

std::string simplify_whitespace(std::string_view input) {
    std::string out;
    simplify_whitespace_into(input, out);
    return out;
}

void simplify_whitespace_into(std::string_view input, std::string& out) {
    out.clear();
    out.reserve(input.size());  // never outgrown, so no buffer holding part of it is let go
    bool in_space = false;
    bool started = false;
    for (unsigned char c : input) {
        if (is_ascii_space(c)) {
            if (started) in_space = true;
        } else {
            if (in_space) {
                out.push_back(' ');
                in_space = false;
            }
            out.push_back(static_cast<char>(c));
            started = true;
        }
    }
}

std::string utf8_left(std::string_view input, std::size_t max_chars) {
    if (max_chars == 0 || input.empty()) return {};
    std::size_t i = 0;
    std::size_t chars = 0;
    while (i < input.size() && chars < max_chars) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        std::size_t step = 1u;
        if ((c & 0x80u) == 0u) step = 1u;
        else if ((c & 0xE0u) == 0xC0u) step = 2u;
        else if ((c & 0xF0u) == 0xE0u) step = 3u;
        else if ((c & 0xF8u) == 0xF0u) step = 4u;
        if (i + step > input.size()) break;
        i += step;
        ++chars;
    }
    return std::string(input.substr(0, i));
}

std::string clamp_utf8_bytes(std::string input, std::size_t max_bytes) {
    if (input.size() <= max_bytes) return input;
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(input[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    input.resize(cut);
    return input;
}

namespace identity {

namespace {
inline constexpr std::size_t kShortLabelChars = 8u;
inline constexpr std::size_t kInitialsChars = 2u;
}  // namespace

std::string short_label(std::string_view address) {
    return utf8_left(address, kShortLabelChars);
}

std::string initials(std::string_view identity_str) {
    std::string out = utf8_left(identity_str, kInitialsChars);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::uint32_t avatar_ramp(std::string_view identity_str) {
    // FNV-1a 32-bit over UTF-8 bytes — matches upstream Identity.cpp bit-for-bit.
    std::uint32_t hash = 2166136261u;
    for (unsigned char byte : identity_str) {
        hash = (hash ^ static_cast<std::uint32_t>(byte)) * 16777619u;
    }
    return hash % kAvatarRampCount;
}

}  // namespace identity

namespace time_format {

std::int64_t now_ms() {
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

std::string short_time(std::int64_t epoch_ms) {
    std::tm t{};
    if (!to_local_tm(epoch_ms, t)) return {};
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
    return std::string(buf);
}

std::string clock_time_hms(std::int64_t epoch_ms) {
    std::tm t{};
    if (!to_local_tm(epoch_ms, t)) return {};
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
    return std::string(buf);
}

bool same_local_day(std::int64_t a_ms, std::int64_t b_ms) {
    std::tm ta{};
    std::tm tb{};
    if (!to_local_tm(a_ms, ta) || !to_local_tm(b_ms, tb)) return false;
    return ta.tm_year == tb.tm_year && ta.tm_mon == tb.tm_mon && ta.tm_mday == tb.tm_mday;
}

std::string day_label(std::int64_t epoch_ms, std::int64_t now_epoch_ms) {
    std::tm t{};
    std::tm now_t{};
    if (!to_local_tm(epoch_ms, t)) return {};
    if (to_local_tm(now_epoch_ms, now_t)) {
        const std::int64_t diff = local_day_serial(now_t) - local_day_serial(t);
        if (diff == 0) return "Today";
        if (diff == 1) return "Yesterday";
    }
    return format_short_date(t);
}

std::string last_activity_label(std::int64_t epoch_ms, std::int64_t now_epoch_ms) {
    std::tm t{};
    std::tm now_t{};
    if (!to_local_tm(epoch_ms, t)) return {};
    if (to_local_tm(now_epoch_ms, now_t)) {
        const std::int64_t diff = local_day_serial(now_t) - local_day_serial(t);
        if (diff == 0) return short_time(epoch_ms);
        if (diff == 1) return "Yesterday";
    }
    return format_short_date(t);
}

}  // namespace time_format

// ── NameBook ─────────────────────────────────────────────────────────────────

std::string NameBook::name(const std::string& address) const {
    auto it = names_.find(address);
    return (it == names_.end()) ? std::string{} : it->second;
}

bool NameBook::record(const std::string& address, std::string_view display_name) {
    if (address.empty()) return false;
    std::string line = simplify_whitespace(display_name);
    auto it = names_.find(address);
    if (it != names_.end() && it->second == line) return false;
    if (it == names_.end() && line.empty()) return false;
    names_[address] = std::move(line);
    return true;
}

void NameBook::clear() { names_.clear(); }

// ── ErrorLog ─────────────────────────────────────────────────────────────────

void ErrorLog::add(std::string_view message, std::int64_t when_ms) {
    std::string msg = simplify_whitespace(message);
    if (!entries_.empty() && entries_.back().message == msg) {
        ++entries_.back().count;
        return;
    }
    entries_.push_back(Entry{time_format::clock_time_hms(when_ms), std::move(msg), 1u});
    if (entries_.size() > kMaxEntries) {
        entries_.erase(entries_.begin());
    }
}

std::vector<ErrorLog::Entry> ErrorLog::published() const {
    std::vector<Entry> out;
    out.reserve(entries_.size());
    for (auto it = entries_.crbegin(); it != entries_.crend(); ++it) {
        out.push_back(*it);
    }
    return out;
}

void ErrorLog::clear() { entries_.clear(); }

// ── SessionLogFiles ──────────────────────────────────────────────────────────

std::vector<SessionLogRun> list_session_log_runs(const std::string& announced_path) {
    if (announced_path.empty()) return {};

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path p(announced_path);
    const fs::path abs_path = fs::weakly_canonical(p, ec);
    const fs::path target_path = ec ? p : abs_path;
    const fs::path dir = target_path.parent_path();
    const std::string fname = target_path.filename().string();

    ParsedLogName announced_parsed;
    if (!parse_log_filename(fname, announced_parsed)) {
        SessionLogRun lone;
        lone.paths.push_back(target_path.string());
        std::error_code sz_ec;
        const auto sz = fs::file_size(target_path, sz_ec);
        lone.bytes = sz_ec ? 0u : static_cast<std::uint64_t>(sz);
        return {std::move(lone)};
    }

    struct RawFile {
        std::string path;
        int rotation = -1;
    };
    struct RawRun {
        std::string stamp;
        std::vector<RawFile> files;
        std::uint64_t bytes = 0u;
    };

    std::map<std::string, RawRun, std::greater<std::string>> by_stamp;
    std::error_code dir_ec;
    fs::directory_iterator it(dir, dir_ec);
    if (!dir_ec) {
        for (const auto& entry : it) {
            std::error_code f_ec;
            if (!entry.is_regular_file(f_ec) || f_ec) continue;
            ParsedLogName parsed;
            if (!parse_log_filename(entry.path().filename().string(), parsed)) continue;
            if (parsed.stem != announced_parsed.stem) continue;
            auto& run = by_stamp[parsed.stamp];
            run.stamp = parsed.stamp;
            run.files.push_back({entry.path().string(), parsed.rotation});
            const auto sz = entry.file_size(f_ec);
            if (!f_ec) run.bytes += static_cast<std::uint64_t>(sz);
        }
    }

    // In sandboxed environments where directory listing is denied, still surface the announced file.
    if (by_stamp.empty()) {
        SessionLogRun fallback;
        fallback.stamp = announced_parsed.stamp;
        fallback.paths.push_back(target_path.string());
        std::error_code sz_ec;
        const auto sz = fs::file_size(target_path, sz_ec);
        fallback.bytes = sz_ec ? 0u : static_cast<std::uint64_t>(sz);
        return {std::move(fallback)};
    }

    std::vector<SessionLogRun> out;
    out.reserve(by_stamp.size());
    for (auto& [stamp, raw] : by_stamp) {
        std::sort(raw.files.begin(), raw.files.end(), [](const RawFile& a, const RawFile& b) {
            if (a.rotation == -1) return false;
            if (b.rotation == -1) return true;
            return a.rotation < b.rotation;
        });
        SessionLogRun run;
        run.stamp = std::move(raw.stamp);
        run.bytes = raw.bytes;
        run.paths.reserve(raw.files.size());
        for (auto& f : raw.files) run.paths.push_back(std::move(f.path));
        out.push_back(std::move(run));
    }
    return out;
}

std::string human_size(std::uint64_t bytes) {
    static constexpr const char* kUnits[4] = {"bytes", "KB", "MB", "GB"};
    double size = static_cast<double>(bytes);
    int unit = 0;
    while (size >= 1024.0 && unit < 3) {
        size /= 1024.0;
        ++unit;
    }
    char buf[64];
    if (unit == 0) {
        std::snprintf(buf, sizeof(buf), "%llu bytes", static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f %s", size, kUnits[unit]);
    }
    return std::string(buf);
}

std::string run_label(std::string_view stamp) {
    if (stamp.size() == 15u && stamp[8] == '_' &&
        is_digit_str(stamp.substr(0, 8)) && is_digit_str(stamp.substr(9, 6))) {
        std::string out;
        out.reserve(19u);
        out.append(stamp.substr(0, 4));
        out.push_back('-');
        out.append(stamp.substr(4, 2));
        out.push_back('-');
        out.append(stamp.substr(6, 2));
        out.push_back(' ');
        out.append(stamp.substr(9, 2));
        out.push_back(':');
        out.append(stamp.substr(11, 2));
        out.push_back(':');
        out.append(stamp.substr(13, 2));
        return out;
    }
    return std::string(stamp);
}

std::string parent_directory(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    const std::filesystem::path p(path);
    const std::filesystem::path abs = std::filesystem::weakly_canonical(p, ec);
    return (ec ? p : abs).parent_path().string();
}

// ── Debug data view JSON builder ─────────────────────────────────────────────

std::string build_debug_data_json(std::string_view raw_json,
                                  std::string_view my_address,
                                  std::string_view read_at_hms) {
    JsonValue parsed;
    JsonParser parser(raw_json);
    const bool valid_obj = parser.parse(parsed) && std::holds_alternative<JsonObject>(parsed.data);

    std::int64_t group_epoch = -1;
    std::string group_fp;
    JsonArray members_out;
    std::map<std::string, std::int64_t> sync_counts;

    if (valid_obj) {
        if (const auto* ep = parsed.find("epoch")) group_epoch = ep->as_int64(-1);
        if (const auto* fp = parsed.find("epoch_fingerprint")) group_fp = fp->as_string();

        if (const auto* mem_val = parsed.find("members")) {
            if (const auto* mem_arr = std::get_if<JsonArray>(&mem_val->data)) {
                for (const auto& entry : *mem_arr) {
                    const std::string account = entry.find("account") ? entry.find("account")->as_string() : "";
                    const std::string signer = entry.find("signer") ? entry.find("signer")->as_string() : "";
                    const std::string sync = entry.find("sync") ? entry.find("sync")->as_string() : "";
                    const std::int64_t ep = entry.find("epoch") ? entry.find("epoch")->as_int64(-1) : -1;
                    const std::string fp = entry.find("epoch_fingerprint")
                                               ? entry.find("epoch_fingerprint")->as_string()
                                               : "";
                    const bool is_self = !account.empty() && account == my_address;
                    ++sync_counts[sync];

                    JsonObject row;
                    row.emplace_back("label",
                                     JsonValue{account.empty() ? std::string("unknown_account")
                                                               : identity::short_label(account)});
                    row.emplace_back("signer", JsonValue{signer});
                    row.emplace_back("sync", JsonValue{sync});
                    row.emplace_back("epoch", JsonValue{ep});
                    row.emplace_back("epochFingerprint", JsonValue{fp});
                    row.emplace_back("isSelf", JsonValue{is_self});

                    if (is_self) {
                        members_out.insert(members_out.begin(), JsonValue{std::move(row)});
                    } else {
                        members_out.push_back(JsonValue{std::move(row)});
                    }
                }
            }
        }
    }

    static constexpr const char* kSyncOrder[] = {
        "synced", "behind", "ahead", "forked", "unconfirmed",
    };
    JsonArray counts_out;
    auto push_count = [&counts_out](const std::string& sync, std::int64_t n) {
        JsonObject c;
        c.emplace_back("sync", JsonValue{sync});
        c.emplace_back("count", JsonValue{n});
        counts_out.push_back(JsonValue{std::move(c)});
    };
    for (const char* name : kSyncOrder) {
        auto it = sync_counts.find(name);
        if (it != sync_counts.end()) {
            push_count(it->first, it->second);
            sync_counts.erase(it);
        }
    }
    for (const auto& [sync, n] : sync_counts) {
        push_count(sync, n);
    }

    std::string pretty_raw;
    if (valid_obj) {
        write_json_value(pretty_raw, parsed, 4, 0);
    } else {
        pretty_raw = std::string(raw_json);
    }

    JsonObject root;
    root.emplace_back("epoch", JsonValue{group_epoch});
    root.emplace_back("epochFingerprint", JsonValue{std::move(group_fp)});
    root.emplace_back("members", JsonValue{std::move(members_out)});
    root.emplace_back("counts", JsonValue{std::move(counts_out)});
    root.emplace_back("json", JsonValue{std::move(pretty_raw)});
    root.emplace_back("readAt", JsonValue{std::string(read_at_hms)});

    std::string out;
    write_json_value(out, JsonValue{std::move(root)}, 0, 0);
    return out;
}

}  // namespace chat_ui_backend
