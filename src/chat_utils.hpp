#ifndef LOGOS_CHAT_UI_CHAT_UTILS_HPP
#define LOGOS_CHAT_UI_CHAT_UTILS_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chat_ui_backend {

// Trims leading/trailing ASCII whitespace and collapses internal runs (including
// newlines and tabs) into single spaces, matching Qt's QString::simplified().
std::string simplify_whitespace(std::string_view input);

// The same, written into `out` (emptied first), so a caller that must wipe the result holds the
// one copy there is [G1035; Fable A4].
void simplify_whitespace_into(std::string_view input, std::string& out);

// Returns up to `max_chars` UTF-8 code points from `input`.
std::string utf8_left(std::string_view input, std::size_t max_chars);

// Clamps a UTF-8 string to at most `max_bytes` bytes without splitting a multi-byte character.
std::string clamp_utf8_bytes(std::string input, std::size_t max_bytes);

namespace identity {

// Matches ChatTheme.avatarRamps length in QML.
inline constexpr std::uint32_t kAvatarRampCount = 5u;

// First 8 characters of an account address; empty for empty input.
std::string short_label(std::string_view address);

// First 2 characters of an identity, lowercased (ASCII).
std::string initials(std::string_view identity_str);

// Deterministic FNV-1a 32-bit colour ramp index in [0, kAvatarRampCount).
std::uint32_t avatar_ramp(std::string_view identity_str);

}  // namespace identity

namespace time_format {

// Current wall-clock time in milliseconds since UNIX epoch.
std::int64_t now_ms();

// "HH:mm" in local time (empty if epoch_ms <= 0).
std::string short_time(std::int64_t epoch_ms);

// "HH:mm:ss" in local time (empty if epoch_ms <= 0).
std::string clock_time_hms(std::int64_t epoch_ms);

// True if two timestamps fall on the same local calendar date.
bool same_local_day(std::int64_t a_ms, std::int64_t b_ms);

// "Today", "Yesterday", or short date ("MMM d, yyyy") relative to `now_epoch_ms`.
std::string day_label(std::int64_t epoch_ms, std::int64_t now_epoch_ms);

// "HH:mm" today, "Yesterday", or short date ("MMM d, yyyy") relative to `now_epoch_ms`.
std::string last_activity_label(std::int64_t epoch_ms, std::int64_t now_epoch_ms);

}  // namespace time_format

// Display name table by account address.
class NameBook {
public:
    std::string name(const std::string& address) const;

    // Records simplified `display_name` for `address`. Returns true iff changed.
    bool record(const std::string& address, std::string_view display_name);

    void clear();

private:
    std::unordered_map<std::string, std::string> names_;
};

// Bounded run-scoped error log with consecutive repeat collapsing, published newest-first.
class ErrorLog {
public:
    static constexpr std::size_t kMaxEntries = 200u;

    struct Entry {
        std::string when;
        std::string message;
        std::uint32_t count = 1u;
    };

    void add(std::string_view message, std::int64_t when_ms);
    std::vector<Entry> published() const;
    void clear();

private:
    std::vector<Entry> entries_;
};

// One run of one log writer, grouping rotated files `<stem>_<stamp>.NNN.log` + `<stem>_<stamp>.log`.
struct SessionLogRun {
    std::string stamp;
    std::vector<std::string> paths;
    std::uint64_t bytes = 0u;
};

std::vector<SessionLogRun> list_session_log_runs(const std::string& announced_path);
std::string human_size(std::uint64_t bytes);
std::string run_label(std::string_view stamp);
std::string parent_directory(const std::string& path);

// Builds the JSON view object expected by DevToolsPanel.qml from chat_module's raw debug JSON:
// { "epoch": int, "epochFingerprint": string, "members": [...], "counts": [...],
//   "json": pretty_string, "readAt": "HH:mm:ss" }
std::string build_debug_data_json(std::string_view raw_json,
                                  std::string_view my_address,
                                  std::string_view read_at_hms);

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_CHAT_UTILS_HPP
