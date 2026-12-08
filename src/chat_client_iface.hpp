#ifndef LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP
#define LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace chat_ui_backend {

struct Unit {};

struct ClientError {
    std::string code;
    std::string detail;
};

template <class T>
struct ClientResult {
    bool ok = false;
    T value{};
    ClientError error{};

    static ClientResult success(T v) {
        ClientResult r;
        r.ok = true;
        r.value = std::move(v);
        return r;
    }

    static ClientResult failure(std::string code, std::string detail = {}) {
        ClientResult r;
        r.ok = false;
        r.error.code = std::move(code);
        r.error.detail = std::move(detail);
        return r;
    }
};

struct ChatConversationInfo {
    std::string convo_id;
    std::optional<std::string> nickname;
    std::uint64_t total_messages = 0u;
    std::uint64_t last_activity_ms = 0u;
    std::string kind;
    std::optional<std::string> protocol;
    std::optional<std::string> peer;
    std::optional<std::string> name;
    std::optional<std::string> description;
    std::optional<std::string> preview;
    bool history_only = false;
};

struct ChatMessageInfo {
    bool from_self = false;
    std::string content;
    std::uint64_t timestamp_ms = 0u;
    std::optional<std::string> sender;
    std::optional<std::string> message_id;
    bool delivered = false;
};

struct ChatGroupMemberInfo {
    std::string address;
    bool pending = false;
};

struct ChatStatusInfo {
    std::uint64_t total_conversations = 0u;
    std::string delivery_state;
    std::string detail;
    bool delivery_adopted = false;
};

struct ChatMessageReceivedEv {
    std::string convo_id;
    std::string content;
    std::uint64_t timestamp_ms = 0u;
    std::string sender;
};

struct ChatMessageSentEv {
    std::string convo_id;
    std::string content;
    std::uint64_t timestamp_ms = 0u;
    std::string message_id;
};

struct ChatMessageDeliveredEv {
    std::string convo_id;
    std::string message_id;
};

struct ChatConversationCreatedEv {
    std::string convo_id;
    bool is_outgoing = false;
    std::string peer_label;
    std::string kind;
    std::string name;
    std::string desc;
};

struct ChatDeliveryStateChangedEv {
    std::string delivery_state;
    std::string detail;
    bool delivery_adopted = false;
};

struct ChatDisplayNameChangedEv {
    std::string address;
    std::string display_name;
};

struct ChatEventSink {
    std::function<void(const ChatMessageReceivedEv&)> on_message_received;
    std::function<void(const ChatMessageSentEv&)> on_message_sent;
    std::function<void(const ChatMessageDeliveredEv&)> on_message_delivered;
    std::function<void(const ChatConversationCreatedEv&)> on_conversation_created;
    std::function<void(const std::string& convo_id)> on_conversation_updated;
    std::function<void(const std::string& convo_id)> on_members_changed;
    std::function<void(const std::string& convo_id)> on_conversation_deleted;
    std::function<void(const ChatDeliveryStateChangedEv&)> on_delivery_state_changed;
    std::function<void(const ChatDisplayNameChangedEv&)> on_display_name_changed;
};

// Abstract client over `chat_module` v1 (all 18 methods + 9 events).
class IChatClient {
public:
    virtual ~IChatClient() = default;

    virtual void set_event_sink(ChatEventSink sink) = 0;

    virtual ClientResult<Unit> init(const std::optional<std::string>& delivery_preset,
                                    const std::optional<std::string>& log_level) = 0;
    virtual ClientResult<Unit> shutdown() = 0;
    virtual ClientResult<std::string> get_log_path() = 0;
    virtual ClientResult<bool> health() = 0;

    virtual ClientResult<std::string> get_address() = 0;
    virtual ClientResult<std::string> get_display_name(const std::string& address) = 0;
    virtual ClientResult<Unit> set_display_name(const std::string& display_name) = 0;

    virtual ClientResult<std::string> create_conversation(const std::string& peer_address) = 0;
    virtual ClientResult<std::string> create_group_conversation(const std::string& name,
                                                                const std::string& desc) = 0;
    virtual ClientResult<Unit> add_group_members(const std::string& convo_id,
                                                 const std::vector<std::string>& peer_addresses) = 0;
    virtual ClientResult<std::vector<ChatConversationInfo>> list_conversations() = 0;
    virtual ClientResult<std::vector<ChatMessageInfo>> get_messages(const std::string& convo_id) = 0;
    virtual ClientResult<std::vector<ChatGroupMemberInfo>> list_group_members(const std::string& convo_id) = 0;
    virtual ClientResult<std::string> get_debug_data(const std::string& convo_id) = 0;
    virtual ClientResult<Unit> send_message(const std::string& convo_id, const std::string& content) = 0;
    virtual ClientResult<Unit> set_conversation_nickname(const std::string& convo_id,
                                                         const std::string& nickname) = 0;
    virtual ClientResult<Unit> delete_conversation(const std::string& convo_id) = 0;
    virtual ClientResult<ChatStatusInfo> status() = 0;
};

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP
