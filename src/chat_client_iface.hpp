#ifndef LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP
#define LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP

#include <logos/sdk/wipe.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace chat_ui_backend {

// Text a person wrote (a message's content, a group's name or description, a
// nickname, a preview cut from a message). chat_module gives it in marked
// payloads only [G1035; SPEC INTERFACE §1.4.1]. The kit leaves the module's own
// copies to the module, to keep in a `Sensitive<T>` or erase with `wipe_typed`
// (logos-sdk-cpp MODULE-KIT.md §5). A `Sensitive` is wiped when it is destroyed
// or moved from, and has no stream operator or conversion, so no log line can
// show it by accident [G1035; Fable A4].
using SensitiveText = ::logos::sdk::Sensitive<std::string>;

inline SensitiveText sensitive_text(std::string s) {
    SensitiveText out;
    out.reveal() = std::move(s);
    ::logos::sdk::wipe(s);  // a short string's buffer is copied by the move, not taken
    return out;
}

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

// One of chat_module's conversations. The texts are empty when chat_module gives none.
struct ChatConversationInfo {
    std::string convo_id;
    SensitiveText nickname;
    std::uint64_t total_messages = 0u;
    std::uint64_t last_activity_ms = 0u;
    std::string kind;
    std::optional<std::string> protocol;
    std::optional<std::string> peer;
    SensitiveText name;
    SensitiveText description;
    SensitiveText preview;
    bool history_only = false;
};

// A page of `list_conversations` [G1035; Fable C1]. `next` is the cursor of the following page,
// present only when more conversations follow.
struct ChatConversationPage {
    std::vector<ChatConversationInfo> conversations;
    std::optional<std::uint64_t> next;
};

// One of chat_module's messages, named by its seq in chat_module's chat.db. The protocol's
// message_id is derived from the content, so the backend does not keep it [G1035].
struct ChatMessageInfo {
    std::uint64_t seq = 0u;
    bool from_self = false;
    SensitiveText content;
    std::uint64_t timestamp_ms = 0u;
    std::optional<std::string> sender;
    bool delivered = false;
};

// A page of `get_messages`, oldest first [G1035; Fable C1]. `older`: the conversation holds
// messages before this page.
struct ChatMessagePage {
    std::vector<ChatMessageInfo> messages;
    bool older = false;
};

struct ChatGroupMemberInfo {
    std::string address;
    bool pending = false;
};

struct ChatStatusInfo {
    std::uint64_t total_conversations = 0u;
    std::string delivery_state;
    std::string detail;
};

// chat_module's events carry no text a person wrote [G986]: a message's events name it by its seq.
struct ChatMessageReceivedEv {
    std::string convo_id;
    std::uint64_t seq = 0u;
    std::uint64_t timestamp_ms = 0u;
    std::string sender;
};

struct ChatMessageSentEv {
    std::string convo_id;
    std::uint64_t seq = 0u;
    std::uint64_t timestamp_ms = 0u;
};

struct ChatMessageDeliveredEv {
    std::string convo_id;
    std::uint64_t seq = 0u;
};

struct ChatConversationCreatedEv {
    std::string convo_id;
    bool is_outgoing = false;
    std::string peer_label;
    std::string kind;
};

struct ChatDeliveryStateChangedEv {
    std::string delivery_state;
    std::string detail;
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
    // The events come over a new route handle from now on: what chat_module published in between is not heard again.
    std::function<void()> on_events_missed;
};

// Abstract client over chat_module's contract (`contracts/external/chat_module.cddl`). There are
// no lifecycle methods: chat_module starts in its own `_init` and stops in `_destroy` [G1035].
class IChatClient {
public:
    virtual ~IChatClient() = default;

    // Set before the first `keep_route`.
    virtual void set_event_sink(ChatEventSink sink) = 0;
    // Opens the route to chat_module and follows its events; then, about once a second, keeps the route usable: a view
    // that only listens makes no call that would renew it. It waits for the Runtime, and one thread calls it. The
    // pauses after a refusal are the caller's.
    virtual ClientResult<Unit> keep_route() = 0;

    virtual ClientResult<std::string> get_log_path() = 0;
    virtual ClientResult<bool> health() = 0;

    virtual ClientResult<std::string> get_address() = 0;
    virtual ClientResult<std::string> get_display_name(const std::string& address) = 0;
    virtual ClientResult<Unit> set_display_name(const std::string& display_name) = 0;

    virtual ClientResult<std::string> create_conversation(const std::string& peer_address) = 0;
    // Marked request [G1035]: name and desc are text a person wrote.
    virtual ClientResult<std::string> create_group_conversation(const std::string& name,
                                                                const std::string& desc) = 0;
    virtual ClientResult<Unit> add_group_members(const std::string& convo_id,
                                                 const std::vector<std::string>& peer_addresses) = 0;
    // Marked response.
    virtual ClientResult<ChatConversationPage> list_conversations(std::optional<std::uint64_t> after,
                                                                  std::optional<std::uint16_t> limit) = 0;
    // Marked response.
    virtual ClientResult<ChatMessagePage> get_messages(const std::string& convo_id,
                                                       std::optional<std::uint64_t> before,
                                                       std::optional<std::uint16_t> limit) = 0;
    // Marked response: one message, by the seq an event named.
    virtual ClientResult<ChatMessageInfo> get_message(const std::string& convo_id, std::uint64_t seq) = 0;
    virtual ClientResult<std::vector<ChatGroupMemberInfo>> list_group_members(const std::string& convo_id) = 0;
    virtual ClientResult<std::string> get_debug_data(const std::string& convo_id) = 0;
    // Marked request. Answers the message's seq.
    virtual ClientResult<std::uint64_t> send_message(const std::string& convo_id, const std::string& content) = 0;
    // Marked request.
    virtual ClientResult<Unit> set_conversation_nickname(const std::string& convo_id,
                                                         const std::string& nickname) = 0;
    virtual ClientResult<Unit> delete_conversation(const std::string& convo_id) = 0;
    virtual ClientResult<ChatStatusInfo> status() = 0;
};

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_CHAT_CLIENT_IFACE_HPP
