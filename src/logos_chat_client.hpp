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

// Concrete `IChatClient` talking to `chat_module` over Logos Core Runtime routes
// (`RouteSet` + generated `ChatModuleClient`).
class LogosChatClient final : public IChatClient {
public:
    explicit LogosChatClient(const ::logos::sdk::Services& services,
                             std::uint64_t call_timeout_ms = 30000u);
    ~LogosChatClient() override;

    // Makes every call in flight, and every later one, give up at once, so a thread waiting on one
    // can be joined [IMPL]. close() does this too, and then releases the route.
    void cancel_calls() noexcept { closed_.store(true, std::memory_order_release); }
    void close() noexcept;

    void set_event_sink(ChatEventSink sink) override;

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
    ClientResult<ChatConversationPage> list_conversations(std::optional<std::uint64_t> after,
                                                          std::optional<std::uint16_t> limit) override;
    ClientResult<ChatMessagePage> get_messages(const std::string& convo_id,
                                               std::optional<std::uint64_t> before,
                                               std::optional<std::uint16_t> limit) override;
    ClientResult<ChatMessageInfo> get_message(const std::string& convo_id, std::uint64_t seq) override;
    ClientResult<std::vector<ChatGroupMemberInfo>> list_group_members(const std::string& convo_id) override;
    ClientResult<std::string> get_debug_data(const std::string& convo_id) override;
    ClientResult<std::uint64_t> send_message(const std::string& convo_id, const std::string& content) override;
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
    ::logos::sdk::Result<CoreResp> invoke_route(PrepareFn&& prepare_fn, std::uint64_t timeout_ms,
                                                bool marked = false, bool retry_after_answer = true);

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
