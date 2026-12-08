#ifndef LOGOS_CHAT_UI_LOGOS_CHAT_CLIENT_HPP
#define LOGOS_CHAT_UI_LOGOS_CHAT_CLIENT_HPP

#include "chat_client_iface.hpp"

#include <logos/sdk/consumer.hpp>
#include <logos/sdk/provider.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace chat_ui_backend {

// Concrete `IChatClient` talking to `chat_module` v1 over Logos Core Runtime routes
// (`RouteSet` + generated `ChatModuleClient`).
class LogosChatClient final : public IChatClient {
public:
    explicit LogosChatClient(const ::logos::sdk::Services& services,
                             std::uint64_t call_timeout_ms = 30000u);
    ~LogosChatClient() override;

    void close() noexcept;

    void set_event_sink(ChatEventSink sink) override;

    ClientResult<Unit> init(const std::optional<std::string>& delivery_preset,
                            const std::optional<std::string>& log_level) override;
    ClientResult<Unit> shutdown() override;
    ClientResult<std::string> get_log_path() override;
    ClientResult<bool> health() override;

    ClientResult<std::string> get_address() override;
    ClientResult<std::string> get_display_name(const std::string& address) override;
    ClientResult<Unit> set_display_name(const std::string& display_name) override;

    ClientResult<std::string> create_conversation(const std::string& peer_address) override;
    ClientResult<std::string> create_group_conversation(const std::string& name,
                                                        const std::string& desc) override;
    ClientResult<Unit> add_group_members(const std::string& convo_id,
                                         const std::vector<std::string>& peer_addresses) override;
    ClientResult<std::vector<ChatConversationInfo>> list_conversations() override;
    ClientResult<std::vector<ChatMessageInfo>> get_messages(const std::string& convo_id) override;
    ClientResult<std::vector<ChatGroupMemberInfo>> list_group_members(const std::string& convo_id) override;
    ClientResult<std::string> get_debug_data(const std::string& convo_id) override;
    ClientResult<Unit> send_message(const std::string& convo_id, const std::string& content) override;
    ClientResult<Unit> set_conversation_nickname(const std::string& convo_id,
                                                 const std::string& nickname) override;
    ClientResult<Unit> delete_conversation(const std::string& convo_id) override;
    ClientResult<ChatStatusInfo> status() override;

private:
    ::logos::sdk::Result<::logos::sdk::Route> ensure_route(bool* was_cached = nullptr);
    void invalidate_route(std::uint64_t route_id) noexcept;
    void arm_subscriptions_locked(const ::logos::sdk::Route& route);
    void clear_subscriptions_locked() noexcept;

    template <class CoreResp, class PrepareFn>
    ::logos::sdk::Result<CoreResp> invoke_route(PrepareFn&& prepare_fn, std::uint64_t timeout_ms);

    ::logos::sdk::RouteSet route_set_;
    std::vector<std::uint8_t> schema_cbor_;
    std::uint64_t timeout_ms_ = 30000u;
    std::atomic<bool> closed_{false};

    mutable std::mutex route_open_mu_;
    mutable std::mutex route_mu_;
    std::optional<::logos::sdk::Route> route_;
    std::shared_ptr<std::atomic<bool>> route_alive_;
    std::vector<::logos::sdk::Subscription> subscriptions_;

    std::mutex sink_mu_;
    ChatEventSink sink_;
};

}  // namespace chat_ui_backend

#endif  // LOGOS_CHAT_UI_LOGOS_CHAT_CLIENT_HPP
