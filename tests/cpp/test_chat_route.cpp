// The backend's one route to chat_module, over its end: the client and the engine as the module has them, against a
// Runtime Control that the test drives (route_lease_mock.hpp).

#include "chat_ui_engine.hpp"
#include "logos_chat_client.hpp"
#include "route_lease_mock.hpp"

#include "chat_module_client.hpp"

#include <cstdlib>
#include <iostream>

namespace {

using namespace chat_ui_backend;
using namespace route_lease_mock;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "CHECK failed: " #cond " at line " << __LINE__ << "\n";           \
            std::abort();                                                                  \
        }                                                                                  \
    } while (false)

constexpr std::size_t kEvents = 9;

template <class T>
std::vector<std::uint8_t> bytes_of(const T& value, bool marked = false) {
    auto encoded = ::logos::sdk::encode(value, marked);
    CHECK(encoded.has_value());
    return *encoded;
}

// chat_module, as much of it as the engine's start and its rereading need.
Answer chat_module(std::string_view method) {
    if (method == "status") {
        ::chat::Status_response r;
        r.delivery_state = ::chat::Delivery_state::Online;
        return ok(r);
    }
    if (method == "get_address") {
        ::chat::Get_address_response r;
        r.address = "0xabc";
        return ok(r);
    }
    if (method == "list_conversations") {
        ::chat::List_conversations_response r;
        r.arm.emplace<::chat::List_conversations_response_AR_Map_conversations>();
        return Answer{LOGOS_OK, bytes_of(r, true), false};
    }
    if (method == "get_log_path") {
        ::chat::Get_log_path_response r;
        r.log_path = "logs/chat.log";
        return ok(r);
    }
    if (method == "get_display_name") return ok(::chat::Get_display_name_response{});
    if (method == "send_message") {
        ::chat::Send_message_response r;
        r.arm.emplace<::chat::Send_message_response_AR_Map_seq>().seq = 7u;
        return ok(r);
    }
    return fail(LOGOS_ERR_MODULE);  // the text of a message, which no test here reads
}

struct Backend {
    Stage stage;
    std::shared_ptr<LogosChatClient> client;
    std::unique_ptr<ChatUiEngine> engine;

    // The engine's start read the first list, on the first handle.
    explicit Backend(const char* refused_event = "") {
        stage.rc.refused_event = refused_event;
        stage.rc.set_respond([](std::string_view method, std::size_t) { return chat_module(method); });
        client = std::make_shared<LogosChatClient>(stage.route_set(), 5000u, stage.clock());
        engine = std::make_unique<ChatUiEngine>(client, EngineCallbacks{});
        engine->start();
        CHECK(eventually([&] { return stage.rc.handle(0).count("list_conversations") == 1u; }));
        engine->drain_async_tasks();
        CHECK(stage.rc.handle(0).subscriptions() == kEvents - (stage.rc.refused_event.empty() ? 0u : 1u));
        CHECK(stage.rc.establishes.load() == 1);
    }
    // As the module's destroy.
    ~Backend() {
        client->cancel_calls();
        engine->shutdown();
        client->close();
    }

    void message_arrives(std::size_t handle) {
        ::chat::Message_received_event ev;
        ev.convo_id = "c-1";
        ev.seq = 41u;
        ev.sender = "0xdef";
        stage.rc.handle(handle).deliver("chat.message_received_event", bytes_of(ev));
    }
    std::size_t errors() const { return engine->get_view_state().errors.size(); }
    // The Runtime ended the route: its time passed and its handle is over.
    void route_ends() {
        stage.rc.advance(61'000u);
        stage.rc.handle(stage.rc.handle_count() - 1u).end(LOGOS_ERR_NOT_AUTHORISED);
    }
};

void the_route_is_renewed_before_its_end() {
    Backend b;
    for (int i = 1; i <= 3; ++i) {
        b.stage.rc.advance(55'000u);  // of 60 s, so it is due
        // Its answer is there too: a renewal that finds the route over is refused.
        CHECK(eventually([&] { return b.stage.rc.handle(0).ends_at.load() == b.stage.rc.now.load() + 60'000u; }));
        CHECK(b.stage.rc.renews.load() == i);
    }
    CHECK(b.stage.rc.handle_count() == 1u && b.stage.rc.establishes.load() == 1);
    b.message_arrives(0);
    CHECK(eventually([&] { return b.stage.rc.handle(0).count("get_message") == 1u; }));
    CHECK(b.stage.rc.handle(0).count("list_conversations") <= 2u);  // no gap, so no rereading but the message's own
}

void a_message_arrives_after_the_end_without_a_call() {
    Backend b;
    b.route_ends();
    CHECK(eventually([&] { return b.stage.rc.handle_count() == 2u; }));
    CHECK(eventually([&] { return b.stage.rc.handle(1).subscriptions() == kEvents; }));
    // What came in between is read.
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("list_conversations") == 1u; }));
    CHECK(b.stage.rc.handle(1).count("status") == 1u);
    b.message_arrives(1);
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("get_message") == 1u; }));
    CHECK(b.stage.rc.handle(0).count("get_message") == 0u);
}

void a_refused_route_is_asked_for_with_pauses(logos_error_code_t code, int most) {
    Backend b;
    const std::size_t before = b.errors();
    b.stage.rc.establish_code.store(code);
    b.route_ends();
    CHECK(eventually([&] { return b.stage.rc.establishes.load() >= 2; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(4500));
    const int asked = b.stage.rc.establishes.load() - 1;
    std::cout << "   refused with " << static_cast<int>(code) << ": asked " << asked << " times in 4.5 s\n";
    CHECK(asked >= 2 && asked <= most);
    CHECK(b.errors() == before + 1u);  // said once
    if (code != LOGOS_ERR_NOT_READY) return;
    b.stage.rc.establish_code.store(LOGOS_OK);
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("list_conversations") == 1u; }));
    CHECK(b.stage.rc.handle(1).subscriptions() == kEvents);
}

void an_event_that_ends_alone_is_followed_again() {
    Backend b;
    b.stage.rc.handle(0).end_subscriptions(LOGOS_ERR_NOT_AUTHORISED);
    CHECK(eventually([&] { return b.stage.rc.handle(0).subscriptions() == kEvents; }));
    CHECK(b.stage.rc.handle_count() == 1u);
    CHECK(eventually([&] { return b.stage.rc.handle(0).count("list_conversations") == 2u; }));
}

// One of them ends and the others live: the old ones go before the first new one is asked for, so nothing is told twice.
void the_old_subscriptions_go_first() {
    Backend b;
    Handle& h = b.stage.rc.handle(0);
    b.stage.rc.subscribe_code.store(LOGOS_ERR_NOT_READY);  // the first new one is refused
    logos_subscription_id_t one = 0;
    logos_subscription_end_handler_t tell = nullptr;
    void* to = nullptr;
    {
        std::lock_guard<std::mutex> lock(h.mu);
        one = h.subs.begin()->first;
        h.subs.erase(one);
        tell = h.sub_end_cb;
        to = h.sub_end_ud;
    }
    tell(one, LOGOS_ERR_MODULE, to);
    CHECK(eventually([&] { return h.subscriptions() == 0u; }));
    b.stage.rc.subscribe_code.store(LOGOS_OK);
    CHECK(eventually([&] { return h.subscriptions() == kEvents; }));
    CHECK(eventually([&] { return h.count("list_conversations") == 2u; }));  // what came in between is read
}

// The Runtime refuses the renewal twice in the last seconds and grants the open after the end: the person hears nothing.
void a_refused_renewal_is_no_outage() {
    Backend b;
    const std::size_t before = b.errors();
    b.stage.rc.renew_code.store(LOGOS_ERR_NOT_READY);
    b.stage.rc.advance(57'000u);  // of 60 s
    CHECK(eventually([&] { return b.stage.rc.renews.load() == 1; }));
    b.stage.rc.advance(1'000u);  // past the lease's own pause, a quarter of what was left
    CHECK(eventually([&] { return b.stage.rc.renews.load() == 2; }));
    b.route_ends();
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("list_conversations") == 1u; }));
    CHECK(b.stage.rc.handle(1).subscriptions() == kEvents);
    CHECK(b.errors() == before);
}

// The rules refuse one event: the others go on, and a new route is asked for it again.
void a_refused_event_stops_no_other() {
    Backend b("chat.display_name_changed_event");
    CHECK(b.errors() == 0u);
    b.message_arrives(0);
    CHECK(eventually([&] { return b.stage.rc.handle(0).count("get_message") == 1u; }));
    b.route_ends();
    CHECK(eventually([&] { return b.stage.rc.handle(1).subscriptions() == kEvents - 1u; }));
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("list_conversations") == 1u; }));
    const int before = b.stage.rc.subscribes.load();
    b.route_ends();
    CHECK(eventually([&] { return b.stage.rc.handle(2).subscriptions() == kEvents - 1u; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(b.stage.rc.subscribes.load() - before >= static_cast<int>(2u * kEvents - 1u));  // carried, then asked for
    CHECK(b.stage.rc.handle(2).subscriptions() == kEvents - 1u);
}

// The person sends while the route is over: one message, on the new route.
void a_message_sent_after_the_end_goes_once() {
    Backend b;
    b.route_ends();
    auto sent = b.client->send_message("c-1", "hello");
    CHECK(sent.ok && sent.value == 7u);
    CHECK(b.stage.rc.handle(0).count("send_message") + b.stage.rc.handle(1).count("send_message") == 1u);
    CHECK(eventually([&] { return b.stage.rc.handle(1).subscriptions() == kEvents; }));
    CHECK(eventually([&] { return b.stage.rc.handle(1).count("list_conversations") >= 1u; }));
}

// chat_module answers nothing: the module's destroy does not wait for it.
void the_stop_is_prompt() {
    auto b = std::make_unique<Backend>();
    b->stage.rc.set_respond([](std::string_view, std::size_t) { return held(); });
    b->route_ends();
    CHECK(eventually([&] { return b->stage.rc.handle(1).holds("status"); }));
    const auto start = std::chrono::steady_clock::now();
    b.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

}  // namespace

int main() {
    the_route_is_renewed_before_its_end();
    a_message_arrives_after_the_end_without_a_call();
    a_refused_route_is_asked_for_with_pauses(LOGOS_ERR_NOT_READY, 3);
    a_refused_route_is_asked_for_with_pauses(LOGOS_ERR_NOT_AUTHORISED, 2);
    an_event_that_ends_alone_is_followed_again();
    the_old_subscriptions_go_first();
    a_refused_renewal_is_no_outage();
    a_refused_event_stops_no_other();
    a_message_sent_after_the_end_goes_once();
    the_stop_is_prompt();
    std::cout << "CHAT_ROUTE_TESTS_OK\n";
}
