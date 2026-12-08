// Comprehensive C++20 unit + C ABI contract test suite for `chat_ui_backend`
// (`logos-chat-ui` on `logos-core-nim` / `logos-sdk-cpp` / `CborListSource`).

#include "chat_client_iface.hpp"
#include "chat_module_client.hpp"
#include "chat_ui_backend.hpp"
#include "chat_ui_engine.hpp"
#include "chat_utils.hpp"

#include <logos/sdk/abi.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>

#include <dlfcn.h>

#include <atomic>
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
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace {

int g_checks = 0;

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

class MockChatClient final : public chat_ui_backend::IChatClient {
public:
    using Unit = chat_ui_backend::Unit;
    template <class T>
    using R = chat_ui_backend::ClientResult<T>;

    mutable std::mutex mu;
    chat_ui_backend::ChatEventSink sink;

    bool init_should_fail = false;
    bool send_should_fail = false;
    bool set_name_should_fail = false;
    int init_calls = 0;
    int list_convo_calls = 0;
    std::string last_preset;
    std::string my_address = "0xABCDEF1234567890abcdef";
    std::string log_path;
    chat_ui_backend::ChatStatusInfo current_status{0u, "online", "", false};
    std::unordered_map<std::string, std::string> display_names;
    std::vector<chat_ui_backend::ChatConversationInfo> conversations;
    std::unordered_map<std::string, std::vector<chat_ui_backend::ChatMessageInfo>> messages_by_convo;
    std::unordered_map<std::string, std::vector<chat_ui_backend::ChatGroupMemberInfo>> members_by_convo;
    std::unordered_map<std::string, std::string> debug_json_by_convo;

    void set_event_sink(chat_ui_backend::ChatEventSink s) override {
        std::lock_guard<std::mutex> lock(mu);
        sink = std::move(s);
    }

    R<Unit> init(const std::optional<std::string>& delivery_preset,
                 const std::optional<std::string>&) override {
        std::lock_guard<std::mutex> lock(mu);
        ++init_calls;
        last_preset = delivery_preset.value_or("");
        if (init_should_fail) return R<Unit>::failure("delivery-error", "boot failed");
        return R<Unit>::success(Unit{});
    }

    R<Unit> shutdown() override { return R<Unit>::success(Unit{}); }

    R<std::string> get_log_path() override {
        std::lock_guard<std::mutex> lock(mu);
        return R<std::string>::success(log_path);
    }

    R<bool> health() override { return R<bool>::success(true); }

    R<std::string> get_address() override {
        std::lock_guard<std::mutex> lock(mu);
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
        c.name = name;
        c.description = desc;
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

    R<std::vector<chat_ui_backend::ChatConversationInfo>> list_conversations() override {
        std::lock_guard<std::mutex> lock(mu);
        ++list_convo_calls;
        return R<std::vector<chat_ui_backend::ChatConversationInfo>>::success(conversations);
    }

    R<std::vector<chat_ui_backend::ChatMessageInfo>> get_messages(const std::string& convo_id) override {
        std::lock_guard<std::mutex> lock(mu);
        auto it = messages_by_convo.find(convo_id);
        if (it == messages_by_convo.end()) return R<std::vector<chat_ui_backend::ChatMessageInfo>>::success({});
        return R<std::vector<chat_ui_backend::ChatMessageInfo>>::success(it->second);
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

    R<Unit> send_message(const std::string&, const std::string&) override {
        std::lock_guard<std::mutex> lock(mu);
        if (send_should_fail) return R<Unit>::failure("delivery-error", "peer unreachable");
        return R<Unit>::success(Unit{});
    }

    R<Unit> set_conversation_nickname(const std::string& convo_id, const std::string& nickname) override {
        std::lock_guard<std::mutex> lock(mu);
        for (auto& c : conversations) {
            if (c.convo_id == convo_id) {
                c.nickname = nickname;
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
        return R<chat_ui_backend::ChatStatusInfo>::success(current_status);
    }
};

void test_identity_time_namebook_errorlog() {
    using namespace chat_ui_backend;
    std::cout << "[1/4] Testing Identity, TimeFormat, NameBook, ErrorLog, SessionLogFiles, DebugData...\n";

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

void test_engine_lifecycle_models_and_events() {
    using namespace chat_ui_backend;
    std::cout << "[2/4] Testing ChatUiEngine lifecycle, CborListSource models, sorting, grouping, and events...\n";

    auto mock = std::make_shared<MockChatClient>();
    constexpr std::int64_t now = 1700050000000LL;
    constexpr std::int64_t day = 86400000LL;

    // Seed mock with 3 conversations: 1 history_only (even with newer timestamp!), 2 active
    ChatConversationInfo c_hist;
    c_hist.convo_id = "c-hist";
    c_hist.kind = "direct";
    c_hist.peer = "0xHIST00001111";
    c_hist.last_activity_ms = static_cast<std::uint64_t>(now);
    c_hist.history_only = true;
    c_hist.preview = "Old session msg";

    ChatConversationInfo c_dm;
    c_dm.convo_id = "c-dm";
    c_dm.kind = "direct";
    c_dm.peer = "0xBOB123456789";
    c_dm.protocol = "DirectV1";
    c_dm.last_activity_ms = static_cast<std::uint64_t>(now - 5000);
    c_dm.preview = "Hey\nthere";

    ChatConversationInfo c_grp;
    c_grp.convo_id = "c-grp";
    c_grp.kind = "group";
    c_grp.name = "Core Team";
    c_grp.description = "Protocol chat";
    c_grp.protocol = "GroupV3";
    c_grp.last_activity_ms = static_cast<std::uint64_t>(now - 1000);
    c_grp.preview = "Welcome";

    mock->conversations = {c_hist, c_dm, c_grp};
    mock->display_names[mock->my_address] = "Alice";
    mock->display_names["0xBOB123456789"] = "Bob";

    mock->messages_by_convo["c-grp"] = {
        {false, "Yesterday msg", static_cast<std::uint64_t>(now - day), "0xBOB123456789", "m0", false},
        {false, "First today", static_cast<std::uint64_t>(now - 20000), "0xBOB123456789", "m1", false},
        {false, "Second today same sender", static_cast<std::uint64_t>(now - 10000), "0xBOB123456789", "m2", false},
        {true, "My reply", static_cast<std::uint64_t>(now - 5000), std::nullopt, "m3", false},
    };
    mock->members_by_convo["c-grp"] = {
        {mock->my_address, false},
        {"0xBOB123456789", false},
        {"0xCHARLIE99999", true},
    };
    mock->debug_json_by_convo["c-grp"] =
        R"({"epoch":7,"epoch_fingerprint":"cafebabe","members":[{"account":"0xABCDEF1234567890abcdef","signer":"me","sync":"synced","epoch":7,"epoch_fingerprint":"cafebabe"}]})";

    std::vector<std::string> convo_delta_ids;
    std::vector<std::string> msg_delta_ids;
    std::vector<std::string> member_delta_ids;
    std::vector<std::string> error_msgs;
    std::vector<std::pair<std::string, std::string>> send_failures;
    int name_saved_events = 0;
    int state_changes = 0;

    EngineCallbacks cb;
    cb.on_view_state_changed = [&](const ::chat_ui::View_state_changed_event&) { ++state_changes; };
    cb.on_error = [&](const ::chat_ui::Error_event& e) { error_msgs.push_back(e.message); };
    cb.on_send_failed = [&](const ::chat_ui::Send_failed_event& e) {
        send_failures.emplace_back(e.conversation_id, e.content);
    };
    cb.on_my_account_name_saved = [&](const ::chat_ui::My_account_name_saved_event&) { ++name_saved_events; };
    cb.on_conversations_delta = [&](std::string_view id, std::span<const std::uint8_t>) -> ::logos::sdk::Result<void> {
        convo_delta_ids.emplace_back(id);
        return {};
    };
    cb.on_messages_delta = [&](std::string_view id, std::span<const std::uint8_t>) -> ::logos::sdk::Result<void> {
        msg_delta_ids.emplace_back(id);
        return {};
    };
    cb.on_members_delta = [&](std::string_view id, std::span<const std::uint8_t>) -> ::logos::sdk::Result<void> {
        member_delta_ids.emplace_back(id);
        return {};
    };

    ChatUiEngine engine(mock, cb, [] { return now; });

    // Initial state is Stopped
    CHECK(engine.get_view_state().chat_status == kStatusStopped);

    // Creating a DM while Stopped fails cleanly and records error
    {
        ::chat_ui::Create_conversation_request req;
        req.peer_address = "0x1234";
        auto res = engine.create_conversation(req);
        CHECK(!is_ok_resp(res));
        CHECK(!error_msgs.empty());
    }

    // init_chat succeeds, loads address, names, conversations, and online status
    {
        ::chat_ui::Init_chat_request req;
        req.delivery_preset = "logos.test";
        auto res = engine.init_chat(req);
        with_ok(res, [](const auto& ok) {
            CHECK(ok.initialized);
            CHECK(ok.chat_status == kStatusOnline);
        });
        engine.drain_async_tasks();
    }

    const auto st = engine.get_view_state();
    CHECK(st.chat_status == kStatusOnline);
    CHECK(st.my_address == mock->my_address);
    CHECK(st.my_label == "0xABCDEF");
    CHECK(st.my_initials == "0x");
    CHECK(st.my_account_name == "Alice");
    CHECK(state_changes > 0);

    // Conversations sorted: active newest-first (c-grp, c-dm), then history_only (c-hist)
    {
        const auto csnap = engine.conversations_snapshot({});
        CHECK(csnap.total == 3u);
        CHECK(csnap.rows[0].conversation_id == "c-grp");
        CHECK(csnap.rows[0].display_name == "Core Team");
        CHECK(csnap.rows[0].is_group);
        CHECK(!csnap.rows[0].history_only);
        CHECK(csnap.rows[1].conversation_id == "c-dm");
        CHECK(csnap.rows[1].display_name == "Bob");  // resolved from NameBook!
        CHECK(csnap.rows[1].preview == "Hey there");  // simplified!
        CHECK(csnap.rows[2].conversation_id == "c-hist");
        CHECK(csnap.rows[2].history_only);
        CHECK(!convo_delta_ids.empty());
        CHECK(convo_delta_ids.back() == "chat_ui.conversations_delta_event");
    }

    // Select group conversation -> loads messages newest-first with day separators & grouping + members
    {
        ::chat_ui::Select_conversation_request req;
        req.conversation_id = "c-grp";
        with_ok(engine.select_conversation(req), [](const auto& ok) { CHECK(ok.selected); });
        engine.drain_async_tasks();

        const auto vs = engine.get_view_state();
        CHECK(vs.current_conversation_id == "c-grp");
        CHECK(vs.loaded_conversation_id == "c-grp");
        CHECK(vs.current_is_group);
        CHECK(vs.current_display_name == "Core Team");
        CHECK(vs.current_protocol == "GroupV3");
        CHECK(vs.num_members == 2u);
        CHECK(vs.num_pending_members == 1u);

        const auto msnap = engine.messages_snapshot({});
        CHECK(msnap.total == 4u);
        // Row 0 = newest ("My reply"), Row 1 = "Second today same sender", Row 2 = "First today", Row 3 = "Yesterday msg"
        CHECK(msnap.rows[0].content == "My reply");
        CHECK(msnap.rows[0].is_me);
        CHECK(msnap.rows[0].sender == "Me");
        CHECK(!msnap.rows[0].same_sender_as_previous);
        CHECK(!msnap.rows[0].show_day_separator);

        CHECK(msnap.rows[1].content == "Second today same sender");
        CHECK(msnap.rows[1].same_sender_as_previous);
        CHECK(!msnap.rows[1].show_day_separator);
        CHECK(msnap.rows[1].sender_name == "Bob");

        CHECK(msnap.rows[2].content == "First today");
        CHECK(!msnap.rows[2].same_sender_as_previous);  // broken by day boundary!
        CHECK(msnap.rows[2].show_day_separator);
        CHECK(msnap.rows[2].day_label == "Today");

        CHECK(msnap.rows[3].content == "Yesterday msg");
        CHECK(msnap.rows[3].show_day_separator);
        CHECK(msnap.rows[3].day_label == "Yesterday");

        const auto rsnap = engine.members_snapshot({});
        CHECK(rsnap.total == 3u);
        CHECK(rsnap.rows[0].is_self && !rsnap.rows[0].pending && rsnap.rows[0].account_name == "Alice");
        CHECK(!rsnap.rows[1].is_self && !rsnap.rows[1].pending && rsnap.rows[1].account_name == "Bob");
        CHECK(rsnap.rows[2].pending);
        CHECK(!msg_delta_ids.empty());
        CHECK(!member_delta_ids.empty());
    }

    // Live message_sent + message_delivered + duplicate suppression
    {
        engine.on_message_sent({"c-grp", "Hello group!", static_cast<std::uint64_t>(now), "m4"});
        engine.on_message_sent({"c-grp", "Hello group!", static_cast<std::uint64_t>(now), "m4"});  // dup dropped
        CHECK(engine.messages_snapshot({}).total == 5u);
        CHECK(!engine.messages_snapshot({}).rows[0].delivered);

        engine.on_message_delivered({"c-grp", "m4"});
        CHECK(engine.messages_snapshot({}).rows[0].delivered);
    }

    // Background message increments unread; incoming invite dedups first message
    {
        engine.on_message_received({"c-dm", "Ping 1", static_cast<std::uint64_t>(now + 1000), "0xBOB123456789"});
        const auto csnap = engine.conversations_snapshot({});
        // c-dm is now newest active conversation!
        CHECK(csnap.rows[0].conversation_id == "c-dm");
        CHECK(csnap.rows[0].unread_total == 1u);

        // Incoming invite marks unread=1, and its first message keeps unread=1
        engine.on_conversation_created({"c-inv", false, "0xNEW", "group", "Invited Group", ""});
        {
            const auto s = engine.conversations_snapshot({});
            bool found = false;
            for (const auto& r : s.rows) {
                if (r.conversation_id == "c-inv") {
                    CHECK(r.unread_total == 1u);
                    found = true;
                }
            }
            CHECK(found);
        }
        engine.on_message_received({"c-inv", "Welcome!", static_cast<std::uint64_t>(now + 2000), "0xNEW"});
        {
            const auto s = engine.conversations_snapshot({});
            for (const auto& r : s.rows) {
                if (r.conversation_id == "c-inv") CHECK(r.unread_total == 1u);
            }
        }
        engine.on_message_received({"c-inv", "Second!", static_cast<std::uint64_t>(now + 3000), "0xNEW"});
        {
            const auto s = engine.conversations_snapshot({});
            for (const auto& r : s.rows) {
                if (r.conversation_id == "c-inv") CHECK(r.unread_total == 2u);
            }
        }
        engine.drain_async_tasks();
    }

    // send_message failure emits send_failed_event
    {
        mock->send_should_fail = true;
        ::chat_ui::Send_message_request req;
        req.conversation_id = "c-grp";
        req.content = "Retry me";
        auto res = engine.send_message(req);
        CHECK(!is_ok_resp(res));
        CHECK(get_failure(res).code == "delivery-error");
        CHECK(send_failures.size() == 1u);
        CHECK(send_failures[0].first == "c-grp" && send_failures[0].second == "Retry me");
        mock->send_should_fail = false;
    }

    // save_my_account_name success + failure + display_name_changed propagation
    {
        ::chat_ui::Save_my_account_name_request req;
        req.name = "Alice Prime";
        with_ok(engine.save_my_account_name(req), [](const auto& ok) { CHECK(ok.saved); });
        CHECK(name_saved_events == 1);
        engine.on_display_name_changed({mock->my_address, "Alice Prime"});
        CHECK(engine.get_view_state().my_account_name == "Alice Prime");

        mock->set_name_should_fail = true;
        req.name = "BadName";
        auto fail_res = engine.save_my_account_name(req);
        CHECK(!is_ok_resp(fail_res));
        CHECK(engine.get_view_state().my_account_name_problem == "name rejected");
        mock->set_name_should_fail = false;
    }

    // set_debug_data_shown triggers debug data load
    {
        ::chat_ui::Set_debug_data_shown_request req;
        req.shown = true;
        auto res = engine.set_debug_data_shown(req);
        CHECK(res.shown);
        const auto dbg = engine.get_view_state().debug_data_json;
        CHECK(dbg.find("\"epoch\":7") != std::string::npos);
        CHECK(dbg.find("\"epochFingerprint\":\"cafebabe\"") != std::string::npos);
    }

    // set_conversation_nickname & delete_conversation
    {
        ::chat_ui::Set_conversation_nickname_request nick_req;
        nick_req.conversation_id = "c-grp";
        nick_req.nickname = "Renamed Team";
        with_ok(engine.set_conversation_nickname(nick_req), [](const auto& ok) { CHECK(ok.updated); });
        CHECK(engine.get_view_state().current_display_name == "Renamed Team");

        ::chat_ui::Delete_conversation_request del_req;
        del_req.conversation_id = "c-grp";
        with_ok(engine.delete_conversation(del_req), [](const auto& ok) { CHECK(ok.deleted); });
        engine.on_conversation_deleted("c-grp");
        CHECK(engine.get_view_state().current_conversation_id.empty());
        CHECK(engine.messages_snapshot({}).total == 0u);
        CHECK(engine.members_snapshot({}).total == 0u);
        CHECK(engine.get_view_state().debug_data_json.empty());
    }

    // Reconnect (Offline -> Online) triggers rehydrate
    {
        const int before = mock->list_convo_calls;
        engine.on_delivery_state_changed({"offline", "", false});
        CHECK(engine.get_view_state().chat_status == kStatusOffline);
        engine.on_delivery_state_changed({"online", "", true});
        engine.drain_async_tasks();
        CHECK(engine.get_view_state().chat_status == kStatusOnline);
        CHECK(engine.get_view_state().delivery_adopted);
        CHECK(mock->list_convo_calls > before);
    }

    engine.shutdown();
}

void test_chat_module_contract_root_nonzero() {
    std::cout << "[3/4] Testing frozen chat_module v1 contract document root...\n";
    const auto& root = ::logos::sdk::gen::doc_chat::document.root;
    bool any_nonzero = false;
    for (std::uint8_t b : root) {
        if (b != 0) any_nonzero = true;
    }
    CHECK(any_nonzero);
}

struct CabiHarness {
    static inline std::vector<std::pair<std::string, std::vector<std::uint8_t>>> published_events;

    static logos_result_t stub_call(const logos_runtime_control_binding_t*, const char*,
                                    const std::uint8_t*, std::size_t, std::uint8_t**, std::size_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static void stub_release_resp(const logos_runtime_control_binding_t*, std::uint8_t*, std::size_t) {}
    static logos_result_t stub_sub(const logos_runtime_control_binding_t*, const char*,
                                   logos_event_handler_t, void*, logos_subscription_id_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_unsub(const logos_runtime_control_binding_t*, logos_subscription_id_t) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static logos_result_t stub_mat(const logos_runtime_control_binding_t*, const char*,
                                   const std::uint8_t[32], const std::uint8_t*, std::size_t,
                                   logos_route_handle_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_conn(const logos_runtime_control_binding_t*, const std::uint8_t*, std::size_t,
                                    const std::uint8_t[32], logos_runtime_control_binding_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static void stub_rel(logos_runtime_control_binding_t*) {}
    static logos_result_t stub_prep(const logos_runtime_control_binding_t*, const char*,
                                    const std::uint8_t*, std::size_t,
                                    const logos_async_options_t*, const logos_async_callbacks_t*,
                                    logos_async_call_t*) {
        return logos_result_t{LOGOS_ERR_NOT_READY, nullptr, nullptr, 0};
    }
    static logos_result_t stub_obs(const logos_runtime_control_binding_t*,
                                   logos_subscription_end_handler_t, void*) {
        return logos_result_t{LOGOS_OK, nullptr, nullptr, 0};
    }
    static logos_result_t stub_caller(const logos_invocation_context_t*, logos_caller_view_t* out) {
        static const char kRt[] = "test-rt";
        static const char kMod[] = "basecamp_bridge";
        out->kind = LOGOS_CALLER_MODULE;
        out->runtime_instance_id = logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kRt), sizeof(kRt) - 1u};
        out->module_instance_id = logos_utf8_view_t{reinterpret_cast<const std::uint8_t*>(kMod), sizeof(kMod) - 1u};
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
        published_events.emplace_back(std::string(ev_id), std::vector<std::uint8_t>(data, data + len));
        return LOGOS_OK;
    }
};

void test_c_abi_dlopen_contract(const char* lib_path) {
    std::cout << "[4/4] Testing C ABI dlopen lifecycle & CBOR dispatch on " << lib_path << "...\n";
    CabiHarness::published_events.clear();
    void* handle = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::cerr << "dlopen failed: " << dlerror() << "\n";
        std::abort();
    }

    using InitFn = logos_result_t (*)(const logos_module_init_input_t*, void**);
    using DispatchFn = logos_result_t (*)(void*, const char*, const std::uint8_t*, std::size_t,
                                          std::uint8_t**, std::size_t*);
    using FreeFn = void (*)(void*, std::uint8_t*);
    using DestroyFn = void (*)(void*);

    auto fn_init = reinterpret_cast<InitFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_init"));
    auto fn_dispatch = reinterpret_cast<DispatchFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_dispatch"));
    auto fn_free = reinterpret_cast<FreeFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_free"));
    auto fn_destroy = reinterpret_cast<DestroyFn>(dlsym(handle, "logos_chat_ui_backend_MODULE_destroy"));
    CHECK(fn_init && fn_dispatch && fn_free && fn_destroy);

    logos_runtime_control_vtable_t rc_vt{};
    rc_vt.abi_version = ::logos::sdk::kRuntimeControlVtableAbiVersion;
    rc_vt.struct_size = sizeof(rc_vt);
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

    void* inst = nullptr;
    logos_result_t ir = fn_init(&init_in, &inst);
    CHECK(ir.code == LOGOS_OK && inst != nullptr);

    const std::uint8_t empty_map[] = {0xa0};

    // 1. get_view_state
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        logos_result_t cr = fn_dispatch(inst, "get_view_state", empty_map, sizeof(empty_map), &out_ptr, &out_len);
        CHECK(cr.code == LOGOS_OK && out_ptr != nullptr && out_len > 0);
        auto dec = ::logos::sdk::decode<::chat_ui::Get_view_state_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value());
        CHECK(dec->chat_status == chat_ui_backend::kStatusStopped);
        CHECK(dec->delivery_preset == "logos.test");
        fn_free(inst, out_ptr);
    }

    // 2. All three list model snapshots
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "conversations_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code ==
              LOGOS_OK);
        auto dec = ::logos::sdk::decode<::chat_ui::Conversations_snapshot_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value() && dec->total == 0u);
        fn_free(inst, out_ptr);
    }
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "messages_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code ==
              LOGOS_OK);
        auto dec = ::logos::sdk::decode<::chat_ui::Messages_snapshot_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value() && dec->total == 0u);
        fn_free(inst, out_ptr);
    }
    {
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "members_snapshot", empty_map, sizeof(empty_map), &out_ptr, &out_len).code ==
              LOGOS_OK);
        auto dec = ::logos::sdk::decode<::chat_ui::Members_snapshot_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value() && dec->total == 0u);
        fn_free(inst, out_ptr);
    }

    // 3. set_debug_data_shown publishes view_state_changed_event
    {
        ::chat_ui::Set_debug_data_shown_request req;
        req.shown = true;
        auto enc = ::logos::sdk::encode(req);
        CHECK(enc.has_value());
        std::uint8_t* out_ptr = nullptr;
        std::size_t out_len = 0;
        CHECK(fn_dispatch(inst, "set_debug_data_shown", enc->data(), enc->size(), &out_ptr, &out_len).code ==
              LOGOS_OK);
        auto dec = ::logos::sdk::decode<::chat_ui::Set_debug_data_shown_response>(std::span(out_ptr, out_len));
        CHECK(dec.has_value() && dec->shown);
        fn_free(inst, out_ptr);
        CHECK(!CabiHarness::published_events.empty());
        CHECK(CabiHarness::published_events.back().first == "chat_ui.view_state_changed_event");
    }

    fn_destroy(inst);
    dlclose(handle);
}

}  // namespace

int main(int argc, char** argv) {
    test_identity_time_namebook_errorlog();
    test_engine_lifecycle_models_and_events();
    test_chat_module_contract_root_nonzero();
    if (argc >= 2) {
        test_c_abi_dlopen_contract(argv[1]);
    }
    std::cout << "CHAT_UI_BACKEND_TESTS_OK (" << g_checks << " checks passed)\n";
    return 0;
}
