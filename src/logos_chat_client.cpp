#include "logos_chat_client.hpp"

#include "chat_module_client.hpp"
#include "chat_module_schema.hpp"

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/codec.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace chat_ui_backend {

namespace {

using namespace ::logos::sdk;
using ::logos::client::ChatModuleClient;

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class Enum>
std::string enum_to_wire_string(Enum value, std::string_view fallback) {
    auto enc = ::logos::sdk::encode(value);
    if (!enc) return std::string(fallback);
    auto dec = ::logos::sdk::cbor::decode(*enc);
    if (!dec || dec->kind() != ::logos::sdk::cbor::Kind::Text) return std::string(fallback);
    return std::string(dec->text_view());
}

std::string sdk_error_code_to_str(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok:
            return "ok";
        case ErrorCode::MethodNotFound:
            return "method-not-found";
        case ErrorCode::InvalidParams:
            return "invalid-argument";
        case ErrorCode::NotAuthorised:
            return "not-authorised";
        case ErrorCode::Transport:
            return "transport";
        case ErrorCode::Timeout:
            return "timed-out";
        case ErrorCode::VersionMismatch:
            return "version-mismatch";
        case ErrorCode::Module:
            return "module-error";
        case ErrorCode::NotReady:
            return "not-ready";
        case ErrorCode::Cancelled:
            return "cancelled";
    }
    return "unavailable";
}

template <class T>
ClientResult<T> from_sdk_failure(const Failure& f) {
    return ClientResult<T>::failure(sdk_error_code_to_str(f.code), f.message.value_or(""));
}

template <class Out, class CoreResp, class ExtractOk>
ClientResult<Out> unwrap_choice_result(Result<CoreResp>&& r, ExtractOk&& extract) {
    if (!r) return from_sdk_failure<Out>(r.error());
    return std::visit(
        [&](const auto& arm) -> ClientResult<Out> {
            using Arm = std::decay_t<decltype(arm)>;
            if constexpr (HasFailureField<Arm>) {
                return ClientResult<Out>::failure(
                    enum_to_wire_string(arm.failure.code, "internal"),
                    arm.failure.detail.value_or(""));
            } else {
                return ClientResult<Out>::success(extract(arm));
            }
        },
        r->arm);
}

}  // namespace

LogosChatClient::LogosChatClient(const Services& services, std::uint64_t call_timeout_ms)
    : route_set_(RouteSet::create(services)),
      schema_cbor_(chat_ui_schemas::kChatModuleSchemaCbor.begin(),
                   chat_ui_schemas::kChatModuleSchemaCbor.end()),
      timeout_ms_(call_timeout_ms) {}

LogosChatClient::~LogosChatClient() { close(); }

void LogosChatClient::close() noexcept {
    closed_.store(true, std::memory_order_release);
    std::optional<Route> prev;
    std::vector<Subscription> subs;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        subs.swap(subscriptions_);
        prev = std::move(route_);
        route_.reset();
        route_alive_.reset();
    }
    for (auto& s : subs) (void)s.unsubscribe();
    if (prev) prev->release();
    route_set_.close();
}

void LogosChatClient::set_event_sink(ChatEventSink sink) {
    {
        std::lock_guard<std::mutex> lock(sink_mu_);
        sink_ = std::move(sink);
    }
    std::lock_guard<std::mutex> rlock(route_mu_);
    if (route_ && route_alive_ && route_alive_->load(std::memory_order_acquire) && subscriptions_.empty()) {
        arm_subscriptions_locked(*route_);
    }
}

void LogosChatClient::clear_subscriptions_locked() noexcept {
    for (auto& s : subscriptions_) (void)s.unsubscribe();
    subscriptions_.clear();
}

void LogosChatClient::arm_subscriptions_locked(const Route& route) {
    clear_subscriptions_locked();
    ChatModuleClient client(route);

    auto add_sub = [this](Result<Subscription> s) {
        if (s) subscriptions_.push_back(std::move(*s));
    };

    add_sub(client.subscribe_message_received_event([this](const ::chat::Message_received_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_message_received) {
            sink_copy.on_message_received({ev.convo_id, ev.seq, ev.timestamp_ms, ev.sender});
        }
    }));

    add_sub(client.subscribe_message_sent_event([this](const ::chat::Message_sent_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_message_sent) {
            sink_copy.on_message_sent({ev.convo_id, ev.seq, ev.timestamp_ms});
        }
    }));

    add_sub(client.subscribe_message_delivered_event([this](const ::chat::Message_delivered_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_message_delivered) {
            sink_copy.on_message_delivered({ev.convo_id, ev.seq});
        }
    }));

    add_sub(client.subscribe_conversation_created_event([this](const ::chat::Conversation_created_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_conversation_created) {
            sink_copy.on_conversation_created({ev.convo_id, ev.is_outgoing, ev.peer_label, ev.kind});
        }
    }));

    add_sub(client.subscribe_conversation_updated_event([this](const ::chat::Conversation_updated_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_conversation_updated) {
            sink_copy.on_conversation_updated(ev.convo_id);
        }
    }));

    add_sub(client.subscribe_members_changed_event([this](const ::chat::Members_changed_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_members_changed) {
            sink_copy.on_members_changed(ev.convo_id);
        }
    }));

    add_sub(client.subscribe_conversation_deleted_event([this](const ::chat::Conversation_deleted_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_conversation_deleted) {
            sink_copy.on_conversation_deleted(ev.convo_id);
        }
    }));

    add_sub(client.subscribe_delivery_state_changed_event([this](const ::chat::Delivery_state_changed_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_delivery_state_changed) {
            sink_copy.on_delivery_state_changed({
                enum_to_wire_string(ev.delivery_state, "stopped"),
                ev.detail,
            });
        }
    }));

    add_sub(client.subscribe_display_name_changed_event([this](const ::chat::Display_name_changed_event& ev) {
        ChatEventSink sink_copy;
        {
            std::lock_guard<std::mutex> lock(sink_mu_);
            sink_copy = sink_;
        }
        if (sink_copy.on_display_name_changed) {
            sink_copy.on_display_name_changed({ev.address, ev.display_name});
        }
    }));
}

Result<Route> LogosChatClient::ensure_route(bool* was_cached) {
    if (was_cached) *was_cached = false;
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "chat_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (route_ && route_alive_ && route_alive_->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return *route_;
        }
    }

    std::lock_guard<std::mutex> open_lock(route_open_mu_);
    if (closed_.load(std::memory_order_acquire) || !route_set_) {
        return unexpected(Failure(ErrorCode::NotReady, "chat_ui_backend is stopping"));
    }
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (route_ && route_alive_ && route_alive_->load(std::memory_order_acquire)) {
            if (was_cached) *was_cached = true;
            return *route_;
        }
    }

    RouteRequest req;
    req.cardinality = RouteCardinality::Single;
    req.contract_root = ::logos::sdk::gen::doc_chat::document.root;
    req.schema_cbor = schema_cbor_;
    // `logos-sdk-cpp` automatically assigns a per-process random-nonce `fresh_request_key()`
    // when `request_key` is empty.

    auto alive = std::make_shared<std::atomic<bool>>(true);
    auto opened = route_set_.open_route(req, [alive](ErrorCode) {
        alive->store(false, std::memory_order_release);
    });
    if (!opened) return unexpected(std::move(opened).error());

    std::optional<Route> chosen;
    std::optional<Failure> first_err;
    std::vector<Route> extras;
    for (auto& o : opened->routes) {
        if (!o.route) {
            if (!first_err) first_err = o.route.error();
            continue;
        }
        if (!chosen) {
            chosen = std::move(*o.route);
        } else {
            extras.push_back(std::move(*o.route));
        }
    }
    for (const auto& extra : extras) extra.release();

    if (!chosen) {
        if (first_err) return unexpected(std::move(*first_err));
        return unexpected(Failure(ErrorCode::NotReady, "no chat_module provider available"));
    }

    std::optional<Route> replaced;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        clear_subscriptions_locked();
        if (route_) replaced = std::move(route_);
        route_ = *chosen;
        route_alive_ = std::move(alive);
        arm_subscriptions_locked(*route_);
    }
    if (replaced) replaced->release();
    return *chosen;
}

void LogosChatClient::invalidate_route(std::uint64_t route_id) noexcept {
    std::optional<Route> to_release;
    {
        std::lock_guard<std::mutex> lock(route_mu_);
        if (route_ && route_->route_id() == route_id) {
            clear_subscriptions_locked();
            to_release = std::move(route_);
            route_.reset();
            route_alive_.reset();
        }
    }
    if (to_release) to_release->release();
}

// `marked`: chat_module's contract marks the response [G1035]. The SDK erases its own copies; the
// values this call moves on its way out are the module's to erase (MODULE-KIT.md §5).
// `retry_after_answer`: whether a stale-route answer may open a fresh route and submit again.
// Non-idempotent calls (`send_message`, `create_conversation`, `create_group_conversation`,
// `add_group_members`) pass false so a synthetic `TRANSPORT_ERROR` after the request left the
// process cannot execute the operation twice [TRANSPORT §6; Fable G1035 S3]. Failures in
// `prepare` or `submit` still retry because nothing left the process.
template <class CoreResp, class PrepareFn>
Result<CoreResp> LogosChatClient::invoke_route(PrepareFn&& prepare_fn, std::uint64_t timeout_ms, bool marked,
                                               bool retry_after_answer) {
    auto is_stale_route_err = [](ErrorCode c) {
        return c == ErrorCode::NotReady || c == ErrorCode::Transport || c == ErrorCode::NotAuthorised;
    };

    for (int attempt = 0; attempt < 2; ++attempt) {
        bool was_cached = false;
        auto route = ensure_route(&was_cached);
        if (!route) return unexpected(std::move(route).error());
        const std::uint64_t rid = route->route_id();

        struct WaitState {
            std::mutex mu;
            std::condition_variable cv;
            bool done = false;
            Result<CoreResp> result = unexpected(Failure(ErrorCode::Timeout, "chat_module call timed out"));
            bool marked = false;
            ~WaitState() {
                if (marked) wipe_typed(result);
            }
        };
        auto wait = std::make_shared<WaitState>();
        wait->marked = marked;

        ChatModuleClient client(*route);
        auto prepared = prepare_fn(client, [wait](Result<CoreResp> r) {
            {
                std::lock_guard<std::mutex> lock(wait->mu);
                wait->result = std::move(r);
                wait->done = true;
            }
            if (wait->marked) wipe_typed(r);
            wait->cv.notify_one();
        });
        if (!prepared) {
            if (is_stale_route_err(prepared.error().code)) {
                invalidate_route(rid);
                if (attempt == 0 && was_cached) continue;
            }
            return unexpected(std::move(prepared).error());
        }
        if (auto sub = prepared->submit(); !sub) {
            prepared->release();
            if (is_stale_route_err(sub.error().code)) {
                invalidate_route(rid);
                if (attempt == 0 && was_cached) continue;
            }
            return unexpected(std::move(sub).error());
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms + 2000u);
        std::unique_lock<std::mutex> lock(wait->mu);
        while (!wait->done) {
            const auto now = std::chrono::steady_clock::now();
            if (closed_.load(std::memory_order_acquire) || now >= deadline) {
                lock.unlock();
                prepared->cancel();
                prepared->release();
                return closed_.load(std::memory_order_acquire)
                           ? unexpected(Failure(ErrorCode::Cancelled, "module shutting down"))
                           : unexpected(Failure(ErrorCode::Timeout, "chat_module call timed out"));
            }
            wait->cv.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(50)));
        }
        Result<CoreResp> out = std::move(wait->result);
        if (marked) wipe_typed(wait->result);
        lock.unlock();
        prepared->release();

        if (!out && is_stale_route_err(out.error().code)) {
            invalidate_route(rid);
            if (retry_after_answer && attempt == 0 && was_cached) continue;
        }
        return out;
    }
    return unexpected(Failure(ErrorCode::NotReady, "chat_module route unavailable"));
}

ClientResult<std::string> LogosChatClient::get_log_path() {
    ::chat::Get_log_path_request req;
    auto r = invoke_route<::chat::Get_log_path_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_log_path(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<std::string>(r.error());
    return ClientResult<std::string>::success(r->log_path);
}

ClientResult<bool> LogosChatClient::health() {
    ::chat::Health_request req;
    const std::uint64_t health_timeout_ms = 5000u;
    auto r = invoke_route<::chat::Health_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_health(req, health_timeout_ms, std::forward<decltype(cb)>(cb));
        },
        health_timeout_ms);
    if (!r) return from_sdk_failure<bool>(r.error());
    return ClientResult<bool>::success(r->healthy);
}

ClientResult<std::string> LogosChatClient::get_address() {
    ::chat::Get_address_request req;
    auto r = invoke_route<::chat::Get_address_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_address(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<std::string>(r.error());
    return ClientResult<std::string>::success(r->address);
}

ClientResult<std::string> LogosChatClient::get_display_name(const std::string& address) {
    ::chat::Get_display_name_request req;
    req.address = address;
    auto r = invoke_route<::chat::Get_display_name_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_display_name(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<std::string>(r.error());
    return ClientResult<std::string>::success(r->display_name);
}

ClientResult<Unit> LogosChatClient::set_display_name(const std::string& display_name) {
    ::chat::Set_display_name_request req;
    req.display_name = display_name;
    auto r = invoke_route<::chat::Set_display_name_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_set_display_name(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    return unwrap_choice_result<Unit>(std::move(r), [](const auto&) { return Unit{}; });
}

ClientResult<std::string> LogosChatClient::create_conversation(const std::string& peer_address) {
    ::chat::Create_conversation_request req;
    req.peer_address = peer_address;
    auto r = invoke_route<::chat::Create_conversation_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_create_conversation(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, false, false);
    return unwrap_choice_result<std::string>(std::move(r), [](const auto& ok) { return ok.convo_id; });
}

ClientResult<std::string> LogosChatClient::create_group_conversation(const std::string& name,
                                                                     const std::string& desc) {
    // Marked request [G1035]: this copy is the module's to erase.
    ::chat::Create_group_conversation_request req;
    const WipeAtEnd<::chat::Create_group_conversation_request> wipe_req(req, true);
    req.name = name;
    req.desc = desc;
    auto r = invoke_route<::chat::Create_group_conversation_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_create_group_conversation(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, false, false);
    return unwrap_choice_result<std::string>(std::move(r), [](const auto& ok) { return ok.convo_id; });
}

ClientResult<Unit> LogosChatClient::add_group_members(const std::string& convo_id,
                                                      const std::vector<std::string>& peer_addresses) {
    ::chat::Add_group_members_request req;
    req.convo_id = convo_id;
    req.peer_addresses = peer_addresses;
    auto r = invoke_route<::chat::Add_group_members_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_add_group_members(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, false, false);
    return unwrap_choice_result<Unit>(std::move(r), [](const auto&) { return Unit{}; });
}

ClientResult<ChatConversationPage> LogosChatClient::list_conversations(std::optional<std::uint64_t> after,
                                                                       std::optional<std::uint16_t> limit) {
    ::chat::List_conversations_request req;
    req.after = after;
    req.limit = limit;
    // Marked response [G1035]: the texts are copied into `SensitiveText`s, and the generated
    // response is wiped when this scope ends.
    auto r = invoke_route<::chat::List_conversations_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_list_conversations(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, true);
    const WipeAtEnd<Result<::chat::List_conversations_response>> wipe_r(r, true);
    return unwrap_choice_result<ChatConversationPage>(std::move(r), [](const auto& ok) {
        ChatConversationPage page;
        page.next = ok.next;
        page.conversations.reserve(ok.conversations.size());
        for (const auto& c : ok.conversations) {
            ChatConversationInfo info;
            info.convo_id = c.convo_id;
            if (c.nickname) info.nickname.reveal() = *c.nickname;
            info.total_messages = c.total_messages;
            info.last_activity_ms = c.last_activity_ms;
            info.kind = c.kind;
            info.protocol = c.protocol;
            info.peer = c.peer;
            if (c.name) info.name.reveal() = *c.name;
            if (c.description) info.description.reveal() = *c.description;
            if (c.preview) info.preview.reveal() = *c.preview;
            info.history_only = c.history_only;
            page.conversations.push_back(std::move(info));
        }
        return page;
    });
}

namespace {

ChatMessageInfo to_message_info(const ::chat::Message& m) {
    ChatMessageInfo info;
    info.seq = m.seq;
    info.from_self = m.from_self;
    info.content.reveal() = m.content;
    info.timestamp_ms = m.timestamp_ms;
    info.sender = m.sender;
    info.delivered = m.delivered;
    return info;
}

}  // namespace

ClientResult<ChatMessagePage> LogosChatClient::get_messages(const std::string& convo_id,
                                                            std::optional<std::uint64_t> before,
                                                            std::optional<std::uint16_t> limit) {
    ::chat::Get_messages_request req;
    req.convo_id = convo_id;
    req.before = before;
    req.limit = limit;
    // Marked response [G1035].
    auto r = invoke_route<::chat::Get_messages_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_messages(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, true);
    const WipeAtEnd<Result<::chat::Get_messages_response>> wipe_r(r, true);
    return unwrap_choice_result<ChatMessagePage>(std::move(r), [](const auto& ok) {
        ChatMessagePage page;
        page.older = ok.older;
        page.messages.reserve(ok.messages.size());
        for (const auto& m : ok.messages) page.messages.push_back(to_message_info(m));
        return page;
    });
}

ClientResult<ChatMessageInfo> LogosChatClient::get_message(const std::string& convo_id, std::uint64_t seq) {
    ::chat::Get_message_request req;
    req.convo_id = convo_id;
    req.seq = seq;
    // Marked response [G1035].
    auto r = invoke_route<::chat::Get_message_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_message(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, true);
    const WipeAtEnd<Result<::chat::Get_message_response>> wipe_r(r, true);
    return unwrap_choice_result<ChatMessageInfo>(std::move(r),
                                                 [](const auto& ok) { return to_message_info(ok.message); });
}

ClientResult<std::vector<ChatGroupMemberInfo>> LogosChatClient::list_group_members(const std::string& convo_id) {
    ::chat::List_group_members_request req;
    req.convo_id = convo_id;
    auto r = invoke_route<::chat::List_group_members_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_list_group_members(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<std::vector<ChatGroupMemberInfo>>(r.error());
    std::vector<ChatGroupMemberInfo> out;
    out.reserve(r->members.size());
    for (const auto& m : r->members) {
        out.push_back(ChatGroupMemberInfo{m.address, m.pending});
    }
    return ClientResult<std::vector<ChatGroupMemberInfo>>::success(std::move(out));
}

ClientResult<std::string> LogosChatClient::get_debug_data(const std::string& convo_id) {
    ::chat::Get_debug_data_request req;
    req.convo_id = convo_id;
    auto r = invoke_route<::chat::Get_debug_data_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_get_debug_data(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    return unwrap_choice_result<std::string>(std::move(r), [](const auto& ok) { return ok.json; });
}

ClientResult<std::uint64_t> LogosChatClient::send_message(const std::string& convo_id, const std::string& content) {
    // Marked request [G1035]: this copy is the module's to erase.
    ::chat::Send_message_request req;
    const WipeAtEnd<::chat::Send_message_request> wipe_req(req, true);
    req.convo_id = convo_id;
    req.content = content;
    auto r = invoke_route<::chat::Send_message_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_send_message(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_, false, false);
    return unwrap_choice_result<std::uint64_t>(std::move(r), [](const auto& ok) { return ok.seq; });
}

ClientResult<Unit> LogosChatClient::set_conversation_nickname(const std::string& convo_id,
                                                              const std::string& nickname) {
    // Marked request [G1035; Fable C3]: this copy is the module's to erase.
    ::chat::Set_conversation_nickname_request req;
    const WipeAtEnd<::chat::Set_conversation_nickname_request> wipe_req(req, true);
    req.convo_id = convo_id;
    req.nickname = nickname;
    auto r = invoke_route<::chat::Set_conversation_nickname_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_set_conversation_nickname(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    return unwrap_choice_result<Unit>(std::move(r), [](const auto&) { return Unit{}; });
}

ClientResult<Unit> LogosChatClient::delete_conversation(const std::string& convo_id) {
    ::chat::Delete_conversation_request req;
    req.convo_id = convo_id;
    auto r = invoke_route<::chat::Delete_conversation_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_delete_conversation(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    return unwrap_choice_result<Unit>(std::move(r), [](const auto&) { return Unit{}; });
}

ClientResult<ChatStatusInfo> LogosChatClient::status() {
    ::chat::Status_request req;
    auto r = invoke_route<::chat::Status_response>(
        [&](ChatModuleClient& c, auto&& cb) {
            return c.prepare_status(req, timeout_ms_, std::forward<decltype(cb)>(cb));
        },
        timeout_ms_);
    if (!r) return from_sdk_failure<ChatStatusInfo>(r.error());
    return ClientResult<ChatStatusInfo>::success(ChatStatusInfo{
        r->total_conversations,
        enum_to_wire_string(r->delivery_state, "stopped"),
        r->detail,
    });
}

}  // namespace chat_ui_backend
