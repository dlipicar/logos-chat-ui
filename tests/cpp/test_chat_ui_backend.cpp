// Comprehensive C++20 unit + C ABI contract test suite for `chat_ui_backend`
// (`logos-chat-ui` on `logos-core-nim` / `logos-sdk-cpp` / `CborListSource`).
//
// [G1035] The engine's tests run against a fake chat_module (`MockChatClient`). They check that no
// published payload carries a text a person wrote, and that the texts reach the view only through
// the marked `*_to_show` methods.

#include "chat_client_iface.hpp"
#include "chat_module_client.hpp"
#include "chat_ui_backend.hpp"
#include "chat_ui_engine.hpp"
#include "chat_utils.hpp"

#include <logos/sdk/abi.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace {

std::atomic<int> g_checks{0};  // the engine's worker checks too

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
            std::abort();                                                                \
        }                                                                                \
        ++g_checks;                                                                      \
    } while (0)

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class Resp>
bool is_ok_resp(const Resp& r) {
    return std::visit(
        [](const auto& arm) { return !HasFailureField<std::decay_t<decltype(arm)>>; },
        r.arm);
}

template <class Resp, class Fn>
void with_ok(const Resp& r, Fn&& fn) {
    std::visit(
        [&](const auto& arm) {
            if constexpr (!HasFailureField<std::decay_t<decltype(arm)>>) {
                fn(arm);
            } else {
                std::cerr << "Expected OK arm, got failure: " << arm.failure.code << "\n";
                std::abort();
            }
        },
        r.arm);
}

template <class Resp>
::chat_ui::Failure get_failure(const Resp& r) {
    ::chat_ui::Failure out;
    std::visit(
        [&](const auto& arm) {
            if constexpr (HasFailureField<std::decay_t<decltype(arm)>>) {
                out = arm.failure;
            } else {
                std::cerr << "Expected failure arm, got OK\n";
                std::abort();
            }
        },
        r.arm);
    return out;
}

// A word no event, view state, row, snapshot or error entry may carry [G1035; Fable C3, C6].
constexpr const char* kPlanted = "PLANTEDqz7";

chat_ui_backend::ChatMessageInfo make_msg(std::uint64_t seq, bool from_self, std::string content, std::uint64_t ts,
                                          std::optional<std::string> sender, bool delivered = false) {
    chat_ui_backend::ChatMessageInfo m;
    m.seq = seq;
    m.from_self = from_self;
    m.content = chat_ui_backend::sensitive_text(std::move(content));
    m.timestamp_ms = ts;
    m.sender = std::move(sender);
    m.delivered = delivered;
    return m;
}

// A fake chat_module behind `chat_client_iface.hpp`, paging as chat_module's contract says.
class MockChatClient final : public chat_ui_backend::IChatClient {
public:
    using Unit = chat_ui_backend::Unit;
    template <class T>
    using R = chat_ui_backend::ClientResult<T>;

    mutable std::mutex mu;
    chat_ui_backend::ChatEventSink sink;

    bool send_should_fail = false;
    bool set_name_should_fail = false;
    int status_failures_left = 0;   // status() answers a route failure this many times
    int address_failures_left = 0;  // get_address() answers account-error this many times
    int status_calls = 0;
    int keeps = 0;
    std::optional<std::string> keep_refusal;  // keep_route() answers this code
    int list_convo_calls = 0;
    int get_message_calls = 0;
    std::size_t page_size = 0;      // 0: the limit asked for
    std::uint64_t next_seq = 1000u;
    std::string send_failure_detail = "peer unreachable";
    std::string my_address = "0xABCDEF1234567890abcdef";
    std::string log_path;
    chat_ui_backend::ChatStatusInfo current_status{0u, "online", ""};
    std::unordered_map<std::string, std::string> display_names;
    std::vector<chat_ui_backend::ChatConversationInfo> conversations;
    // Oldest first, as chat.db keeps them.
    std::unordered_map<std::string, std::vector<chat_ui_backend::ChatMessageInfo>> messages_by_convo;
    std::unordered_map<std::string, std::vector<chat_ui_backend::ChatGroupMemberInfo>> members_by_convo;
    std::unordered_map<std::string, std::string> debug_json_by_convo;

    void set_event_sink(chat_ui_backend::ChatEventSink s) override {
        std::lock_guard<std::mutex> lock(mu);
        sink = std::move(s);
    }

    R<Unit> keep_route() override {
        std::lock_guard<std::mutex> lock(mu);
        ++keeps;
        if (keep_refusal) return R<Unit>::failure(*keep_refusal, "no chat_module provider available");
        return R<Unit>::success(Unit{});
    }

    R<std::string> get_log_path() override {
        std::lock_guard<std::mutex> lock(mu);
        return R<std::string>::success(log_path);
    }

    R<bool> health() override { return R<bool>::success(true); }

    R<std::string> get_address() override {
        std::lock_guard<std::mutex> lock(mu);
        if (address_failures_left > 0) {
            --address_failures_left;
            return R<std::string>::failure("account-error", "the account is not ready yet");
        }
        return R<std::string>::success(my_address);
    }

    R<std::string> get_display_name(const std::string& address) override {
        std::lock_guard<std::mutex> lock(mu);
        auto it = display_names.find(address);
        return R<std::string>::success(it == display_names.end() ? std::string{} : it->second);
    }

    R<Unit> set_display_name(const std::string& display_name) override {
        std::lock_guard<std::mutex> lock(mu);
        if (set_name_should_fail) return R<Unit>::failure("account-error", "name rejected");
        display_names[my_address] = display_name;
        return R<Unit>::success(Unit{});
    }

    R<std::string> create_conversation(const std::string& peer_address) override {
        std::lock_guard<std::mutex> lock(mu);
        const std::string cid = "dm-" + peer_address.substr(0, std::min<std::size_t>(6, peer_address.size()));
        chat_ui_backend::ChatConversationInfo c;
        c.convo_id = cid;
        c.kind = "direct";
        c.peer = peer_address;
        c.protocol = "DirectV1";
        c.last_activity_ms = 1700000100000ULL;
        conversations.push_back(c);
        return R<std::string>::success(cid);
    }

    R<std::string> create_group_conversation(const std::string& name, const std::string& desc) override {
        std::lock_guard<std::mutex> lock(mu);
        const std::string cid = "grp-new-1";
        chat_ui_backend::ChatConversationInfo c;
        c.convo_id = cid;
        c.kind = "group";
        c.name = chat_ui_backend::sensitive_text(name);
        c.description = chat_ui_backend::sensitive_text(desc);
        c.protocol = "GroupV3";
        c.last_activity_ms = 1700000200000ULL;
        conversations.push_back(c);
        return R<std::string>::success(cid);
    }

    R<Unit> add_group_members(const std::string& convo_id,
                              const std::vector<std::string>& peer_addresses) override {
        std::lock_guard<std::mutex> lock(mu);
        auto& roster = members_by_convo[convo_id];
        for (const auto& addr : peer_addresses) {
            roster.push_back({addr, true});
        }
        return R<Unit>::success(Unit{});
    }

    // The cursor is the index of the next conversation.
    R<chat_ui_backend::ChatConversationPage> list_conversations(std::optional<std::uint64_t> after,
                                                                std::optional<std::uint16_t> limit) override {
        std::lock_guard<std::mutex> lock(mu);
        ++list_convo_calls;
        const std::size_t n = page_size != 0 ? page_size : limit.value_or(64u);
        const std::size_t from = static_cast<std::size_t>(after.value_or(0u));
        chat_ui_backend::ChatConversationPage page;
        for (std::size_t i = from; i < conversations.size() && i < from + n; ++i) {
            page.conversations.push_back(conversations[i]);
        }
        if (from + n < conversations.size()) page.next = from + n;
        return R<chat_ui_backend::ChatConversationPage>::success(std::move(page));
    }

    R<chat_ui_backend::ChatMessagePage> get_messages(const std::string& convo_id, std::optional<std::uint64_t> before,
                                                     std::optional<std::uint16_t> limit) override {
        std::lock_guard<std::mutex> lock(mu);
        const std::size_t n = page_size != 0 ? page_size : limit.value_or(64u);
        chat_ui_backend::ChatMessagePage page;
        auto it = messages_by_convo.find(convo_id);
        if (it == messages_by_convo.end()) return R<chat_ui_backend::ChatMessagePage>::success(std::move(page));
        std::vector<const chat_ui_backend::ChatMessageInfo*> eligible;
        for (const auto& m : it->second) {
            if (!before || m.seq < *before) eligible.push_back(&m);
        }
        const std::size_t first = eligible.size() > n ? eligible.size() - n : 0u;
        for (std::size_t i = first; i < eligible.size(); ++i) page.messages.push_back(*eligible[i]);
        page.older = first > 0u;
        return R<chat_ui_backend::ChatMessagePage>::success(std::move(page));
    }

    R<chat_ui_backend::ChatMessageInfo> get_message(const std::string& convo_id, std::uint64_t seq) override {
        std::lock_guard<std::mutex> lock(mu);
        ++get_message_calls;
        auto it = messages_by_convo.find(convo_id);
        if (it != messages_by_convo.end()) {
            for (const auto& m : it->second) {
                if (m.seq == seq) return R<chat_ui_backend::ChatMessageInfo>::success(m);
            }
        }
        return R<chat_ui_backend::ChatMessageInfo>::failure("not-found", "no such message");
    }

    R<std::vector<chat_ui_backend::ChatGroupMemberInfo>> list_group_members(const std::string& convo_id) override {
        std::lock_guard<std::mutex> lock(mu);
        auto it = members_by_convo.find(convo_id);
        if (it == members_by_convo.end()) {
            return R<std::vector<chat_ui_backend::ChatGroupMemberInfo>>::success({});
        }
        return R<std::vector<chat_ui_backend::ChatGroupMemberInfo>>::success(it->second);
    }

    R<std::string> get_debug_data(const std::string& convo_id) override {
        std::lock_guard<std::mutex> lock(mu);
        auto it = debug_json_by_convo.find(convo_id);
        if (it == debug_json_by_convo.end()) return R<std::string>::failure("not-found", "no debug data");
        return R<std::string>::success(it->second);
    }

    // Records the message, as chat_module does before it answers; the test sends the event.
    R<std::uint64_t> send_message(const std::string& convo_id, const std::string& content) override {
        std::lock_guard<std::mutex> lock(mu);
        if (send_should_fail) return R<std::uint64_t>::failure("delivery-error", send_failure_detail);
        const std::uint64_t seq = next_seq++;
        messages_by_convo[convo_id].push_back(make_msg(seq, true, content, 1700050000000ULL, std::nullopt));
        set_preview_locked(convo_id, content);
        return R<std::uint64_t>::success(seq);
    }

    R<Unit> set_conversation_nickname(const std::string& convo_id, const std::string& nickname) override {
        std::lock_guard<std::mutex> lock(mu);
        for (auto& c : conversations) {
            if (c.convo_id == convo_id) {
                c.nickname = chat_ui_backend::sensitive_text(nickname);
                return R<Unit>::success(Unit{});
            }
        }
        return R<Unit>::failure("not-found", "unknown conversation");
    }

    R<Unit> delete_conversation(const std::string& convo_id) override {
        std::lock_guard<std::mutex> lock(mu);
        for (auto it = conversations.begin(); it != conversations.end(); ++it) {
            if (it->convo_id == convo_id) {
                conversations.erase(it);
                return R<Unit>::success(Unit{});
            }
        }
        return R<Unit>::failure("not-found", "unknown conversation");
    }

    R<chat_ui_backend::ChatStatusInfo> status() override {
        std::lock_guard<std::mutex> lock(mu);
        ++status_calls;
        if (status_failures_left > 0) {
            --status_failures_left;
            return R<chat_ui_backend::ChatStatusInfo>::failure("not-ready", "no chat_module provider available");
        }
        return R<chat_ui_backend::ChatStatusInfo>::success(current_status);
    }

    // Records a received message and answers its seq, as chat_module does before the event.
    std::uint64_t record_received(const std::string& convo_id, std::string content, std::uint64_t ts,
                                  const std::string& sender) {
        std::lock_guard<std::mutex> lock(mu);
        const std::uint64_t seq = next_seq++;
        set_preview_locked(convo_id, content);
        messages_by_convo[convo_id].push_back(make_msg(seq, false, std::move(content), ts, sender));
        return seq;
    }

    // chat_module's preview is the last message's text.
    void set_preview_locked(const std::string& convo_id, const std::string& content) {
        for (auto& c : conversations) {
            if (c.convo_id == convo_id) c.preview = chat_ui_backend::sensitive_text(content);
        }
    }
};

// Everything the backend published, as the bytes a reader gets.
struct Published {
    std::mutex mu;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> events;
    std::vector<std::string> error_messages;
    std::vector<std::string> send_failed_ids;
    int state_changes = 0;
    int name_saved = 0;

    template <class Ev>
    void add_typed(const char* id, const Ev& ev) {
        auto enc = ::logos::sdk::encode(ev);
        CHECK(enc.has_value());  // the event checks against the contract
        std::lock_guard<std::mutex> lock(mu);
        events.emplace_back(id, std::move(*enc));
    }

    void add_raw(std::string_view id, std::span<const std::uint8_t> bytes) {
        std::lock_guard<std::mutex> lock(mu);
        events.emplace_back(std::string(id), std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    }

    chat_ui_backend::EngineCallbacks callbacks() {
        chat_ui_backend::EngineCallbacks cb;
        cb.on_view_state_changed = [this](const ::chat_ui::View_state_changed_event& e) {
            add_typed("chat_ui.view_state_changed_event", e);
            std::lock_guard<std::mutex> lock(mu);
            ++state_changes;
        };
        cb.on_error = [this](const ::chat_ui::Error_event& e) {
            add_typed("chat_ui.error_event", e);
            std::lock_guard<std::mutex> lock(mu);
            error_messages.push_back(e.message);
        };
        cb.on_send_failed = [this](const ::chat_ui::Send_failed_event& e) {
            add_typed("chat_ui.send_failed_event", e);
            std::lock_guard<std::mutex> lock(mu);
            send_failed_ids.push_back(e.conversation_id);
        };
        cb.on_my_account_name_saved = [this](const ::chat_ui::My_account_name_saved_event& e) {
            add_typed("chat_ui.my_account_name_saved_event", e);
            std::lock_guard<std::mutex> lock(mu);
            ++name_saved;
        };
        cb.on_conversations_delta = [this](std::string_view id,
                                           std::span<const std::uint8_t> b) -> ::logos::sdk::Result<void> {
            add_raw(id, b);
            return {};
        };
        cb.on_messages_delta = [this](std::string_view id,
                                      std::span<const std::uint8_t> b) -> ::logos::sdk::Result<void> {
            add_raw(id, b);
            return {};
        };
        cb.on_members_delta = [this](std::string_view id,
                                     std::span<const std::uint8_t> b) -> ::logos::sdk::Result<void> {
            add_raw(id, b);
            return {};
        };
        return cb;
    }

    std::size_t count(std::string_view id) {
        std::lock_guard<std::mutex> lock(mu);
        return static_cast<std::size_t>(std::count_if(events.begin(), events.end(),
                                                      [&](const auto& e) { return e.first == id; }));
    }
};

bool bytes_contain(std::span<const std::uint8_t> bytes, std::string_view word) {
    const auto* b = reinterpret_cast<const char*>(bytes.data());
    return std::string_view(b, bytes.size()).find(word) != std::string_view::npos;
}

// A key no published payload may have [G1035; Fable addendum N1, N2].
bool forbidden_key(std::string_view k) {
    return k == "content" || k == "preview" || k == "description" || k == "display_name" ||
           k == "current_display_name" || k == "current_description" || k == "delivery_preset" ||
           k == "delivery_adopted";
}

// Walks a decoded payload: no forbidden key, no text holding `word`.
void check_tree(const ::logos::sdk::cbor::Value& v, std::string_view word, const std::string& where) {
    using ::logos::sdk::cbor::Kind;
    if (v.kind() == Kind::Text) {
        if (v.text_view().find(word) != std::string_view::npos) {
            std::cerr << "planted word in " << where << "\n";
            std::abort();
        }
        ++g_checks;
    } else if (v.kind() == Kind::Array) {
        for (const auto& item : v.items()) check_tree(item, word, where);
    } else if (v.kind() == Kind::Map) {
        for (const auto& e : v.entries()) {
            if (e.key.kind() == Kind::Text && forbidden_key(e.key.text_view())) {
                std::cerr << "key " << e.key.text_view() << " in " << where << "\n";
                std::abort();
            }
            check_tree(e.key, word, where);
            check_tree(e.value, word, where);
        }
    }
}

template <class T>
void check_typed(const T& value, std::string_view word, const std::string& where) {
    auto enc = ::logos::sdk::encode(value);
    CHECK(enc.has_value());
    CHECK(!bytes_contain(*enc, word));
    auto tree = ::logos::sdk::cbor::decode(*enc);
    CHECK(tree.has_value());
    check_tree(*tree, word, where);
}

// Decodes every event the backend published, each as its contract type, and walks it.
void check_published(Published& pub, std::string_view word) {
    std::lock_guard<std::mutex> lock(pub.mu);
    CHECK(!pub.events.empty());
    for (const auto& [id, bytes] : pub.events) {
        CHECK(!bytes_contain(bytes, word));
        bool typed = false;
        if (id == "chat_ui.conversations_delta_event") {
            typed = ::logos::sdk::decode<::chat_ui::Conversations_delta_event>(bytes).has_value();
        } else if (id == "chat_ui.messages_delta_event") {
            typed = ::logos::sdk::decode<::chat_ui::Messages_delta_event>(bytes).has_value();
        } else if (id == "chat_ui.members_delta_event") {
            typed = ::logos::sdk::decode<::chat_ui::Members_delta_event>(bytes).has_value();
        } else if (id == "chat_ui.view_state_changed_event") {
            typed = ::logos::sdk::decode<::chat_ui::View_state_changed_event>(bytes).has_value();
        } else if (id == "chat_ui.send_failed_event") {
            typed = ::logos::sdk::decode<::chat_ui::Send_failed_event>(bytes).has_value();
        } else if (id == "chat_ui.error_event") {
            typed = ::logos::sdk::decode<::chat_ui::Error_event>(bytes).has_value();
        } else if (id == "chat_ui.my_account_name_saved_event") {
            typed = ::logos::sdk::decode<::chat_ui::My_account_name_saved_event>(bytes).has_value();
        }
        if (!typed) std::cerr << "event " << id << " does not decode\n";
        CHECK(typed);
        auto tree = ::logos::sdk::cbor::decode(bytes);
        CHECK(tree.has_value());
        check_tree(*tree, word, id);
    }
}

// Everything a reader of the unmarked surface sees: view state, the three snapshots, the error log.
void check_unmarked_surface(const chat_ui_backend::ChatUiEngine& engine, std::string_view word) {
    const auto vs = engine.get_view_state();
    check_typed(vs, word, "view state");
    for (const auto& e : vs.errors) CHECK(e.message.find(word) == std::string::npos);
    check_typed(engine.conversations_snapshot({}), word, "conversations snapshot");
    check_typed(engine.messages_snapshot({}), word, "messages snapshot");
    check_typed(engine.members_snapshot({}), word, "members snapshot");
}

template <class Resp>
auto ok_arm(const Resp& r) {
    using Var = decltype(r.arm);
    using T0 = std::variant_alternative_t<0, Var>;
    if constexpr (!HasFailureField<T0>) {
        CHECK(r.arm.index() == 0u);
        return std::get<0>(r.arm);
    } else {
        CHECK(r.arm.index() == 1u);
        return std::get<1>(r.arm);
    }
}

std::optional<std::string> message_text(const chat_ui_backend::ChatUiEngine& engine, const std::string& convo,
                                        std::uint64_t seq) {
    ::chat_ui::Get_message_texts_to_show_request req;
    req.conversation_id = convo;
    req.seqs = {seq};
    const auto ok = ok_arm(engine.get_message_texts_to_show(req));
    for (const auto& t : ok.texts) {
        if (t.seq == seq) return t.content;
    }
    return std::nullopt;
}

std::optional<::chat_ui::Conversation_texts> conversation_texts(const chat_ui_backend::ChatUiEngine& engine,
                                                                 const std::string& convo) {
    ::chat_ui::Get_conversation_texts_to_show_request req;
    req.conversation_ids = {convo};
    const auto ok = ok_arm(engine.get_conversation_texts_to_show(req));
    for (const auto& c : ok.conversations) {
        if (c.conversation_id == convo) return c;
    }
    return std::nullopt;
}

std::optional<::chat_ui::Conversation_row> conversation_row(const chat_ui_backend::ChatUiEngine& engine,
                                                             const std::string& convo) {
    for (const auto& r : engine.conversations_snapshot({}).rows) {
        if (r.conversation_id == convo) return r;
    }
    return std::nullopt;
}

void test_identity_time_namebook_errorlog() {
    using namespace chat_ui_backend;
    std::cout << "[1/5] Testing Identity, TimeFormat, NameBook, ErrorLog, SessionLogFiles, DebugData...\n";

    // Identity
    CHECK(identity::short_label("0xABCDEF123456") == "0xABCDEF");
    CHECK(identity::short_label("abc") == "abc");
    CHECK(identity::short_label("").empty());
    CHECK(identity::initials("0xABCDEF") == "0x");
    CHECK(identity::initials("ALICE") == "al");
    CHECK(identity::initials("").empty());
    const auto r1 = identity::avatar_ramp("0xABCDEF");
    const auto r2 = identity::avatar_ramp("0xABCDEF");
    CHECK(r1 == r2);
    CHECK(r1 < identity::kAvatarRampCount);
    // Exact FNV-1a verification for "Peer":
    // 2166136261 -> 'P','e','e','r'
    std::uint32_t expected_hash = 2166136261u;
    for (char c : std::string("Peer")) {
        expected_hash = (expected_hash ^ static_cast<std::uint8_t>(c)) * 16777619u;
    }
    CHECK(identity::avatar_ramp("Peer") == expected_hash % identity::kAvatarRampCount);

    // Whitespace & UTF-8 helpers
    CHECK(simplify_whitespace("  hello \n\t  world \r\n ") == "hello world");
    CHECK(utf8_left("caf\xc3\xa9!", 4) == "caf\xc3\xa9");
    CHECK(clamp_utf8_bytes("caf\xc3\xa9", 4) == "caf");  // doesn't split 2-byte UTF-8 sequence

    // TimeFormat
    const std::int64_t base_ms = 1700050000000LL;  // fixed epoch
    const std::int64_t day_ms = 86400000LL;
    CHECK(time_format::short_time(0).empty());
    CHECK(time_format::short_time(base_ms).size() == 5u);
    CHECK(time_format::clock_time_hms(base_ms).size() == 8u);
    CHECK(time_format::same_local_day(base_ms, base_ms + 1000LL));
    CHECK(!time_format::same_local_day(base_ms, base_ms - day_ms));
    CHECK(time_format::day_label(base_ms, base_ms) == "Today");
    CHECK(time_format::day_label(base_ms - day_ms, base_ms) == "Yesterday");
    CHECK(time_format::day_label(base_ms - 5 * day_ms, base_ms) != "Today");
    CHECK(time_format::last_activity_label(base_ms, base_ms) == time_format::short_time(base_ms));
    CHECK(time_format::last_activity_label(base_ms - day_ms, base_ms) == "Yesterday");

    // NameBook
    NameBook book;
    CHECK(book.name("0x1").empty());
    CHECK(!book.record("", "Ignored"));
    CHECK(!book.record("0x1", "   "));
    CHECK(book.record("0x1", "  Alice\n  Smith  "));
    CHECK(book.name("0x1") == "Alice Smith");
    CHECK(!book.record("0x1", "Alice Smith"));  // unchanged
    CHECK(book.record("0x1", "Alice"));
    CHECK(book.name("0x1") == "Alice");

    // ErrorLog
    ErrorLog elog;
    elog.add("first error", base_ms);
    elog.add("second\nerror", base_ms + 1000);
    elog.add("second error", base_ms + 2000);
    elog.add("second error", base_ms + 3000);
    auto pub = elog.published();
    CHECK(pub.size() == 2u);
    CHECK(pub[0].message == "second error" && pub[0].count == 3u);
    CHECK(pub[0].when == time_format::clock_time_hms(base_ms + 1000));
    CHECK(pub[1].message == "first error" && pub[1].count == 1u);
    for (int i = 0; i < 250; ++i) {
        elog.add("burst-" + std::to_string(i), base_ms + i * 1000);
    }
    CHECK(elog.published().size() == ErrorLog::kMaxEntries);

    // SessionLogFiles
    namespace fs = std::filesystem;
    const fs::path tmpdir = fs::temp_directory_path() / "chat_ui_backend_test_logs";
    fs::remove_all(tmpdir);
    fs::create_directories(tmpdir);
    auto touch = [&](const std::string& name, const std::string& body) {
        std::ofstream ofs(tmpdir / name, std::ios::binary);
        ofs << body;
    };
    touch("chat_module_20260101_100000.log", "oldrun");
    touch("chat_module_20260102_123456.001.log", "rot1");
    touch("chat_module_20260102_123456.002.log", "rot2");
    touch("chat_module_20260102_123456.log", "active!");
    touch("other_writer_20260102_123456.log", "ignored");

    const auto runs = list_session_log_runs((tmpdir / "chat_module_20260102_123456.log").string());
    CHECK(runs.size() == 2u);
    CHECK(runs[0].stamp == "20260102_123456");
    CHECK(runs[0].paths.size() == 3u);
    CHECK(runs[0].paths[0].ends_with(".001.log"));
    CHECK(runs[0].paths[1].ends_with(".002.log"));
    CHECK(runs[0].paths[2].ends_with("20260102_123456.log"));
    CHECK(runs[0].bytes == 4u + 4u + 7u);
    CHECK(runs[1].stamp == "20260101_100000");
    CHECK(run_label("20260102_123456") == "2026-01-02 12:34:56");
    CHECK(human_size(512) == "512 bytes");
    CHECK(human_size(2048) == "2.0 KB");
    fs::remove_all(tmpdir);

    // build_debug_data_json
    const std::string raw_dbg =
        R"({"epoch":4,"epoch_fingerprint":"deadbeef","members":[{"account":"0xPEER1111","signer":"s1","sync":"behind","epoch":3,"epoch_fingerprint":"aaaa"},{"account":"0xSELF9999","signer":"s0","sync":"synced","epoch":4,"epoch_fingerprint":"deadbeef"}]})";
    const std::string view_json = build_debug_data_json(raw_dbg, "0xSELF9999", "14:05:09");
    CHECK(view_json.find("\"epoch\":4") != std::string::npos);
    CHECK(view_json.find("\"epochFingerprint\":\"deadbeef\"") != std::string::npos);
    CHECK(view_json.find("\"readAt\":\"14:05:09\"") != std::string::npos);
    // Self member is prepended before peer
    const auto self_pos = view_json.find("\"isSelf\":true");
    const auto peer_pos = view_json.find("\"isSelf\":false");
    CHECK(self_pos != std::string::npos && peer_pos != std::string::npos && self_pos < peer_pos);
    // Canonical sync count order: synced before behind
    const auto synced_cnt = view_json.find("\"sync\":\"synced\",\"count\":1");
    const auto behind_cnt = view_json.find("\"sync\":\"behind\",\"count\":1");
    CHECK(synced_cnt != std::string::npos && behind_cnt != std::string::npos && synced_cnt < behind_cnt);
}

// Waits until the engine's first lists are in, or `timeout_ms` passes.
bool wait_started(chat_ui_backend::ChatUiEngine& engine, std::uint32_t status, int timeout_ms = 10000) {
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        engine.drain_async_tasks();
        const auto vs = engine.get_view_state();
        if (vs.chat_status == status && !vs.my_address.empty() && engine.conversations_snapshot({}).total > 0u) {
            engine.drain_async_tasks();
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

bool has_error(const chat_ui_backend::ChatUiEngine& engine, const std::string& message, std::uint32_t count = 0u) {
    for (const auto& e : engine.get_view_state().errors) {
        if (e.message == message) return count == 0u || e.count == count;
    }
    return false;
}

std::uint64_t texts_revision(const chat_ui_backend::ChatUiEngine& engine, const std::string& convo) {
    const auto row = conversation_row(engine, convo);
    CHECK(row.has_value());
    return row->texts_revision;
}

std::uint32_t unread(const chat_ui_backend::ChatUiEngine& engine, const std::string& convo) {
    const auto row = conversation_row(engine, convo);
    CHECK(row.has_value());
    return row->unread_total;
}

void test_engine_start_lists_and_texts() {
    using namespace chat_ui_backend;
    std::cout << "[2/5] Testing the start in _init, paged lists, rows without texts, texts to show, "
                 "texts_revision, the planted word and the dropped texts...\n";

    auto mock = std::make_shared<MockChatClient>();
    constexpr std::int64_t now = 1700050000000LL;
    constexpr std::int64_t day = 86400000LL;
    const std::string P = kPlanted;
    const std::string bob = "0xBOB123456789";

    // Two pages per list, and a start that has to be asked again three times.
    mock->page_size = 2u;
    mock->status_failures_left = 2;
    mock->address_failures_left = 1;
    mock->next_seq = 100u;

    ChatConversationInfo c_hist;
    c_hist.convo_id = "c-hist";
    c_hist.kind = "direct";
    c_hist.peer = "0xHIST00001111";
    c_hist.last_activity_ms = static_cast<std::uint64_t>(now);
    c_hist.history_only = true;
    c_hist.preview = sensitive_text("Old session " + P);

    ChatConversationInfo c_dm;
    c_dm.convo_id = "c-dm";
    c_dm.kind = "direct";
    c_dm.peer = bob;
    c_dm.protocol = "DirectV1";
    c_dm.last_activity_ms = static_cast<std::uint64_t>(now - 5000);
    c_dm.preview = sensitive_text("Hey\nthere " + P);

    ChatConversationInfo c_grp;
    c_grp.convo_id = "c-grp";
    c_grp.kind = "group";
    c_grp.name = sensitive_text("Core Team " + P);
    c_grp.description = sensitive_text("Protocol chat " + P);
    c_grp.protocol = "GroupV3";
    c_grp.last_activity_ms = static_cast<std::uint64_t>(now - 1000);
    c_grp.preview = sensitive_text("Welcome " + P);

    mock->conversations = {c_hist, c_dm, c_grp};
    mock->display_names[mock->my_address] = "Alice";
    mock->display_names[bob] = "Bob";

    {
        auto& grp = mock->messages_by_convo["c-grp"];
        grp.push_back(make_msg(1u, false, "Yesterday " + P, static_cast<std::uint64_t>(now - day), bob));
        grp.push_back(make_msg(2u, false, "First today " + P, static_cast<std::uint64_t>(now - 20000), bob));
        grp.push_back(make_msg(3u, false, "Second today " + P, static_cast<std::uint64_t>(now - 10000), bob));
        grp.push_back(make_msg(4u, true, "My reply " + P, static_cast<std::uint64_t>(now - 5000), std::nullopt));
        mock->messages_by_convo["c-dm"].push_back(
            make_msg(50u, false, "DM hello " + P, static_cast<std::uint64_t>(now - 6000), bob));
    }
    mock->members_by_convo["c-grp"] = {
        {mock->my_address, false},
        {bob, false},
        {"0xCHARLIE99999", true},
    };
    mock->debug_json_by_convo["c-grp"] =
        R"({"epoch":7,"epoch_fingerprint":"cafebabe","members":[{"account":"0xABCDEF1234567890abcdef","signer":"me","sync":"synced","epoch":7,"epoch_fingerprint":"cafebabe"}]})";

    Published pub;
    ChatUiEngine engine(mock, pub.callbacks(), [] { return now; });
    CHECK(engine.get_view_state().chat_status == kStatusStopped);

    // Before the start, an action that needs chat fails cleanly.
    {
        ::chat_ui::Create_conversation_request req;
        req.peer_address = "0x1234";
        CHECK(!is_ok_resp(engine.create_conversation(req)));
        CHECK(has_error(engine, "Failed to create DM: chat is not online"));
    }

    // [G1035] The start: no init call, a status read asked again until chat_module answers.
    engine.start();
    CHECK(engine.get_view_state().chat_status == kStatusInitialising);
    CHECK(wait_started(engine, kStatusOnline));
    {
        const auto st = engine.get_view_state();
        CHECK(st.chat_status == kStatusOnline);
        CHECK(st.my_address == mock->my_address);
        CHECK(st.my_label == "0xABCDEF");
        CHECK(st.my_initials == "0x");
        CHECK(st.my_account_name == "Alice");
        std::lock_guard<std::mutex> lock(mock->mu);
        CHECK(mock->status_calls >= 4);
        CHECK(mock->list_convo_calls == 2);  // 3 conversations, 2 a page
    }
    // A reason asked again is reported once; chat_module's detail is the reason.
    CHECK(has_error(engine, "Could not reach the chat module: no chat_module provider available", 1u));
    CHECK(has_error(engine, "Failed to get your address: the account is not ready yet", 1u));

    // Rows: sorted, keyed, with no texts. The texts come from get_conversation_texts_to_show.
    {
        const auto csnap = engine.conversations_snapshot({});
        CHECK(csnap.total == 3u);
        CHECK(csnap.rows[0].conversation_id == "c-grp");
        CHECK(csnap.rows[0].is_group);
        CHECK(csnap.rows[1].conversation_id == "c-dm");
        CHECK(csnap.rows[1].peer_label == "0xBOB123");
        // A published name is not marked: a direct conversation's row carries it [G1035].
        CHECK(csnap.rows[1].peer_name == "Bob");
        CHECK(csnap.rows[0].peer_name.empty());  // a group
        CHECK(csnap.rows[2].conversation_id == "c-hist");
        CHECK(csnap.rows[2].history_only);
        CHECK(csnap.rows[2].peer_name.empty());  // no name published
        CHECK(csnap.rows[0].texts_revision != 0u);
        CHECK(csnap.rows[0].texts_revision != csnap.rows[1].texts_revision);
        CHECK(csnap.rows[1].texts_revision != csnap.rows[2].texts_revision);

        const auto grp = conversation_texts(engine, "c-grp");
        CHECK(grp.has_value());
        CHECK(grp->display_name == "Core Team " + P);
        CHECK(grp->description == "Protocol chat " + P);
        CHECK(grp->preview == "Welcome " + P);
        // A direct conversation without a nickname has no display_name: the view shows peer_label.
        const auto dm = conversation_texts(engine, "c-dm");
        CHECK(dm.has_value());
        CHECK(!dm->display_name.has_value());
        CHECK(!dm->description.has_value());
        CHECK(dm->preview == "Hey there " + P);

        // [Fable A5] An id the backend does not hold is left out; a repeated id is answered once.
        ::chat_ui::Get_conversation_texts_to_show_request req;
        req.conversation_ids = {"c-grp", "c-missing", "c-dm", "c-grp"};
        const auto ok = ok_arm(engine.get_conversation_texts_to_show(req));
        CHECK(ok.conversations.size() == 2u);
        CHECK(ok.conversations[0].conversation_id == "c-grp");
        CHECK(ok.conversations[1].conversation_id == "c-dm");

        req.conversation_ids.clear();
        CHECK(get_failure(engine.get_conversation_texts_to_show(req)).code == "invalid-argument");
        req.conversation_ids.assign(65u, "c-grp");
        CHECK(get_failure(engine.get_conversation_texts_to_show(req)).code == "invalid-argument");
        req.conversation_ids.assign(64u, "c-grp");
        CHECK(ok_arm(engine.get_conversation_texts_to_show(req)).conversations.size() == 1u);
    }

    // Selecting the group reads its messages a page at a time, newest first in the list.
    {
        ::chat_ui::Select_conversation_request req;
        req.conversation_id = "c-grp";
        with_ok(engine.select_conversation(req), [](const auto& ok) { CHECK(ok.selected); });
        engine.drain_async_tasks();

        const auto vs = engine.get_view_state();
        CHECK(vs.current_conversation_id == "c-grp");
        CHECK(vs.loaded_conversation_id == "c-grp");
        CHECK(vs.current_is_group);
        CHECK(vs.current_peer_name.empty());
        CHECK(vs.current_protocol == "GroupV3");
        CHECK(vs.num_members == 2u);
        CHECK(vs.num_pending_members == 1u);

        const auto msnap = engine.messages_snapshot({});
        CHECK(msnap.total == 4u);
        CHECK(msnap.rows[0].seq == 4u);
        CHECK(msnap.rows[0].is_me);
        CHECK(msnap.rows[0].sender == "Me");
        CHECK(!msnap.rows[0].same_sender_as_previous);
        CHECK(!msnap.rows[0].show_day_separator);
        CHECK(msnap.rows[1].seq == 3u);
        CHECK(msnap.rows[1].same_sender_as_previous);
        CHECK(msnap.rows[1].sender_name == "Bob");
        CHECK(msnap.rows[2].seq == 2u);
        CHECK(!msnap.rows[2].same_sender_as_previous);  // broken by the day boundary
        CHECK(msnap.rows[2].show_day_separator);
        CHECK(msnap.rows[2].day_label == "Today");
        CHECK(msnap.rows[3].seq == 1u);
        CHECK(msnap.rows[3].day_label == "Yesterday");

        const auto rsnap = engine.members_snapshot({});
        CHECK(rsnap.total == 3u);
        CHECK(rsnap.rows[0].is_self && rsnap.rows[0].account_name == "Alice");
        CHECK(rsnap.rows[1].account_name == "Bob");
        CHECK(rsnap.rows[2].pending);
    }

    // get_message_texts_to_show: the seqs of the rows; another conversation's seq, a seq not held,
    // and a conversation not shown are left out, not failed [Fable A5].
    {
        CHECK(message_text(engine, "c-grp", 4u) == "My reply " + P);
        CHECK(message_text(engine, "c-grp", 1u) == "Yesterday " + P);

        ::chat_ui::Get_message_texts_to_show_request req;
        req.conversation_id = "c-grp";
        req.seqs = {4u, 50u, 999u, 1u, 4u};
        const auto ok = ok_arm(engine.get_message_texts_to_show(req));
        CHECK(ok.texts.size() == 2u);
        CHECK(ok.texts[0].seq == 4u && ok.texts[0].content == "My reply " + P);
        CHECK(ok.texts[1].seq == 1u && ok.texts[1].content == "Yesterday " + P);
        CHECK(!message_text(engine, "c-dm", 50u).has_value());

        req.seqs.clear();
        CHECK(get_failure(engine.get_message_texts_to_show(req)).code == "invalid-argument");
        req.seqs.assign(65u, 4u);
        CHECK(get_failure(engine.get_message_texts_to_show(req)).code == "invalid-argument");
    }

    // A sent message reaches the list through message_sent_event, by its seq; the text is read with
    // get_message. A repeated event adds no second row.
    {
        const std::uint64_t rev_before = texts_revision(engine, "c-grp");
        ::chat_ui::Send_message_as_typed_request req;
        req.conversation_id = "c-grp";
        req.content = "Hello group " + P;
        with_ok(engine.send_message_as_typed(req), [](const auto& ok) { CHECK(ok.sent); });
        engine.on_message_sent({"c-grp", 100u, static_cast<std::uint64_t>(now)});
        engine.on_message_sent({"c-grp", 100u, static_cast<std::uint64_t>(now)});
        engine.drain_async_tasks();
        auto msnap = engine.messages_snapshot({});
        CHECK(msnap.total == 5u);
        CHECK(msnap.rows[0].seq == 100u);
        CHECK(msnap.rows[0].is_me);
        CHECK(!msnap.rows[0].delivered);
        CHECK(message_text(engine, "c-grp", 100u) == "Hello group " + P);

        engine.on_message_delivered({"c-grp", 100u});
        engine.drain_async_tasks();
        CHECK(engine.messages_snapshot({}).rows[0].delivered);

        // [Fable A2] The preview changed, cut from the text in memory: texts_revision moves.
        CHECK(texts_revision(engine, "c-grp") > rev_before);
        CHECK(conversation_texts(engine, "c-grp")->preview == "Hello group " + P);
        CHECK(unread(engine, "c-grp") == 0u);
    }

    // A message in another conversation: unread rises, and so does texts_revision with the preview.
    // The same preview again moves unread only.
    {
        const std::uint64_t rev0 = texts_revision(engine, "c-dm");
        const std::uint64_t s1 = mock->record_received("c-dm", "Ping " + P, static_cast<std::uint64_t>(now + 1000), bob);
        engine.on_message_received({"c-dm", s1, static_cast<std::uint64_t>(now + 1000), bob});
        engine.drain_async_tasks();
        CHECK(engine.conversations_snapshot({}).rows[0].conversation_id == "c-dm");
        CHECK(unread(engine, "c-dm") == 1u);
        const std::uint64_t rev1 = texts_revision(engine, "c-dm");
        CHECK(rev1 > rev0);
        CHECK(conversation_texts(engine, "c-dm")->preview == "Ping " + P);

        const std::uint64_t s2 = mock->record_received("c-dm", "Ping " + P, static_cast<std::uint64_t>(now + 2000), bob);
        engine.on_message_received({"c-dm", s2, static_cast<std::uint64_t>(now + 2000), bob});
        engine.drain_async_tasks();
        CHECK(unread(engine, "c-dm") == 2u);
        CHECK(texts_revision(engine, "c-dm") == rev1);
        // The thread shown is the group's: the DM's seqs are not answered.
        CHECK(!message_text(engine, "c-dm", s1).has_value());
    }

    // An event naming a seq chat_module does not hold: a reason in the error log, no row.
    {
        engine.on_message_received({"c-grp", 777u, static_cast<std::uint64_t>(now + 2500), bob});
        engine.drain_async_tasks();
        CHECK(has_error(engine, "Could not read a message: no such message"));
        CHECK(engine.messages_snapshot({}).total == 5u);
    }

    // A nickname moves texts_revision and is the display_name.
    {
        const std::uint64_t rev0 = texts_revision(engine, "c-dm");
        const std::uint32_t unread0 = unread(engine, "c-dm");
        ::chat_ui::Set_conversation_nickname_as_typed_request req;
        req.conversation_id = "c-dm";
        req.nickname = "Bobby " + P;
        with_ok(engine.set_conversation_nickname_as_typed(req), [](const auto& ok) { CHECK(ok.updated); });
        CHECK(texts_revision(engine, "c-dm") > rev0);
        CHECK(unread(engine, "c-dm") == unread0);
        CHECK(conversation_texts(engine, "c-dm")->display_name == "Bobby " + P);

        // The same nickname again changes nothing.
        const std::uint64_t rev1 = texts_revision(engine, "c-dm");
        with_ok(engine.set_conversation_nickname_as_typed(req), [](const auto& ok) { CHECK(ok.updated); });
        CHECK(texts_revision(engine, "c-dm") == rev1);
        CHECK(conversation_row(engine, "c-dm")->peer_name == "Bob");  // shown only without a nickname
    }

    // A published name changing moves peer_name, and not texts_revision.
    {
        const std::uint64_t rev0 = texts_revision(engine, "c-dm");
        {
            std::lock_guard<std::mutex> lock(mock->mu);
            mock->display_names[bob] = "Robert";
        }
        engine.on_display_name_changed({bob, "Robert"});
        CHECK(conversation_row(engine, "c-dm")->peer_name == "Robert");
        CHECK(texts_revision(engine, "c-dm") == rev0);
        CHECK(conversation_row(engine, "c-grp")->peer_name.empty());
    }

    // A group renamed in chat_module: the reload moves texts_revision; the other rows keep theirs.
    {
        const std::uint64_t grp0 = texts_revision(engine, "c-grp");
        const std::uint64_t dm0 = texts_revision(engine, "c-dm");
        const std::uint64_t hist0 = texts_revision(engine, "c-hist");
        {
            std::lock_guard<std::mutex> lock(mock->mu);
            for (auto& c : mock->conversations) {
                if (c.convo_id == "c-grp") c.name = sensitive_text("Core Team 2 " + P);
            }
        }
        engine.on_conversation_updated("c-grp");
        engine.drain_async_tasks();
        CHECK(texts_revision(engine, "c-grp") > grp0);
        CHECK(texts_revision(engine, "c-dm") == dm0);
        CHECK(texts_revision(engine, "c-hist") == hist0);
        CHECK(conversation_texts(engine, "c-grp")->display_name == "Core Team 2 " + P);
        CHECK(unread(engine, "c-dm") == 2u);  // a reload keeps unread
    }

    // An invite: unread 1, which its first message keeps; the second counts.
    {
        ChatConversationInfo c_inv;
        c_inv.convo_id = "c-inv";
        c_inv.kind = "group";
        c_inv.name = sensitive_text("Invited " + P);
        c_inv.last_activity_ms = static_cast<std::uint64_t>(now + 2600);
        {
            std::lock_guard<std::mutex> lock(mock->mu);
            mock->conversations.push_back(c_inv);
        }
        engine.on_conversation_created({"c-inv", false, "0xNEW", "group"});
        engine.drain_async_tasks();
        CHECK(unread(engine, "c-inv") == 1u);
        CHECK(conversation_texts(engine, "c-inv")->display_name == "Invited " + P);

        const std::uint64_t s1 = mock->record_received("c-inv", "Welcome " + P, static_cast<std::uint64_t>(now + 3000), "0xNEW");
        engine.on_message_received({"c-inv", s1, static_cast<std::uint64_t>(now + 3000), "0xNEW"});
        engine.drain_async_tasks();
        CHECK(unread(engine, "c-inv") == 1u);
        const std::uint64_t s2 = mock->record_received("c-inv", "Second " + P, static_cast<std::uint64_t>(now + 4000), "0xNEW");
        engine.on_message_received({"c-inv", s2, static_cast<std::uint64_t>(now + 4000), "0xNEW"});
        engine.drain_async_tasks();
        CHECK(unread(engine, "c-inv") == 2u);
    }

    // A failed send: chat_module's failure detail is the reason; the text goes nowhere but back to
    // chat_module [G1035; Fable C6].
    {
        mock->send_should_fail = true;
        ::chat_ui::Send_message_as_typed_request req;
        req.conversation_id = "c-grp";
        req.content = "Retry " + P;
        const auto res = engine.send_message_as_typed(req);
        CHECK(!is_ok_resp(res));
        CHECK(get_failure(res).code == "delivery-error");
        CHECK(get_failure(res).detail == std::optional<std::string>("peer unreachable"));
        check_typed(res, P, "send failure response");
        {
            std::lock_guard<std::mutex> lock(pub.mu);
            CHECK(pub.send_failed_ids == std::vector<std::string>{"c-grp"});
        }
        CHECK(has_error(engine, "Failed to send message: peer unreachable"));
        mock->send_should_fail = false;
    }

    // The account name, its failure, and a published name reaching the view state.
    {
        ::chat_ui::Save_my_account_name_request req;
        req.name = "Alice Prime";
        with_ok(engine.save_my_account_name(req), [](const auto& ok) { CHECK(ok.saved); });
        CHECK(pub.name_saved == 1);
        engine.on_display_name_changed({mock->my_address, "Alice Prime"});
        CHECK(engine.get_view_state().my_account_name == "Alice Prime");

        mock->set_name_should_fail = true;
        req.name = "BadName";
        CHECK(!is_ok_resp(engine.save_my_account_name(req)));
        CHECK(engine.get_view_state().my_account_name_problem == "name rejected");
        mock->set_name_should_fail = false;
    }

    // Debug data.
    {
        ::chat_ui::Set_debug_data_shown_request req;
        req.shown = true;
        CHECK(engine.set_debug_data_shown(req).shown);
        const auto dbg = engine.get_view_state().debug_data_json;
        CHECK(dbg.find("\"epoch\":7") != std::string::npos);
        CHECK(dbg.find("\"epochFingerprint\":\"cafebabe\"") != std::string::npos);
    }

    // [G1035; Fable C3, C6] The planted word is in no event, row, snapshot, view state or error entry.
    check_published(pub, P);
    check_unmarked_surface(engine, P);

    // [G1035; Fable A4] A thread switch drops the last thread's texts: its seqs are not answered.
    {
        CHECK(message_text(engine, "c-grp", 100u).has_value());
        ::chat_ui::Select_conversation_request req;
        req.conversation_id = "c-dm";
        with_ok(engine.select_conversation(req), [](const auto& ok) { CHECK(ok.selected); });
        engine.drain_async_tasks();
        CHECK(!message_text(engine, "c-grp", 100u).has_value());
        CHECK(!message_text(engine, "c-grp", 4u).has_value());
        CHECK(message_text(engine, "c-dm", 50u) == "DM hello " + P);
        const auto vs = engine.get_view_state();
        CHECK(vs.current_peer_label == "0xBOB123");
        CHECK(vs.current_peer_name == "Robert");  // the thread header's fallback after a nickname
        CHECK(!vs.current_is_group);
        const auto msnap = engine.messages_snapshot({});
        CHECK(msnap.total == 3u);  // 50 and the two pings
        for (const auto& row : msnap.rows) CHECK(row.seq != 100u && row.seq != 4u);
        CHECK(unread(engine, "c-dm") == 0u);
    }

    // [G1035; Fable A4] A deleted conversation's texts go with it.
    {
        ::chat_ui::Delete_conversation_request req;
        req.conversation_id = "c-dm";
        with_ok(engine.delete_conversation(req), [](const auto& ok) { CHECK(ok.deleted); });
        engine.on_conversation_deleted("c-dm");
        engine.drain_async_tasks();
        CHECK(engine.get_view_state().current_conversation_id.empty());
        CHECK(engine.messages_snapshot({}).total == 0u);
        CHECK(engine.members_snapshot({}).total == 0u);
        CHECK(!conversation_row(engine, "c-dm").has_value());
        CHECK(!conversation_texts(engine, "c-dm").has_value());
        CHECK(!message_text(engine, "c-dm", 50u).has_value());
        CHECK(conversation_texts(engine, "c-grp").has_value());
    }

    // Back online: the lists are read again; unchanged texts keep their revision.
    {
        const std::uint64_t grp0 = texts_revision(engine, "c-grp");
        int before = 0;
        {
            std::lock_guard<std::mutex> lock(mock->mu);
            before = mock->list_convo_calls;
        }
        engine.on_delivery_state_changed({"offline", ""});
        CHECK(engine.get_view_state().chat_status == kStatusOffline);
        engine.on_delivery_state_changed({"online", ""});
        engine.drain_async_tasks();
        CHECK(engine.get_view_state().chat_status == kStatusOnline);
        {
            std::lock_guard<std::mutex> lock(mock->mu);
            CHECK(mock->list_convo_calls > before);
        }
        CHECK(texts_revision(engine, "c-grp") == grp0);
    }

    check_published(pub, P);
    check_unmarked_surface(engine, P);

    // [G1035; Fable A4] At destroy the lists go with their texts.
    engine.shutdown();
    CHECK(!conversation_texts(engine, "c-grp").has_value());
}

// A start that chat_module never answers leaves the engine initialising, and its shutdown does not wait
// for an attempt.
void test_engine_start_without_chat_module() {
    using namespace chat_ui_backend;
    std::cout << "[3/5] Testing a start chat_module never answers, and its shutdown...\n";
    auto mock = std::make_shared<MockChatClient>();
    mock->status_failures_left = 1000000;
    Published pub;
    ChatUiEngine engine(mock, pub.callbacks());
    engine.start();
    for (int waited = 0; waited < 5000; waited += 10) {
        if (has_error(engine, "Could not reach the chat module: no chat_module provider available")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(has_error(engine, "Could not reach the chat module: no chat_module provider available", 1u));
    CHECK(engine.get_view_state().chat_status == kStatusInitialising);

    // A delivery event while waiting: chat_module answers, so the start is tried again at once.
    mock->status_failures_left = 0;
    engine.on_delivery_state_changed({"online", ""});
    for (int waited = 0; waited < 5000 && engine.conversations_snapshot({}).revision == 0u; waited += 10) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    engine.drain_async_tasks();
    CHECK(engine.get_view_state().chat_status == kStatusOnline);
    CHECK(engine.get_view_state().my_address == mock->my_address);

    const auto t0 = std::chrono::steady_clock::now();
    engine.shutdown();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    check_published(pub, kPlanted);
}

void test_chat_module_contract_root_nonzero() {
    std::cout << "[4/5] Testing chat_module's contract document root...\n";
    const auto& root = ::logos::sdk::gen::doc_chat::document.root;
    bool any_nonzero = false;
    for (std::uint8_t b : root) {
        if (b != 0) any_nonzero = true;
    }
    CHECK(any_nonzero);
}

// A hand-made Runtime for the C ABI test. Its `call` refuses `establish_route` inline with the code a
// run sets, as lcn-conform's refusing binding does (conform-route-refusal decision, §2-§4); every
// other operation is one the backend must not reach while it has no route, and is counted.
struct CabiHarness {
    // The engine's worker publishes and calls too, so these are read and written under `mu`.
    static inline std::mutex mu;
    static inline std::vector<std::pair<std::string, std::vector<std::uint8_t>>> published_events;
    static inline std::vector<std::chrono::steady_clock::time_point> refusals;
    static inline std::vector<std::string> unexpected;  // operations or methods not served

    static inline std::atomic<logos_error_code_t> refusal_code{LOGOS_ERR_NOT_READY};
    static inline std::atomic<int> inside{0};            // threads inside a Runtime Control operation
    static inline std::atomic<bool> destroyed{false};    // `_destroy` has returned
    static inline std::atomic<int> after_destroy{0};     // operations that came after it

    static void reset(logos_error_code_t code) {
        std::lock_guard<std::mutex> lock(mu);
        published_events.clear();
        refusals.clear();
        unexpected.clear();
        refusal_code = code;
        inside = 0;
        destroyed = false;
        after_destroy = 0;
    }

    static std::size_t refused() {
        std::lock_guard<std::mutex> lock(mu);
        return refusals.size();
    }

    struct Inside {
        Inside() {
            ++inside;
            if (destroyed) ++after_destroy;
        }
        ~Inside() { --inside; }
    };

    static logos_result_t not_served(const char* what) {
        std::lock_guard<std::mutex> lock(mu);
        unexpected.emplace_back(what);
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }

    // [§2, B3, B4] Outputs cleared first; a request read before it is refused; the Runtime's code.
    static logos_result_t stub_call(const logos_runtime_control_binding_t*, const char* method,
                                    const std::uint8_t* params, std::size_t params_len, std::uint8_t** out,
                                    std::size_t* out_len) {
        const Inside in;
        if (out) *out = nullptr;
        if (out_len) *out_len = 0;
        if (!out || !out_len) return logos_result_t{LOGOS_ERR_INVALID_PARAMS, "null output", nullptr, 0};
        if (!method || std::string_view(method) != "establish_route") {
            return not_served(method ? method : "call(null)");
        }
        if (!params || params_len == 0 || !::logos::sdk::cbor::decode(std::span(params, params_len)).has_value()) {
            return logos_result_t{LOGOS_ERR_INVALID_PARAMS, "establish_route request does not decode", nullptr, 0};
        }
        const logos_error_code_t code = refusal_code;
        {
            std::lock_guard<std::mutex> lock(mu);
            refusals.push_back(std::chrono::steady_clock::now());
        }
        return logos_result_t{code,
                              code == LOGOS_ERR_NOT_READY ? "no selected provider is ready"
                                                          : "not authorised to reach a provider",
                              nullptr, 0};
    }
    static void stub_release_resp(const logos_runtime_control_binding_t*, std::uint8_t*, std::size_t) {
        const Inside in;
        (void)not_served("release_response");
    }
    static logos_result_t stub_sub(const logos_runtime_control_binding_t*, const char*,
                                   logos_event_handler_t, void*, logos_subscription_id_t*) {
        const Inside in;
        return not_served("subscribe");
    }
    static logos_result_t stub_unsub(const logos_runtime_control_binding_t*, logos_subscription_id_t) {
        const Inside in;
        return not_served("unsubscribe");
    }
    static logos_result_t stub_mat(const logos_runtime_control_binding_t*, const char*,
                                   const std::uint8_t[32], const std::uint8_t*, std::size_t,
                                   logos_route_handle_t*) {
        const Inside in;
        return not_served("materialize_route");
    }
    static logos_result_t stub_conn(const logos_runtime_control_binding_t*, const std::uint8_t*, std::size_t,
                                    const std::uint8_t[32], logos_runtime_control_binding_t*, std::uint64_t*) {
        const Inside in;
        return not_served("connect_remote");
    }
    static void stub_rel(logos_runtime_control_binding_t*) {
        const Inside in;
        (void)not_served("release");
    }
    static logos_result_t stub_prep(const logos_runtime_control_binding_t*, const char*,
                                    const std::uint8_t*, std::size_t,
                                    const logos_async_options_t*, const logos_async_callbacks_t*,
                                    logos_async_call_t*) {
        const Inside in;
        return not_served("prepare_call");
    }
    static logos_result_t stub_obs(const logos_runtime_control_binding_t*,
                                   logos_subscription_end_handler_t, void*) {
        const Inside in;
        return not_served("observe_subscription_end");
    }
    static logos_result_t stub_caller(const logos_invocation_context_t*, logos_caller_view_t* out) {
        static const char kRt[] = "test-rt";
        static const char kMod[] = "basecamp_bridge";
        out->kind = LOGOS_CALLER_MODULE;
        out->value.module.runtime_instance_id =
            logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kRt), sizeof(kRt) - 1u};
        out->value.module.module_instance_id =
            logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kMod), sizeof(kMod) - 1u};
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static bool stub_is_cancelled(const logos_invocation_context_t*) { return false; }
    static logos_result_t stub_inv_pub(const logos_invocation_context_t*, const char*,
                                       const std::uint8_t*, std::size_t) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static const logos_invocation_context_t* stub_current(void* state) {
        return static_cast<const logos_invocation_context_t*>(state);
    }
    static logos_error_code_t stub_publish(void*, const char* ev_id,
                                           const std::uint8_t* data, std::size_t len) {
        std::lock_guard<std::mutex> lock(mu);
        published_events.emplace_back(std::string(ev_id), std::vector<std::uint8_t>(data, data + len));
        return LOGOS_OK;
    }
};

using CabiDispatchFn = logos_result_t (*)(void*, const char*, const std::uint8_t*, std::size_t, std::uint8_t**,
                                          std::size_t*);
using CabiFreeFn = void (*)(void*, std::uint8_t*);

// [§4 checks 2, 3] A valid request answers LOGOS_OK within the deadline with a declared response: a
// failure arm is fine, the shared NOT_READY, INVALID_PARAMS or METHOD_NOT_FOUND is not (RUNTIME
// l.613-616: waiting for chat_module is the backend's own state).
template <class Resp, class Req>
Resp dispatch_declared(CabiDispatchFn dispatch, CabiFreeFn free_fn, void* inst, const char* method, const Req& req,
                       bool marked_req = false, bool marked_resp = false) {
    auto enc = ::logos::sdk::encode(req, marked_req);
    CHECK(enc.has_value());
    std::uint8_t* out_ptr = nullptr;
    std::size_t out_len = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const logos_result_t r = dispatch(inst, method, enc->data(), enc->size(), &out_ptr, &out_len);
    const auto took = std::chrono::steady_clock::now() - t0;
    if (r.code != LOGOS_OK) {
        std::cerr << method << " answered status " << static_cast<int>(r.code) << "\n";
    }
    CHECK(r.code == LOGOS_OK);
    CHECK(took < std::chrono::seconds(2));
    CHECK(out_ptr != nullptr && out_len > 0);
    auto dec = ::logos::sdk::decode<Resp>(std::span(out_ptr, out_len), marked_resp);
    CHECK(dec.has_value());
    free_fn(inst, out_ptr);
    return std::move(*dec);
}

// [§4] One run of the refusal row, with `code` as the Runtime's answer to establish_route.
void run_cabi_with_refusal(const char* lib_path, logos_error_code_t code) {
    CabiHarness::reset(code);
    void* handle = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << "dlopen failed: " << dlerror() << "\n";
        std::abort();
    }

    using InitFn = logos_result_t (*)(const logos_module_init_input_t*, void**);
    using DestroyFn = void (*)(void*);

    auto fn_init = reinterpret_cast<InitFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_init"));
    auto fn_dispatch = reinterpret_cast<CabiDispatchFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_dispatch"));
    auto fn_free = reinterpret_cast<CabiFreeFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_free"));
    auto fn_destroy = reinterpret_cast<DestroyFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_destroy"));
    CHECK(fn_init && fn_dispatch && fn_free && fn_destroy);

    logos_runtime_control_vtable_t rc_vt{};
    rc_vt.abi_version = ::logos::sdk::kRuntimeControlVtableAbiVersion;
    rc_vt.struct_size = sizeof(rc_vt);
    std::memcpy(rc_vt.schema_root, ::logos::sdk::gen::desc_chat_ui_backend::expected_rc_schema_root.data(),
                sizeof(rc_vt.schema_root));
    rc_vt.call = &CabiHarness::stub_call;
    rc_vt.release_response = &CabiHarness::stub_release_resp;
    rc_vt.subscribe = &CabiHarness::stub_sub;
    rc_vt.unsubscribe = &CabiHarness::stub_unsub;
    rc_vt.materialize_route = &CabiHarness::stub_mat;
    rc_vt.connect_remote = &CabiHarness::stub_conn;
    rc_vt.release = &CabiHarness::stub_rel;
    rc_vt.prepare_call = &CabiHarness::stub_prep;
    rc_vt.observe_subscription_end = &CabiHarness::stub_obs;
    logos_runtime_control_binding_t rc_binding{&rc_vt, &rc_vt};

    logos_invocation_context_vtable_t inv_vt{};
    inv_vt.abi_version = ::logos::sdk::kInvocationContextAbiVersion;
    inv_vt.struct_size = sizeof(inv_vt);
    inv_vt.caller = &CabiHarness::stub_caller;
    inv_vt.is_cancelled = &CabiHarness::stub_is_cancelled;
    inv_vt.publish = &CabiHarness::stub_inv_pub;
    logos_invocation_context_t inv_ctx{&inv_vt, &inv_vt};

    logos_module_init_input_t init_in{};
    init_in.abi_version = ::logos::sdk::kModuleInitAbiVersion;
    init_in.struct_size = sizeof(init_in);
    init_in.runtime_control = &rc_binding;
    init_in.publish = &CabiHarness::stub_publish;
    init_in.publish_user_data = nullptr;
    init_in.state_dir = nullptr;
    init_in.invocation_access = logos_invocation_access_t{&inv_ctx, &CabiHarness::stub_current};

    // [§4 check 1] The backend starts in `_init`, and `_init` waits on nothing [G1035; Fable C5].
    void* inst = nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    logos_result_t ir = fn_init(&init_in, &inst);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(ir.code == LOGOS_OK && inst != nullptr);

    // The worker asks for chat_module's route, and is refused.
    for (int waited = 0; waited < 5000 && CabiHarness::refused() == 0u; waited += 5) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(CabiHarness::refused() >= 1u);

    // [§4 checks 2, 3] Every declared method, with a valid request, while the route is refused.
    {
        const auto vs = dispatch_declared<::chat_ui::Get_view_state_response>(fn_dispatch, fn_free, inst,
                                                                              "get_view_state",
                                                                              ::chat_ui::Get_view_state_request{});
        CHECK(vs.chat_status == chat_ui_backend::kStatusInitialising);
        CHECK(dispatch_declared<::chat_ui::Conversations_snapshot_response>(
                  fn_dispatch, fn_free, inst, "conversations_snapshot", ::chat_ui::Conversations_snapshot_request{})
                  .total == 0u);
        CHECK(dispatch_declared<::chat_ui::Messages_snapshot_response>(fn_dispatch, fn_free, inst,
                                                                       "messages_snapshot",
                                                                       ::chat_ui::Messages_snapshot_request{})
                  .total == 0u);
        CHECK(dispatch_declared<::chat_ui::Members_snapshot_response>(fn_dispatch, fn_free, inst,
                                                                      "members_snapshot",
                                                                      ::chat_ui::Members_snapshot_request{})
                  .total == 0u);

        ::chat_ui::Get_message_texts_to_show_request texts_req;
        texts_req.conversation_id = "c-x";
        texts_req.seqs = {1u};
        with_ok(dispatch_declared<::chat_ui::Get_message_texts_to_show_response>(
                    fn_dispatch, fn_free, inst, "get_message_texts_to_show", texts_req, false, true),
                [](const auto& ok) { CHECK(ok.texts.empty()); });
        texts_req.seqs.clear();  // out of bounds: a declared failure
        CHECK(get_failure(dispatch_declared<::chat_ui::Get_message_texts_to_show_response>(
                              fn_dispatch, fn_free, inst, "get_message_texts_to_show", texts_req, false, true))
                  .code == "invalid-argument");

        ::chat_ui::Get_conversation_texts_to_show_request ctexts_req;
        ctexts_req.conversation_ids = {"c-x"};
        with_ok(dispatch_declared<::chat_ui::Get_conversation_texts_to_show_response>(
                    fn_dispatch, fn_free, inst, "get_conversation_texts_to_show", ctexts_req, false, true),
                [](const auto& ok) { CHECK(ok.conversations.empty()); });

        ::chat_ui::Create_conversation_request dm_req;
        dm_req.peer_address = "0x1234";
        CHECK(get_failure(dispatch_declared<::chat_ui::Create_conversation_response>(
                              fn_dispatch, fn_free, inst, "create_conversation", dm_req))
                  .code == "not-online");

        ::chat_ui::Create_group_conversation_as_typed_request grp_req;
        grp_req.name = "Group";
        CHECK(get_failure(dispatch_declared<::chat_ui::Create_group_conversation_as_typed_response>(
                              fn_dispatch, fn_free, inst, "create_group_conversation_as_typed", grp_req, true))
                  .code == "not-online");

        ::chat_ui::Add_group_members_request add_req;
        add_req.conversation_id = "c-x";
        add_req.peer_addresses = {"0x1"};
        CHECK(get_failure(dispatch_declared<::chat_ui::Add_group_members_response>(
                              fn_dispatch, fn_free, inst, "add_group_members", add_req))
                  .code == "not-online");

        ::chat_ui::Send_message_as_typed_request send_req;
        send_req.conversation_id = "c-x";
        send_req.content = "hello";
        CHECK(get_failure(dispatch_declared<::chat_ui::Send_message_as_typed_response>(
                              fn_dispatch, fn_free, inst, "send_message_as_typed", send_req, true))
                  .code == "not-online");

        ::chat_ui::Select_conversation_request sel_req;
        sel_req.conversation_id = "c-x";
        with_ok(dispatch_declared<::chat_ui::Select_conversation_response>(fn_dispatch, fn_free, inst,
                                                                           "select_conversation", sel_req),
                [](const auto& ok) { CHECK(ok.selected); });

        ::chat_ui::Save_my_account_name_request name_req;
        name_req.name = "Raya";
        with_ok(dispatch_declared<::chat_ui::Save_my_account_name_response>(fn_dispatch, fn_free, inst,
                                                                            "save_my_account_name", name_req),
                [](const auto& ok) { CHECK(!ok.saved); });

        (void)dispatch_declared<::chat_ui::Refresh_members_response>(fn_dispatch, fn_free, inst, "refresh_members",
                                                                     ::chat_ui::Refresh_members_request{});
        (void)dispatch_declared<::chat_ui::Refresh_session_logs_response>(
            fn_dispatch, fn_free, inst, "refresh_session_logs", ::chat_ui::Refresh_session_logs_request{});
        with_ok(dispatch_declared<::chat_ui::Refresh_debug_data_response>(fn_dispatch, fn_free, inst,
                                                                          "refresh_debug_data",
                                                                          ::chat_ui::Refresh_debug_data_request{}),
                [](const auto& ok) { CHECK(!ok.loaded); });

        ::chat_ui::Set_debug_data_shown_request dbg_req;
        dbg_req.shown = true;
        CHECK(dispatch_declared<::chat_ui::Set_debug_data_shown_response>(fn_dispatch, fn_free, inst,
                                                                          "set_debug_data_shown", dbg_req)
                  .shown);

        ::chat_ui::Set_conversation_nickname_as_typed_request nick_req;
        nick_req.conversation_id = "c-x";
        nick_req.nickname = "Nick";
        CHECK(get_failure(dispatch_declared<::chat_ui::Set_conversation_nickname_as_typed_response>(
                              fn_dispatch, fn_free, inst, "set_conversation_nickname_as_typed", nick_req, true))
                  .code == "not-ready");

        ::chat_ui::Delete_conversation_request del_req;
        del_req.conversation_id = "c-x";
        CHECK(get_failure(dispatch_declared<::chat_ui::Delete_conversation_response>(
                              fn_dispatch, fn_free, inst, "delete_conversation", del_req))
                  .code == "not-ready");
    }

    // [§4 check 6] The retry stays backed off: four refusals take at least 250 + 500 + 1000 ms.
    for (int waited = 0; waited < 10000 && CabiHarness::refused() < 4u; waited += 5) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    {
        std::lock_guard<std::mutex> lock(CabiHarness::mu);
        CHECK(CabiHarness::refusals.size() >= 4u);
        const auto& t = CabiHarness::refusals;
        CHECK(t[1] - t[0] >= std::chrono::milliseconds(200));
        CHECK(t[2] - t[1] >= std::chrono::milliseconds(400));
        CHECK(t[3] - t[2] >= std::chrono::milliseconds(800));
    }

    // The reason the start waits reaches the error log once, from the worker; the view state says
    // the set_debug_data_shown change.
    {
        std::lock_guard<std::mutex> lock(CabiHarness::mu);
        int reported = 0;
        bool shown_published = false;
        for (const auto& [id, bytes] : CabiHarness::published_events) {
            if (id == "chat_ui.error_event") {
                auto ev = ::logos::sdk::decode<::chat_ui::Error_event>(bytes);
                CHECK(ev.has_value());
                if (ev->message.starts_with("Could not reach the chat module: ")) ++reported;
            } else if (id == "chat_ui.view_state_changed_event") {
                auto ev = ::logos::sdk::decode<::chat_ui::View_state_changed_event>(bytes);
                CHECK(ev.has_value());
                if (ev->debug_data_shown == std::optional<bool>(true)) shown_published = true;
            }
        }
        CHECK(reported == 1);
        CHECK(shown_published);
    }

    // [§4 check 4] `_destroy` while the worker waits about 2 s to ask again: the wait is woken, not
    // slept out. [IMPL] 1 s, under the 2 s bound and under the wait it must not sleep out.
    const auto t1 = std::chrono::steady_clock::now();
    fn_destroy(inst);
    CHECK(std::chrono::steady_clock::now() - t1 < std::chrono::seconds(1));

    // [§4 check 5] Nothing inside the Runtime, and no later request (within the time watched).
    CHECK(CabiHarness::inside.load() == 0);
    CabiHarness::destroyed = true;
    const std::size_t refused_at_destroy = CabiHarness::refused();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(CabiHarness::after_destroy.load() == 0);
    CHECK(CabiHarness::refused() == refused_at_destroy);
    {
        std::lock_guard<std::mutex> lock(CabiHarness::mu);
        for (const auto& u : CabiHarness::unexpected) std::cerr << "Runtime Control reached: " << u << "\n";
        CHECK(CabiHarness::unexpected.empty());
    }
    dlclose(handle);
}

void test_c_abi_dlopen_contract(const char* lib_path) {
    std::cout << "[5/5] Testing the C ABI on " << lib_path
              << " while chat_module's route is refused NOT_READY, then NOT_AUTHORISED...\n";
    run_cabi_with_refusal(lib_path, LOGOS_ERR_NOT_READY);
    run_cabi_with_refusal(lib_path, LOGOS_ERR_NOT_AUTHORISED);
}

}  // namespace

int main(int argc, char** argv) {
    test_identity_time_namebook_errorlog();
    test_engine_start_lists_and_texts();
    test_engine_start_without_chat_module();
    test_chat_module_contract_root_nonzero();
    if (argc >= 2) {
        test_c_abi_dlopen_contract(argv[1]);
    }
    std::cout << "CHAT_UI_BACKEND_TESTS_OK (" << g_checks.load() << " checks passed)\n";
    return 0;
}
