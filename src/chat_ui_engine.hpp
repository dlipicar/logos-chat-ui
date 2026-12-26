#ifndef LOGOS_CHAT_UI_ENGINE_HPP
#define LOGOS_CHAT_UI_ENGINE_HPP

#include "chat_client_iface.hpp"
#include "chat_ui_backend.hpp"
#include "chat_utils.hpp"

#include <logos/view/cbor_list_source.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace chat_ui_backend {

inline constexpr std::uint32_t kStatusStopped = 0u;
inline constexpr std::uint32_t kStatusInitialising = 1u;
inline constexpr std::uint32_t kStatusOnline = 2u;
inline constexpr std::uint32_t kStatusError = 3u;
inline constexpr std::uint32_t kStatusOffline = 4u;

struct EngineCallbacks {
    std::function<void(const ::chat_ui::View_state_changed_event&)> on_view_state_changed;
    std::function<void(const ::chat_ui::Send_failed_event&)> on_send_failed;
    std::function<void(const ::chat_ui::Error_event&)> on_error;
    std::function<void(const ::chat_ui::My_account_name_saved_event&)> on_my_account_name_saved;
    logos::view::CborListSource<::chat_ui::Conversation_row>::RawPublishFn on_conversations_delta;
    logos::view::CborListSource<::chat_ui::Message_row>::RawPublishFn on_messages_delta;
    logos::view::CborListSource<::chat_ui::Member_row>::RawPublishFn on_members_delta;
};

class ChatUiEngine {
public:
    explicit ChatUiEngine(std::shared_ptr<IChatClient> client,
                          EngineCallbacks callbacks = {},
                          std::function<std::int64_t()> clock_fn = {});
    ~ChatUiEngine();

    ChatUiEngine(const ChatUiEngine&) = delete;
    ChatUiEngine& operator=(const ChatUiEngine&) = delete;

    // Starts following chat_module [G1035]: the module's `_init` calls it. It returns at once; the
    // worker reads chat_module's status, then its address and conversations, and asks again until
    // chat_module answers. Before it, chat_status is stopped; after it, initialising until the
    // first status read.
    void start();

    // Stops the background async worker cleanly and drops the lists, wiping their texts
    // [G1035; Fable A4] (idempotent).
    void shutdown() noexcept;

    // Waits until all currently queued async tasks finish, and a start attempt that is due (useful
    // in tests). A start attempt waiting out its back-off is not waited for.
    void drain_async_tasks();

    // View state & reactive list snapshots
    ::chat_ui::Get_view_state_response get_view_state() const;
    ::chat_ui::Conversations_snapshot_response conversations_snapshot(
        const ::chat_ui::Conversations_snapshot_request& req) const;
    ::chat_ui::Messages_snapshot_response messages_snapshot(
        const ::chat_ui::Messages_snapshot_request& req) const;
    ::chat_ui::Members_snapshot_response members_snapshot(
        const ::chat_ui::Members_snapshot_request& req) const;

    // Marked texts to show, answered from the lists in memory [G1035; Fable A5]
    ::chat_ui::Get_message_texts_to_show_response get_message_texts_to_show(
        const ::chat_ui::Get_message_texts_to_show_request& req) const;
    ::chat_ui::Get_conversation_texts_to_show_response get_conversation_texts_to_show(
        const ::chat_ui::Get_conversation_texts_to_show_request& req) const;

    // Actions
    ::chat_ui::Create_conversation_response create_conversation(
        const ::chat_ui::Create_conversation_request& req);
    ::chat_ui::Create_group_conversation_as_typed_response create_group_conversation_as_typed(
        const ::chat_ui::Create_group_conversation_as_typed_request& req);
    ::chat_ui::Add_group_members_response add_group_members(
        const ::chat_ui::Add_group_members_request& req);
    ::chat_ui::Send_message_as_typed_response send_message_as_typed(
        const ::chat_ui::Send_message_as_typed_request& req);
    ::chat_ui::Select_conversation_response select_conversation(
        const ::chat_ui::Select_conversation_request& req);
    ::chat_ui::Save_my_account_name_response save_my_account_name(
        const ::chat_ui::Save_my_account_name_request& req);
    ::chat_ui::Refresh_members_response refresh_members();
    ::chat_ui::Refresh_session_logs_response refresh_session_logs();
    ::chat_ui::Refresh_debug_data_response refresh_debug_data();
    ::chat_ui::Set_debug_data_shown_response set_debug_data_shown(
        const ::chat_ui::Set_debug_data_shown_request& req);
    ::chat_ui::Set_conversation_nickname_as_typed_response set_conversation_nickname_as_typed(
        const ::chat_ui::Set_conversation_nickname_as_typed_request& req);
    ::chat_ui::Delete_conversation_response delete_conversation(
        const ::chat_ui::Delete_conversation_request& req);

    // Event handlers (wired to IChatClient::set_event_sink; also callable in tests)
    void on_message_received(const ChatMessageReceivedEv& ev);
    void on_message_sent(const ChatMessageSentEv& ev);
    void on_message_delivered(const ChatMessageDeliveredEv& ev);
    void on_conversation_created(const ChatConversationCreatedEv& ev);
    void on_conversation_updated(const std::string& convo_id);
    void on_members_changed(const std::string& convo_id);
    void on_conversation_deleted(const std::string& convo_id);
    void on_delivery_state_changed(const ChatDeliveryStateChangedEv& ev);
    void on_display_name_changed(const ChatDisplayNameChangedEv& ev);

private:
    // The texts are `SensitiveText`s: wiped when a record is dropped (a list reloaded, a thread
    // switched, a conversation deleted, the engine shut down) or moved [G1035; Fable A4].
    struct ConversationRecord {
        std::string conversation_id;
        SensitiveText nickname;     // The person's own label for it; empty when none
        SensitiveText name;         // A group's name; empty for a direct conversation
        SensitiveText description;  // A group's description
        SensitiveText preview;      // Cut from the last message's text in memory
        std::uint64_t texts_revision = 0u;  // [Fable A2] raised when one of the texts changes
        std::int64_t last_activity_ms = 0;
        std::uint32_t unread_total = 0u;
        bool is_group = false;
        bool history_only = false;
        bool unread_for_invite = false;
        std::string protocol;
        std::string peer;
    };

    struct MessageRecord {
        std::uint64_t seq = 0u;  // chat_module's chat.db id [G1035]
        std::string sender;      // Raw sender address (empty if is_me or unnamed)
        SensitiveText content;
        std::int64_t timestamp_ms = 0;
        bool is_me = false;
        bool delivered = false;
    };

    struct MemberRecord {
        std::string address;
        bool is_self = false;
        bool pending = false;
    };

    std::int64_t now_ms() const;
    bool delivery_running_locked() const noexcept;

    void enqueue_async(std::function<void()> task);
    void worker_loop();

    // Start-up [G1035] (worker thread)
    void schedule_start(std::chrono::milliseconds delay);
    void start_attempt();
    void note_start_problem(const std::string& problem);

    // After the start (worker thread): the route is kept while nothing else happens, and what a gap in the events may
    // have hidden is read again.
    void keep_route();
    void read_again();
    void read_lists_again();

    void emit_state_change(const ::chat_ui::View_state_changed_event& ev) const;
    void report_error(const std::string& message);
    void report_failure(const std::string& action, const std::string& reason);
    // Sets chat_status from chat_module's delivery state; false for a state it does not know.
    bool apply_delivery_state(const ChatDeliveryStateChangedEv& ev, bool& became_online);
    void rehydrate_and_report();

    // Conversation model helpers (caller holds mu_)
    static const std::string& conversation_display_name(const ConversationRecord& item);
    static std::string conversation_face(const ConversationRecord& item);
    // A direct conversation's peer's published display name; empty for a group [G1035].
    std::string peer_name_locked(const ConversationRecord& item) const;
    void raise_texts_revision_locked(ConversationRecord& item);
    ::chat_ui::Conversation_row build_conversation_row_locked(const ConversationRecord& item,
                                                              std::int64_t now) const;
    void sort_and_publish_conversations_locked();
    int find_conversation_index_locked(const std::string& convo_id) const;
    bool sync_current_conversation_meta_locked(::chat_ui::View_state_changed_event& ev);

    // Message model helpers (caller holds mu_)
    ::chat_ui::Message_row build_message_row_locked(std::size_t idx, std::int64_t now) const;
    void publish_all_messages_locked();
    void drop_messages_locked(const std::string& convo_id);

    // chat_module's message events, on the worker so they keep their order [G1035]
    void apply_message_event(const std::string& convo_id, std::uint64_t seq, std::int64_t when,
                             const std::string& sender, bool from_self);
    void apply_message_delivered(const std::string& convo_id, std::uint64_t seq);

    // Member model helpers (caller holds mu_)
    ::chat_ui::Member_row build_member_row_locked(const MemberRecord& item) const;
    bool member_committed_locked(const std::string& address) const;

    // Name updates across all models + view state
    void record_display_name(const std::string& address, const std::string& display_name);
    void lookup_name_async(const std::string& address);

    // Module read helpers (must NOT be called holding mu_). Those that answer an optional give
    // the failure's reason, and leave reporting it to the caller.
    void open_run_logs();
    std::optional<std::string> refresh_my_address();
    std::optional<std::string> rehydrate_conversations();
    bool show_conversation_messages(const std::string& convo_id);
    void refresh_debug_data_after(const std::string& convo_id);

    std::shared_ptr<IChatClient> client_;
    EngineCallbacks callbacks_;
    std::function<std::int64_t()> clock_fn_;

    mutable std::mutex mu_;
    ::chat_ui::Get_view_state_response state_;
    NameBook names_;
    ErrorLog error_log_;

    std::vector<ConversationRecord> conv_items_;
    std::vector<MessageRecord> msg_items_;
    std::vector<MemberRecord> member_items_;

    logos::view::CborListSource<::chat_ui::Conversation_row> conversations_;
    logos::view::CborListSource<::chat_ui::Message_row> messages_;
    logos::view::CborListSource<::chat_ui::Member_row> members_;

    // chat_module answered a status read [G1035].
    bool chat_ready_ = false;
    // The address and the first conversation list are loaded.
    bool initial_snapshot_done_ = false;
    bool logs_opened_ = false;
    std::uint64_t texts_revision_counter_ = 0u;
    // The conversation msg_items_ holds; set when a conversation is selected [G1035].
    std::string msg_convo_id_;
    std::uint64_t thread_load_seq_ = 0u;
    std::uint64_t member_load_seq_ = 0u;
    std::string module_log_path_;

    // Background worker for deferred follow-up RPCs from event callbacks
    std::mutex worker_mu_;
    std::condition_variable worker_cv_;
    std::condition_variable worker_idle_cv_;
    std::deque<std::function<void()>> worker_queue_;
    bool worker_stopping_ = false;
    bool worker_busy_ = false;
    // A start attempt waiting for its time [G1035].
    bool start_pending_ = false;
    std::chrono::steady_clock::time_point start_due_{};
    std::chrono::milliseconds start_backoff_{0};
    std::string last_start_problem_;
    bool started_ = false;  // the start is done, and the route is looked after from now on
    std::chrono::steady_clock::time_point keep_due_{};
    unsigned route_refusals_ = 0;  // in a row (worker thread)
    std::thread worker_thread_;
};

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_ENGINE_HPP
