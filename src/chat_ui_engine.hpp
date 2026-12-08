#ifndef LOGOS_CHAT_UI_ENGINE_HPP
#define LOGOS_CHAT_UI_ENGINE_HPP

#include "chat_client_iface.hpp"
#include "chat_ui_backend.hpp"
#include "chat_utils.hpp"

#include <logos/view/cbor_list_source.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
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

    // Stops the background async worker cleanly (idempotent).
    void shutdown() noexcept;

    // Waits until all currently queued async event follow-up tasks finish (useful in tests).
    void drain_async_tasks();

    // View state & reactive list snapshots
    ::chat_ui::Get_view_state_response get_view_state() const;
    ::chat_ui::Conversations_snapshot_response conversations_snapshot(
        const ::chat_ui::Conversations_snapshot_request& req) const;
    ::chat_ui::Messages_snapshot_response messages_snapshot(
        const ::chat_ui::Messages_snapshot_request& req) const;
    ::chat_ui::Members_snapshot_response members_snapshot(
        const ::chat_ui::Members_snapshot_request& req) const;

    // Actions
    ::chat_ui::Init_chat_response init_chat(const ::chat_ui::Init_chat_request& req);
    ::chat_ui::Create_conversation_response create_conversation(
        const ::chat_ui::Create_conversation_request& req);
    ::chat_ui::Create_group_conversation_response create_group_conversation(
        const ::chat_ui::Create_group_conversation_request& req);
    ::chat_ui::Add_group_members_response add_group_members(
        const ::chat_ui::Add_group_members_request& req);
    ::chat_ui::Send_message_response send_message(const ::chat_ui::Send_message_request& req);
    ::chat_ui::Select_conversation_response select_conversation(
        const ::chat_ui::Select_conversation_request& req);
    ::chat_ui::Save_my_account_name_response save_my_account_name(
        const ::chat_ui::Save_my_account_name_request& req);
    ::chat_ui::Refresh_members_response refresh_members();
    ::chat_ui::Refresh_session_logs_response refresh_session_logs();
    ::chat_ui::Refresh_debug_data_response refresh_debug_data();
    ::chat_ui::Set_debug_data_shown_response set_debug_data_shown(
        const ::chat_ui::Set_debug_data_shown_request& req);
    ::chat_ui::Set_conversation_nickname_response set_conversation_nickname(
        const ::chat_ui::Set_conversation_nickname_request& req);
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
    struct ConversationRecord {
        std::string conversation_id;
        std::string display_name;  // Explicit nickname or group name (empty -> derived)
        std::string description;
        std::int64_t last_activity_ms = 0;
        std::uint32_t unread_total = 0u;
        bool is_group = false;
        std::string preview;
        bool history_only = false;
        bool unread_for_invite = false;
        std::string protocol;
        std::string peer;
    };

    struct MessageRecord {
        std::string sender;  // Raw sender address (empty if is_me or unnamed)
        std::string content;
        std::int64_t timestamp_ms = 0;
        bool is_me = false;
        std::string message_id;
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

    void emit_state_change(const ::chat_ui::View_state_changed_event& ev) const;
    void report_error(const std::string& message);
    void report_failure(const std::string& action, const std::string& reason);

    // Conversation model helpers (caller holds mu_)
    std::string conversation_title_locked(const ConversationRecord& item) const;
    static std::string conversation_face(const ConversationRecord& item);
    ::chat_ui::Conversation_row build_conversation_row_locked(const ConversationRecord& item,
                                                              std::int64_t now) const;
    void sort_and_publish_conversations_locked();
    int find_conversation_index_locked(const std::string& convo_id) const;
    void sync_current_conversation_meta_locked(::chat_ui::View_state_changed_event& ev);

    // Message model helpers (caller holds mu_)
    ::chat_ui::Message_row build_message_row_locked(std::size_t idx, std::int64_t now) const;
    void publish_all_messages_locked();

    // Member model helpers (caller holds mu_)
    ::chat_ui::Member_row build_member_row_locked(const MemberRecord& item) const;
    bool member_committed_locked(const std::string& address) const;

    // Name updates across all models + view state
    void record_display_name(const std::string& address, const std::string& display_name);
    void lookup_name_async(const std::string& address);

    // Module read helpers (must NOT be called holding mu_)
    void open_run_logs();
    void refresh_my_address();
    void rehydrate_conversations();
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

    bool module_initialised_ = false;
    bool initial_snapshot_done_ = false;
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
    std::thread worker_thread_;
};

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_ENGINE_HPP
