// chat_ui_module.cpp — Qt-free C++20 Logos Core provider for `chat_ui_backend`.
//
// Exposes reactive view state (`get_view_state` + `view_state_changed_event`),
// three `CborListSource` reactive list models (`conversations`, `messages`, `members`),
// the marked texts to show (`get_message_texts_to_show`, `get_conversation_texts_to_show`),
// all Logos Chat UI actions, and one-shot events (`send_failed_event`, `error_event`,
// `my_account_name_saved_event`) backed by `chat_module` over Logos Core routes.

#include "chat_ui_backend.hpp"
#include "chat_ui_engine.hpp"
#include "logos_chat_client.hpp"

#include <memory>
#include <span>
#include <string_view>

namespace {

using namespace ::logos::sdk;
using ::chat_ui_backend::ChatUiEngine;
using ::chat_ui_backend::EngineCallbacks;
using ::chat_ui_backend::LogosChatClient;
using ::logos::module::ChatUiBackendBase;

class ChatUiBackendModule final : public ChatUiBackendBase {
public:
    // [G1035] The backend starts in its own `_init`: the engine follows chat_module from its worker,
    // so `_init` waits on nothing.
    explicit ChatUiBackendModule(const Services& svc)
        : client_(std::make_shared<LogosChatClient>(svc)),
          engine_(client_, make_callbacks(svc)) {
        engine_.start();
    }

    // A call in flight gives up first, so the worker that waits on it can be joined. The engine's
    // shutdown drops the lists and wipes their texts [G1035; Fable A4].
    void destroy() noexcept override {
        if (client_) client_->cancel_calls();
        engine_.shutdown();
        if (client_) client_->close();
    }

    Result<::chat_ui::Get_view_state_response> get_view_state(
        Invocation&, const ::chat_ui::Get_view_state_request&) override {
        return engine_.get_view_state();
    }

    Result<::chat_ui::Conversations_snapshot_response> conversations_snapshot(
        Invocation&, const ::chat_ui::Conversations_snapshot_request& req) override {
        return engine_.conversations_snapshot(req);
    }

    Result<::chat_ui::Messages_snapshot_response> messages_snapshot(
        Invocation&, const ::chat_ui::Messages_snapshot_request& req) override {
        return engine_.messages_snapshot(req);
    }

    Result<::chat_ui::Members_snapshot_response> members_snapshot(
        Invocation&, const ::chat_ui::Members_snapshot_request& req) override {
        return engine_.members_snapshot(req);
    }

    // Marked responses [G1035]: the SDK wipes them once encoded. Their texts sit in vectors, which
    // move by handing over their buffers, so no copy is left on the way.
    Result<::chat_ui::Get_message_texts_to_show_response> get_message_texts_to_show(
        Invocation&, const ::chat_ui::Get_message_texts_to_show_request& req) override {
        return engine_.get_message_texts_to_show(req);
    }

    Result<::chat_ui::Get_conversation_texts_to_show_response> get_conversation_texts_to_show(
        Invocation&, const ::chat_ui::Get_conversation_texts_to_show_request& req) override {
        return engine_.get_conversation_texts_to_show(req);
    }

    Result<::chat_ui::Create_conversation_response> create_conversation(
        Invocation&, const ::chat_ui::Create_conversation_request& req) override {
        return engine_.create_conversation(req);
    }

    // Marked requests [G1035]: the SDK wipes `req` once the handler returns.
    Result<::chat_ui::Create_group_conversation_as_typed_response> create_group_conversation_as_typed(
        Invocation&, const ::chat_ui::Create_group_conversation_as_typed_request& req) override {
        return engine_.create_group_conversation_as_typed(req);
    }

    Result<::chat_ui::Add_group_members_response> add_group_members(
        Invocation&, const ::chat_ui::Add_group_members_request& req) override {
        return engine_.add_group_members(req);
    }

    Result<::chat_ui::Send_message_as_typed_response> send_message_as_typed(
        Invocation&, const ::chat_ui::Send_message_as_typed_request& req) override {
        return engine_.send_message_as_typed(req);
    }

    Result<::chat_ui::Select_conversation_response> select_conversation(
        Invocation&, const ::chat_ui::Select_conversation_request& req) override {
        return engine_.select_conversation(req);
    }

    Result<::chat_ui::Save_my_account_name_response> save_my_account_name(
        Invocation&, const ::chat_ui::Save_my_account_name_request& req) override {
        return engine_.save_my_account_name(req);
    }

    Result<::chat_ui::Refresh_members_response> refresh_members(
        Invocation&, const ::chat_ui::Refresh_members_request&) override {
        return engine_.refresh_members();
    }

    Result<::chat_ui::Refresh_session_logs_response> refresh_session_logs(
        Invocation&, const ::chat_ui::Refresh_session_logs_request&) override {
        return engine_.refresh_session_logs();
    }

    Result<::chat_ui::Refresh_debug_data_response> refresh_debug_data(
        Invocation&, const ::chat_ui::Refresh_debug_data_request&) override {
        return engine_.refresh_debug_data();
    }

    Result<::chat_ui::Set_debug_data_shown_response> set_debug_data_shown(
        Invocation&, const ::chat_ui::Set_debug_data_shown_request& req) override {
        return engine_.set_debug_data_shown(req);
    }

    Result<::chat_ui::Set_conversation_nickname_as_typed_response> set_conversation_nickname_as_typed(
        Invocation&, const ::chat_ui::Set_conversation_nickname_as_typed_request& req) override {
        return engine_.set_conversation_nickname_as_typed(req);
    }

    Result<::chat_ui::Delete_conversation_response> delete_conversation(
        Invocation&, const ::chat_ui::Delete_conversation_request& req) override {
        return engine_.delete_conversation(req);
    }

private:
    static EngineCallbacks make_callbacks(const Services& svc) {
        EngineCallbacks cb;
        cb.on_view_state_changed = [svc](const ::chat_ui::View_state_changed_event& ev) {
            (void)svc.publish("chat_ui.view_state_changed_event", ev);
        };
        cb.on_send_failed = [svc](const ::chat_ui::Send_failed_event& ev) {
            (void)svc.publish("chat_ui.send_failed_event", ev);
        };
        cb.on_error = [svc](const ::chat_ui::Error_event& ev) {
            (void)svc.publish("chat_ui.error_event", ev);
        };
        cb.on_my_account_name_saved = [svc](const ::chat_ui::My_account_name_saved_event& ev) {
            (void)svc.publish("chat_ui.my_account_name_saved_event", ev);
        };
        cb.on_conversations_delta = [svc](std::string_view event_id, std::span<const std::uint8_t> bytes) {
            return svc.publish_encoded(event_id, bytes);
        };
        cb.on_messages_delta = [svc](std::string_view event_id, std::span<const std::uint8_t> bytes) {
            return svc.publish_encoded(event_id, bytes);
        };
        cb.on_members_delta = [svc](std::string_view event_id, std::span<const std::uint8_t> bytes) {
            return svc.publish_encoded(event_id, bytes);
        };
        return cb;
    }

    std::shared_ptr<LogosChatClient> client_;
    ChatUiEngine engine_;
};

}  // namespace

namespace logos {
namespace module LOGOS_SDK_HIDDEN {

::logos::sdk::Result<std::unique_ptr<ChatUiBackendBase>> create_chat_ui_backend(
    const ::logos::sdk::ModuleInit& init) {
    return std::unique_ptr<ChatUiBackendBase>(std::make_unique<ChatUiBackendModule>(init.services));
}

}  // namespace module
}  // namespace logos
