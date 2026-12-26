#include "chat_ui_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <set>
#include <utility>
#include <variant>

namespace chat_ui_backend {

namespace {

inline constexpr std::size_t kPreviewMaxChars = 160u;
// [G1035] get_message_texts_to_show and get_conversation_texts_to_show take 1 to 64 keys.
inline constexpr std::size_t kTextsBatchMax = 64u;
// [IMPL] chat_module's largest page, and a bound on the pages one walk reads.
inline constexpr std::uint16_t kPageLimit = 256u;
inline constexpr std::size_t kMaxPages = 4096u;
// [IMPL] How soon the start is tried again after chat_module did not answer.
inline constexpr std::chrono::milliseconds kStartBackoffFirst{250};
inline constexpr std::chrono::milliseconds kStartBackoffMax{5000};

// How often the route to chat_module is looked after [ROUTE-LEASE R6].
inline constexpr std::chrono::milliseconds kKeepRoute{1000};
// The pauses after `refusals` failures in a row. A denial does not pass by itself: soon it is asked for rarely. All else
// is asked for every 30 s as long as the backend runs, another contract too: no person can wake this backend, and a
// chat_module with the right contract is found then.
std::chrono::milliseconds route_pause(const std::string& code, unsigned refusals) {
    constexpr std::array<std::chrono::seconds, 6> kDenied{std::chrono::seconds{2},   std::chrono::seconds{10},
                                                          std::chrono::seconds{60},  std::chrono::seconds{120},
                                                          std::chrono::seconds{240}, std::chrono::seconds{300}};
    constexpr std::array<std::chrono::seconds, 6> kElse{std::chrono::seconds{1}, std::chrono::seconds{2},
                                                        std::chrono::seconds{4}, std::chrono::seconds{8},
                                                        std::chrono::seconds{16}, std::chrono::seconds{30}};
    const std::size_t i = std::min<std::size_t>(refusals == 0u ? 0u : refusals - 1u, 5u);
    return code == "not-authorised" ? kDenied[i] : kElse[i];
}

template <class T>
concept HasFailureField = requires(T t) { t.failure; };

template <class Resp, class Fn>
Resp make_ok_resp(Fn&& fill) {
    Resp resp;
    using Var = decltype(resp.arm);
    using T0 = std::variant_alternative_t<0, Var>;
    if constexpr (!HasFailureField<T0>) {
        auto& ok = resp.arm.template emplace<0>();
        fill(ok);
    } else {
        auto& ok = resp.arm.template emplace<1>();
        fill(ok);
    }
    return resp;
}

template <class Resp>
Resp make_err_resp(const std::string& code, const std::string& detail = {}) {
    ::chat_ui::Failure f;
    f.code = code.empty() ? "internal" : clamp_utf8_bytes(code, 64u);
    if (!detail.empty()) {
        f.detail = clamp_utf8_bytes(detail, 1024u);
    }
    Resp resp;
    using Var = decltype(resp.arm);
    using T0 = std::variant_alternative_t<0, Var>;
    if constexpr (HasFailureField<T0>) {
        resp.arm.template emplace<0>().failure = std::move(f);
    } else {
        resp.arm.template emplace<1>().failure = std::move(f);
    }
    return resp;
}

// chat_module's failure detail, else its code. An error entry takes it as its reason: chat_module's
// contract puts no text a person wrote in it [G1035].
std::string format_client_error(const ClientError& err) {
    if (!err.detail.empty()) return err.detail;
    return err.code;
}

std::string failure_line(const std::string& action, const std::string& reason) {
    return reason.empty() ? action + ": the chat module gave no reason" : action + ": " + reason;
}

std::uint32_t parse_delivery_state(std::string_view s, bool& valid) noexcept {
    valid = true;
    if (s == "online") return kStatusOnline;
    if (s == "initialising") return kStatusInitialising;
    if (s == "offline") return kStatusOffline;
    if (s == "error") return kStatusError;
    if (s == "stopped") return kStatusStopped;
    valid = false;
    return kStatusStopped;
}

std::string message_sender_label(bool is_me, const std::string& raw_sender) {
    if (is_me) return "Me";
    return raw_sender.empty() ? "Peer" : identity::short_label(raw_sender);
}

// Cuts `s` to at most `max_bytes` without splitting a character. The bytes past the cut stay in the
// buffer, which a wipe zeroes to its capacity.
void clamp_in_place(std::string& s, std::size_t max_bytes) {
    if (s.size() <= max_bytes) return;
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    s.resize(cut);
}

// [G1035; Fable A4] Moves `src` into `dst`, wiping what `dst` held and what the move leaves in
// `src`. Answers whether the text changed.
bool set_text(SensitiveText& dst, std::string& src) {
    const bool changed = dst.reveal() != src;
    ::logos::sdk::wipe(dst.reveal());
    dst.reveal() = std::move(src);
    ::logos::sdk::wipe(src);
    return changed;
}

// Copies a text into a marked response's field, absent when the text is empty. The response is
// wiped by the SDK once it is encoded (MODULE-KIT.md §5).
void put_text(std::optional<std::string>& dst, const std::string& src, std::size_t max_bytes, bool simplify) {
    if (src.empty()) return;
    std::string& out = dst.emplace();
    if (simplify) {
        simplify_whitespace_into(src, out);
    } else {
        out = src;
    }
    clamp_in_place(out, max_bytes);
}

std::vector<::chat_ui::Error_entry> to_wire_errors(const std::vector<ErrorLog::Entry>& entries) {
    std::vector<::chat_ui::Error_entry> out;
    out.reserve(entries.size());
    for (const auto& e : entries) {
        ::chat_ui::Error_entry row;
        row.when = clamp_utf8_bytes(e.when, 32u);
        row.message = clamp_utf8_bytes(e.message, 2048u);
        row.count = e.count;
        out.push_back(std::move(row));
    }
    return out;
}

void append_log_runs(std::vector<::chat_ui::Log_run>& out,
                     const std::string& writer,
                     const std::string& announced_path) {
    const auto runs = list_session_log_runs(announced_path);
    const std::string current_stamp = runs.empty() ? std::string{} : runs.front().stamp;
    for (const auto& run : runs) {
        ::chat_ui::Log_run row;
        row.writer = clamp_utf8_bytes(writer, 64u);
        row.label = clamp_utf8_bytes(run_label(run.stamp), 128u);
        row.size_label = clamp_utf8_bytes(human_size(run.bytes), 64u);
        row.total_files = static_cast<std::uint32_t>(run.paths.size());
        row.path = run.paths.empty() ? std::string{} : clamp_utf8_bytes(run.paths.back(), 4096u);
        std::string joined;
        for (std::size_t i = 0; i < run.paths.size(); ++i) {
            if (i > 0) joined.push_back('\n');
            joined += run.paths[i];
        }
        row.paths = clamp_utf8_bytes(std::move(joined), 65536u);
        row.stamp = clamp_utf8_bytes(run.stamp, 64u);
        row.current = (run.stamp == current_stamp);
        out.push_back(std::move(row));
    }
}

}  // namespace

ChatUiEngine::ChatUiEngine(std::shared_ptr<IChatClient> client,
                           EngineCallbacks callbacks,
                           std::function<std::int64_t()> clock_fn)
    : client_(std::move(client)),
      callbacks_(std::move(callbacks)),
      clock_fn_(std::move(clock_fn)) {
    state_.chat_status = kStatusStopped;
    state_.my_account_name_saving = false;
    state_.current_is_group = false;
    state_.current_avatar_ramp = 0u;
    state_.num_members = 0u;
    state_.num_pending_members = 0u;
    state_.current_history_only = false;
    state_.debug_data_shown = false;

    if (callbacks_.on_conversations_delta) {
        conversations_.bind_raw_publisher(callbacks_.on_conversations_delta,
                                          "chat_ui.conversations_delta_event");
    }
    if (callbacks_.on_messages_delta) {
        messages_.bind_raw_publisher(callbacks_.on_messages_delta, "chat_ui.messages_delta_event");
    }
    if (callbacks_.on_members_delta) {
        members_.bind_raw_publisher(callbacks_.on_members_delta, "chat_ui.members_delta_event");
    }

    worker_thread_ = std::thread([this] { worker_loop(); });

    if (client_) {
        ChatEventSink sink;
        sink.on_message_received = [this](const ChatMessageReceivedEv& ev) { on_message_received(ev); };
        sink.on_message_sent = [this](const ChatMessageSentEv& ev) { on_message_sent(ev); };
        sink.on_message_delivered = [this](const ChatMessageDeliveredEv& ev) { on_message_delivered(ev); };
        sink.on_conversation_created = [this](const ChatConversationCreatedEv& ev) {
            on_conversation_created(ev);
        };
        sink.on_conversation_updated = [this](const std::string& id) { on_conversation_updated(id); };
        sink.on_members_changed = [this](const std::string& id) { on_members_changed(id); };
        sink.on_conversation_deleted = [this](const std::string& id) { on_conversation_deleted(id); };
        sink.on_delivery_state_changed = [this](const ChatDeliveryStateChangedEv& ev) {
            on_delivery_state_changed(ev);
        };
        sink.on_display_name_changed = [this](const ChatDisplayNameChangedEv& ev) {
            on_display_name_changed(ev);
        };
        sink.on_events_missed = [this] { enqueue_async([this] { read_again(); }); };
        client_->set_event_sink(std::move(sink));
    }
}

ChatUiEngine::~ChatUiEngine() { shutdown(); }

void ChatUiEngine::shutdown() noexcept {
    bool join = false;
    {
        std::lock_guard<std::mutex> lock(worker_mu_);
        if (!worker_stopping_) {
            worker_stopping_ = true;
            worker_queue_.clear();
            start_pending_ = false;
            join = true;
        }
    }
    worker_cv_.notify_all();
    if (join && worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_idle_cv_.notify_all();

    // [G1035; Fable A4] At destroy the lists go, and with them the texts, which their records'
    // `SensitiveText`s wipe.
    std::lock_guard<std::mutex> lock(mu_);
    conv_items_.clear();
    msg_items_.clear();
    msg_convo_id_.clear();
}

void ChatUiEngine::enqueue_async(std::function<void()> task) {
    if (!task) return;
    {
        std::lock_guard<std::mutex> lock(worker_mu_);
        if (worker_stopping_) return;
        worker_queue_.push_back(std::move(task));
    }
    worker_cv_.notify_one();
}

void ChatUiEngine::worker_loop() {
    while (true) {
        std::function<void()> task;
        bool run_start = false;
        bool run_keep = false;
        {
            std::unique_lock<std::mutex> lock(worker_mu_);
            while (true) {
                if (worker_stopping_) return;
                if (start_pending_ && std::chrono::steady_clock::now() >= start_due_) {
                    // A due start goes first, so the lists exist before the events that follow.
                    start_pending_ = false;
                    run_start = true;
                    break;
                }
                if (!worker_queue_.empty()) {
                    task = std::move(worker_queue_.front());
                    worker_queue_.pop_front();
                    break;
                }
                if (started_ && std::chrono::steady_clock::now() >= keep_due_) {
                    run_keep = true;
                    break;
                }
                if (start_pending_) {
                    worker_cv_.wait_until(lock, start_due_);
                } else if (started_) {
                    worker_cv_.wait_until(lock, keep_due_);
                } else {
                    worker_cv_.wait(lock);
                }
            }
            worker_busy_ = true;
        }
        try {
            if (run_start) {
                start_attempt();
            } else if (run_keep) {
                keep_route();
            } else {
                task();
            }
        } catch (...) {
            // Isolate background tasks from terminating the module host.
        }
        task = nullptr;
        {
            std::lock_guard<std::mutex> lock(worker_mu_);
            worker_busy_ = false;
        }
        worker_idle_cv_.notify_all();
    }
}

void ChatUiEngine::drain_async_tasks() {
    std::unique_lock<std::mutex> lock(worker_mu_);
    worker_idle_cv_.wait(lock, [this] {
        const bool start_due = start_pending_ && std::chrono::steady_clock::now() >= start_due_;
        return worker_stopping_ || (worker_queue_.empty() && !worker_busy_ && !start_due);
    });
}

// ── Start-up [G1035] ─────────────────────────────────────────────────────────

void ChatUiEngine::start() {
    if (!client_) return;
    {
        // [IMPL] No event yet: `_init` has not returned, so no view reads the state but by
        // get_view_state.
        std::lock_guard<std::mutex> lock(mu_);
        if (!chat_ready_ && state_.chat_status == kStatusStopped) {
            state_.chat_status = kStatusInitialising;
        }
    }
    schedule_start(std::chrono::milliseconds{0});
}

void ChatUiEngine::schedule_start(std::chrono::milliseconds delay) {
    {
        std::lock_guard<std::mutex> lock(worker_mu_);
        if (worker_stopping_) return;
        const auto due = std::chrono::steady_clock::now() + delay;
        if (!start_pending_ || due < start_due_) start_due_ = due;
        start_pending_ = true;
    }
    worker_cv_.notify_all();
}

void ChatUiEngine::note_start_problem(const std::string& problem) {
    // [IMPL] A start asked again reports a reason once, not on every attempt.
    if (problem == last_start_problem_) return;
    last_start_problem_ = problem;
    report_error(problem);
}

void ChatUiEngine::start_attempt() {
    if (!client_) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (initial_snapshot_done_) return;
    }
    auto retry = [this] {
        start_backoff_ = start_backoff_.count() == 0 ? kStartBackoffFirst
                                                     : std::min(start_backoff_ * 2, kStartBackoffMax);
        schedule_start(start_backoff_);
    };

    // The events are followed first, so the state read here is not older than those that follow it.
    if (auto kept = client_->keep_route(); !kept.ok) {
        note_start_problem(failure_line("Could not reach the chat module", format_client_error(kept.error)));
        retry();
        return;
    }
    auto st = client_->status();
    if (!st.ok) {
        note_start_problem(failure_line("Could not reach the chat module", format_client_error(st.error)));
        retry();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        chat_ready_ = true;
    }
    bool became_online = false;
    (void)apply_delivery_state({st.value.delivery_state, st.value.detail}, became_online);

    bool open_logs = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        open_logs = !logs_opened_;
        logs_opened_ = true;
    }
    if (open_logs) open_run_logs();

    // Until libchat's client is up, chat_module answers these with account-error: ask again.
    std::optional<std::string> problem = refresh_my_address();
    if (!problem) problem = rehydrate_conversations();
    if (problem) {
        note_start_problem(*problem);
        retry();
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        initial_snapshot_done_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(worker_mu_);
        start_pending_ = false;  // a delivery event that asked for another attempt meanwhile
        started_ = true;
        keep_due_ = std::chrono::steady_clock::now() + kKeepRoute;
    }
    start_backoff_ = std::chrono::milliseconds{0};
    last_start_problem_.clear();
}

void ChatUiEngine::keep_route() {
    auto pause = kKeepRoute;
    if (auto kept = client_->keep_route(); kept.ok) {
        route_refusals_ = 0;
    } else {
        pause = route_pause(kept.error.code, ++route_refusals_);
        // A route that is back at the next look is no news for the person.
        if (route_refusals_ == 2) {
            report_error(failure_line("Could not reach the chat module", format_client_error(kept.error)));
        }
    }
    std::lock_guard<std::mutex> lock(worker_mu_);
    keep_due_ = std::chrono::steady_clock::now() + pause;
}

// Everything the view shows of chat_module's, after a gap in its events.
void ChatUiEngine::read_again() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!initial_snapshot_done_) return;  // the start reads all this
    }
    if (auto st = client_->status(); st.ok) {
        bool became_online = false;
        (void)apply_delivery_state({st.value.delivery_state, st.value.detail}, became_online);
    }
    read_lists_again();
}

void ChatUiEngine::read_lists_again() {
    rehydrate_and_report();
    std::string convo_id;
    {
        std::lock_guard<std::mutex> lock(mu_);
        convo_id = state_.current_conversation_id;
        if (convo_id.empty()) return;
        state_.loaded_conversation_id.clear();
    }
    {
        ::chat_ui::View_state_changed_event clear_ev;
        clear_ev.loaded_conversation_id = std::string{};
        emit_state_change(clear_ev);
    }
    (void)show_conversation_messages(convo_id);
    (void)refresh_members();
}

std::int64_t ChatUiEngine::now_ms() const {
    return clock_fn_ ? clock_fn_() : time_format::now_ms();
}

bool ChatUiEngine::delivery_running_locked() const noexcept {
    return state_.chat_status == kStatusOnline || state_.chat_status == kStatusOffline;
}

void ChatUiEngine::emit_state_change(const ::chat_ui::View_state_changed_event& ev) const {
    if (callbacks_.on_view_state_changed) {
        callbacks_.on_view_state_changed(ev);
    }
}

void ChatUiEngine::report_error(const std::string& message) {
    const std::string line = clamp_utf8_bytes(simplify_whitespace(message), 2048u);
    if (line.empty()) return;

    ::chat_ui::View_state_changed_event state_ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        error_log_.add(line, now_ms());
        state_.errors = to_wire_errors(error_log_.published());
        state_ev.errors = state_.errors;
    }
    emit_state_change(state_ev);
    if (callbacks_.on_error) {
        ::chat_ui::Error_event err_ev;
        err_ev.message = line;
        callbacks_.on_error(err_ev);
    }
}

// An error entry names the action and takes chat_module's failure detail as its reason, never a
// text a person wrote [G1035; Fable C6].
void ChatUiEngine::report_failure(const std::string& action, const std::string& reason) {
    report_error(failure_line(action, reason));
}

// ── View state & snapshots ───────────────────────────────────────────────────

::chat_ui::Get_view_state_response ChatUiEngine::get_view_state() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

::chat_ui::Conversations_snapshot_response ChatUiEngine::conversations_snapshot(
    const ::chat_ui::Conversations_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto snap = conversations_.snapshot(req.offset.value_or(0u), req.limit.value_or(0u));
    ::chat_ui::Conversations_snapshot_response resp;
    resp.revision = snap.revision;
    resp.total = snap.total_count;
    resp.rows = snap.rows;
    return resp;
}

::chat_ui::Messages_snapshot_response ChatUiEngine::messages_snapshot(
    const ::chat_ui::Messages_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto snap = messages_.snapshot(req.offset.value_or(0u), req.limit.value_or(0u));
    ::chat_ui::Messages_snapshot_response resp;
    resp.revision = snap.revision;
    resp.total = snap.total_count;
    resp.rows = snap.rows;
    return resp;
}

::chat_ui::Members_snapshot_response ChatUiEngine::members_snapshot(
    const ::chat_ui::Members_snapshot_request& req) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto snap = members_.snapshot(req.offset.value_or(0u), req.limit.value_or(0u));
    ::chat_ui::Members_snapshot_response resp;
    resp.revision = snap.revision;
    resp.total = snap.total_count;
    resp.rows = snap.rows;
    return resp;
}

// ── Marked texts to show [G1035] ─────────────────────────────────────────────

::chat_ui::Get_message_texts_to_show_response ChatUiEngine::get_message_texts_to_show(
    const ::chat_ui::Get_message_texts_to_show_request& req) const {
    using Resp = ::chat_ui::Get_message_texts_to_show_response;
    if (req.seqs.empty() || req.seqs.size() > kTextsBatchMax) {
        return make_err_resp<Resp>("invalid-argument", "seqs holds 1 to 64 seqs");
    }
    std::lock_guard<std::mutex> lock(mu_);
    return make_ok_resp<Resp>([&](auto& ok) {
        // [Fable A5] Only the thread the backend holds answers; a seq it does not hold is left out.
        if (req.conversation_id.empty() || req.conversation_id != msg_convo_id_) return;
        ok.texts.reserve(req.seqs.size());  // no reallocation leaves a copy behind
        for (const std::uint64_t seq : req.seqs) {
            const bool answered = std::any_of(ok.texts.begin(), ok.texts.end(),
                                              [seq](const auto& t) { return t.seq == seq; });
            if (answered) continue;
            for (const auto& item : msg_items_) {
                if (item.seq != seq) continue;
                auto& text = ok.texts.emplace_back();
                text.seq = seq;
                text.content = item.content.reveal();
                clamp_in_place(text.content, 65536u);
                break;
            }
        }
    });
}

::chat_ui::Get_conversation_texts_to_show_response ChatUiEngine::get_conversation_texts_to_show(
    const ::chat_ui::Get_conversation_texts_to_show_request& req) const {
    using Resp = ::chat_ui::Get_conversation_texts_to_show_response;
    if (req.conversation_ids.empty() || req.conversation_ids.size() > kTextsBatchMax) {
        return make_err_resp<Resp>("invalid-argument", "conversation_ids holds 1 to 64 ids");
    }
    std::lock_guard<std::mutex> lock(mu_);
    return make_ok_resp<Resp>([&](auto& ok) {
        ok.conversations.reserve(req.conversation_ids.size());
        for (const auto& id : req.conversation_ids) {
            const bool answered =
                std::any_of(ok.conversations.begin(), ok.conversations.end(),
                            [&id](const auto& c) { return c.conversation_id == id; });
            if (answered) continue;
            const int idx = find_conversation_index_locked(id);
            if (idx < 0) continue;  // [Fable A5] an id the backend does not hold is left out
            const auto& item = conv_items_[static_cast<std::size_t>(idx)];
            auto& texts = ok.conversations.emplace_back();
            texts.conversation_id = clamp_utf8_bytes(item.conversation_id, 256u);
            put_text(texts.display_name, conversation_display_name(item), 512u, true);
            put_text(texts.description, item.description.reveal(), 1024u, false);
            put_text(texts.preview, item.preview.reveal(), 640u, true);
        }
    });
}

// ── Model helpers (caller holds mu_) ─────────────────────────────────────────

// A nickname, else a group's name. A direct conversation without a nickname has none: the view
// shows its peer_label [G1035].
const std::string& ChatUiEngine::conversation_display_name(const ConversationRecord& item) {
    return item.nickname.reveal().empty() ? item.name.reveal() : item.nickname.reveal();
}

std::string ChatUiEngine::conversation_face(const ConversationRecord& item) {
    return item.peer.empty() ? item.conversation_id : item.peer;
}

// Published with the account, so not marked, as a message row's sender_name is not. The view shows
// it when the conversation has no nickname [G1035].
std::string ChatUiEngine::peer_name_locked(const ConversationRecord& item) const {
    if (item.is_group || item.peer.empty()) return {};
    return clamp_utf8_bytes(names_.name(item.peer), 256u);
}

// [Fable A2] A count the backend keeps, one for all conversations, so a value is never given twice
// and a view's texts for a conversation re-made under the same id are read again [IMPL].
void ChatUiEngine::raise_texts_revision_locked(ConversationRecord& item) {
    item.texts_revision = ++texts_revision_counter_;
}

::chat_ui::Conversation_row ChatUiEngine::build_conversation_row_locked(const ConversationRecord& item,
                                                                        std::int64_t now) const {
    const std::string face = conversation_face(item);
    ::chat_ui::Conversation_row row;
    row.conversation_id = clamp_utf8_bytes(item.conversation_id, 256u);
    row.last_activity = item.last_activity_ms > 0 ? static_cast<std::uint64_t>(item.last_activity_ms) : 0u;
    row.unread_total = item.unread_total;
    row.is_group = item.is_group;
    row.last_activity_display =
        clamp_utf8_bytes(time_format::last_activity_label(item.last_activity_ms, now), 64u);
    row.avatar_initials = clamp_utf8_bytes(identity::initials(face), 16u);
    row.avatar_ramp = identity::avatar_ramp(identity::short_label(face));
    row.history_only = item.history_only;
    row.peer_label = item.peer.empty() ? std::string{} : clamp_utf8_bytes(identity::short_label(item.peer), 64u);
    row.peer_name = peer_name_locked(item);
    row.texts_revision = item.texts_revision;
    return row;
}

void ChatUiEngine::sort_and_publish_conversations_locked() {
    // Active sessions first (history_only == false), then previous sessions (history_only == true);
    // within each group, descending by last_activity_ms (newest first).
    std::stable_sort(conv_items_.begin(), conv_items_.end(),
                     [](const ConversationRecord& a, const ConversationRecord& b) {
                         if (a.history_only != b.history_only) return !a.history_only;
                         return a.last_activity_ms > b.last_activity_ms;
                     });
    const std::int64_t now = now_ms();
    std::vector<::chat_ui::Conversation_row> rows;
    rows.reserve(conv_items_.size());
    for (const auto& item : conv_items_) {
        rows.push_back(build_conversation_row_locked(item, now));
    }
    conversations_.reset(std::move(rows));
}

int ChatUiEngine::find_conversation_index_locked(const std::string& convo_id) const {
    for (std::size_t i = 0; i < conv_items_.size(); ++i) {
        if (conv_items_[i].conversation_id == convo_id) return static_cast<int>(i);
    }
    return -1;
}

bool ChatUiEngine::sync_current_conversation_meta_locked(::chat_ui::View_state_changed_event& ev) {
    const int idx = find_conversation_index_locked(state_.current_conversation_id);
    bool is_group = false;
    bool history_only = false;
    std::string protocol;
    std::string peer_addr;
    std::string peer_label;
    std::string peer_name;
    std::string avatar_initials;
    std::uint32_t avatar_ramp = 0u;

    if (idx >= 0) {
        const auto& item = conv_items_[static_cast<std::size_t>(idx)];
        const std::string face = conversation_face(item);
        is_group = item.is_group;
        history_only = item.history_only;
        protocol = clamp_utf8_bytes(item.protocol, 64u);
        peer_addr = clamp_utf8_bytes(item.peer, 256u);
        peer_label = item.peer.empty() ? std::string{} : clamp_utf8_bytes(identity::short_label(item.peer), 64u);
        peer_name = peer_name_locked(item);
        avatar_initials = clamp_utf8_bytes(identity::initials(face), 16u);
        avatar_ramp = identity::avatar_ramp(identity::short_label(face));
    }

    bool changed = false;
    if (state_.current_is_group != is_group) {
        state_.current_is_group = is_group;
        ev.current_is_group = is_group;
        changed = true;
    }
    if (state_.current_history_only != history_only) {
        state_.current_history_only = history_only;
        ev.current_history_only = history_only;
        changed = true;
    }
    if (state_.current_protocol != protocol) {
        state_.current_protocol = protocol;
        ev.current_protocol = protocol;
        changed = true;
    }
    if (state_.current_peer_address != peer_addr) {
        state_.current_peer_address = peer_addr;
        ev.current_peer_address = peer_addr;
        changed = true;
    }
    if (state_.current_peer_label != peer_label) {
        state_.current_peer_label = peer_label;
        ev.current_peer_label = peer_label;
        changed = true;
    }
    if (state_.current_peer_name != peer_name) {
        state_.current_peer_name = peer_name;
        ev.current_peer_name = peer_name;
        changed = true;
    }
    if (state_.current_avatar_initials != avatar_initials) {
        state_.current_avatar_initials = avatar_initials;
        ev.current_avatar_initials = avatar_initials;
        changed = true;
    }
    if (state_.current_avatar_ramp != avatar_ramp) {
        state_.current_avatar_ramp = avatar_ramp;
        ev.current_avatar_ramp = avatar_ramp;
        changed = true;
    }
    return changed;
}

::chat_ui::Message_row ChatUiEngine::build_message_row_locked(std::size_t idx, std::int64_t now) const {
    const auto& item = msg_items_[idx];
    const std::size_t older = idx + 1u;
    const bool has_older = older < msg_items_.size();
    const bool same_day_as_older =
        has_older && time_format::same_local_day(item.timestamp_ms, msg_items_[older].timestamp_ms);
    const bool same_sender =
        has_older && item.sender == msg_items_[older].sender && item.is_me == msg_items_[older].is_me &&
        same_day_as_older;
    const bool show_day_sep = !has_older || !same_day_as_older;

    const std::string slabel = message_sender_label(item.is_me, item.sender);

    ::chat_ui::Message_row row;
    row.seq = item.seq;
    row.sender = clamp_utf8_bytes(slabel, 256u);
    row.timestamp = item.timestamp_ms > 0 ? static_cast<std::uint64_t>(item.timestamp_ms) : 0u;
    row.is_me = item.is_me;
    row.same_sender_as_previous = same_sender;
    row.show_day_separator = show_day_sep;
    row.day_label = clamp_utf8_bytes(time_format::day_label(item.timestamp_ms, now), 64u);
    row.time_display = clamp_utf8_bytes(time_format::short_time(item.timestamp_ms), 64u);
    row.avatar_initials = clamp_utf8_bytes(identity::initials(slabel), 16u);
    row.avatar_ramp = identity::avatar_ramp(slabel);
    row.delivered = item.delivered;
    row.sender_name = item.is_me ? std::string{} : clamp_utf8_bytes(names_.name(item.sender), 256u);
    return row;
}

void ChatUiEngine::publish_all_messages_locked() {
    const std::int64_t now = now_ms();
    std::vector<::chat_ui::Message_row> rows;
    rows.reserve(msg_items_.size());
    for (std::size_t i = 0; i < msg_items_.size(); ++i) {
        rows.push_back(build_message_row_locked(i, now));
    }
    messages_.reset(std::move(rows));
}

// [G1035; Fable A4] The thread's records go, and their texts with them; `convo_id` is the thread
// that follows.
void ChatUiEngine::drop_messages_locked(const std::string& convo_id) {
    msg_items_.clear();
    msg_convo_id_ = convo_id;
    messages_.reset({});
}

::chat_ui::Member_row ChatUiEngine::build_member_row_locked(const MemberRecord& item) const {
    ::chat_ui::Member_row row;
    row.address = clamp_utf8_bytes(item.address, 256u);
    row.label = item.address.empty()
                    ? std::string("unknown_account")
                    : clamp_utf8_bytes(identity::short_label(item.address), 64u);
    row.is_self = item.is_self;
    row.pending = item.pending;
    row.avatar_initials = clamp_utf8_bytes(identity::initials(item.address), 16u);
    row.avatar_ramp = identity::avatar_ramp(identity::short_label(item.address));
    row.account_name = clamp_utf8_bytes(names_.name(item.address), 256u);
    return row;
}

bool ChatUiEngine::member_committed_locked(const std::string& address) const {
    for (const auto& m : member_items_) {
        if (!m.pending && m.address == address) return true;
    }
    return false;
}

// ── Name book propagation ────────────────────────────────────────────────────

// A display name is published with the account, so it is no marked text: it reaches the message
// and member rows, a direct conversation's row as peer_name, and the thread header. It does not
// raise texts_revision [G1035].
void ChatUiEngine::record_display_name(const std::string& address, const std::string& display_name) {
    ::chat_ui::View_state_changed_event state_ev;
    bool state_dirty = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!names_.record(address, display_name)) return;

        const std::int64_t now = now_ms();

        for (std::size_t i = 0; i < msg_items_.size(); ++i) {
            if (!msg_items_[i].is_me && msg_items_[i].sender == address) {
                messages_.update(i, build_message_row_locked(i, now), {"sender_name"});
            }
        }

        for (std::size_t i = 0; i < member_items_.size(); ++i) {
            if (member_items_[i].address == address) {
                members_.update(i, build_member_row_locked(member_items_[i]), {"account_name"});
            }
        }

        for (std::size_t i = 0; i < conv_items_.size(); ++i) {
            if (!conv_items_[i].is_group && conv_items_[i].peer == address) {
                conversations_.update(i, build_conversation_row_locked(conv_items_[i], now), {"peer_name"});
            }
        }
        if (sync_current_conversation_meta_locked(state_ev)) state_dirty = true;

        if (!state_.my_address.empty() && state_.my_address == address) {
            const std::string my_name = clamp_utf8_bytes(names_.name(address), 256u);
            if (state_.my_account_name != my_name) {
                state_.my_account_name = my_name;
                state_ev.my_account_name = my_name;
                state_dirty = true;
            }
        }
    }
    if (state_dirty) emit_state_change(state_ev);
}

void ChatUiEngine::lookup_name_async(const std::string& address) {
    if (address.empty() || !client_) return;
    enqueue_async([this, address] {
        auto res = client_->get_display_name(address);
        if (!res.ok) {
            report_failure("Could not read a name", format_client_error(res.error));
            return;
        }
        record_display_name(address, res.value);
    });
}

// ── Module read helpers (never called holding mu_) ───────────────────────────

void ChatUiEngine::open_run_logs() {
    if (!client_) return;
    auto res = client_->get_log_path();
    if (!res.ok || res.value.empty()) {
        report_error("Failed to open this run's logs: the chat module opened none");
        return;
    }

    const std::string dir = clamp_utf8_bytes(parent_directory(res.value), 4096u);
    ::chat_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        module_log_path_ = res.value;
        state_.log_dir = dir;
        ev.log_dir = dir;
    }
    emit_state_change(ev);
    (void)refresh_session_logs();
}

std::optional<std::string> ChatUiEngine::refresh_my_address() {
    if (!client_) return std::nullopt;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!chat_ready_) return std::nullopt;
    }
    auto res = client_->get_address();
    if (!res.ok) return failure_line("Failed to get your address", format_client_error(res.error));
    if (res.value.empty()) return std::string("Failed to get your address: the chat module gave none");

    const std::string addr = clamp_utf8_bytes(res.value, 256u);
    const std::string lbl = clamp_utf8_bytes(identity::short_label(addr), 64u);
    const std::string init = clamp_utf8_bytes(identity::initials(addr), 16u);
    ::chat_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.my_address = addr;
        state_.my_label = lbl;
        state_.my_initials = init;
        state_.my_account_name = clamp_utf8_bytes(names_.name(addr), 256u);
        ev.my_address = state_.my_address;
        ev.my_label = state_.my_label;
        ev.my_initials = state_.my_initials;
        ev.my_account_name = state_.my_account_name;
    }
    emit_state_change(ev);
    lookup_name_async(addr);
    return std::nullopt;
}

std::optional<std::string> ChatUiEngine::rehydrate_conversations() {
    if (!client_) return std::nullopt;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!chat_ready_) return std::nullopt;
    }

    // [G1035; Fable C1] chat_module answers a page at a time.
    std::vector<ChatConversationInfo> listed;
    std::optional<std::uint64_t> after;
    for (std::size_t page = 0; page < kMaxPages; ++page) {
        auto res = client_->list_conversations(after, kPageLimit);
        if (!res.ok) return failure_line("Could not list conversations", format_client_error(res.error));
        for (auto& c : res.value.conversations) listed.push_back(std::move(c));
        if (!res.value.next || (after && *res.value.next == *after)) break;
        after = res.value.next;
    }

    std::vector<std::string> peers_to_lookup;
    ::chat_ui::View_state_changed_event ev;
    bool meta_changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        std::unordered_map<std::string, std::size_t> previous;
        for (std::size_t i = 0; i < conv_items_.size(); ++i) previous.emplace(conv_items_[i].conversation_id, i);

        const std::int64_t now = now_ms();
        std::vector<ConversationRecord> next;
        next.reserve(listed.size());

        for (auto& c : listed) {
            if (c.convo_id.empty()) continue;
            ConversationRecord rec;
            rec.conversation_id = c.convo_id;
            rec.nickname = std::move(c.nickname);
            rec.name = std::move(c.name);
            rec.description = std::move(c.description);
            rec.preview = std::move(c.preview);
            rec.last_activity_ms =
                c.last_activity_ms > 0u ? static_cast<std::int64_t>(c.last_activity_ms) : now;
            rec.is_group = (c.kind == "group");
            rec.history_only = c.history_only;
            rec.protocol = c.protocol.value_or("");
            rec.peer = c.peer.value_or("");

            bool same_texts = false;
            if (auto it = previous.find(rec.conversation_id); it != previous.end()) {
                const auto& old = conv_items_[it->second];
                rec.unread_total = old.unread_total;
                rec.unread_for_invite = old.unread_for_invite;
                same_texts = old.nickname == rec.nickname && old.name == rec.name &&
                             old.description == rec.description && old.preview == rec.preview;
                if (same_texts) rec.texts_revision = old.texts_revision;
            }
            if (!same_texts) raise_texts_revision_locked(rec);
            if (!rec.peer.empty()) {
                peers_to_lookup.push_back(rec.peer);
            }
            next.push_back(std::move(rec));
        }

        // [G1035; Fable A4] The records this reload drops are destroyed here, which wipes their texts.
        conv_items_ = std::move(next);
        sort_and_publish_conversations_locked();
        meta_changed = sync_current_conversation_meta_locked(ev);
    }

    if (meta_changed) emit_state_change(ev);
    for (const auto& peer : peers_to_lookup) {
        lookup_name_async(peer);
    }
    return std::nullopt;
}

void ChatUiEngine::rehydrate_and_report() {
    if (auto problem = rehydrate_conversations()) report_error(*problem);
}

bool ChatUiEngine::show_conversation_messages(const std::string& convo_id) {
    std::uint64_t load_seq = 0u;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (convo_id.empty() || !chat_ready_ || !client_) {
            drop_messages_locked(convo_id);
            return true;
        }
        load_seq = ++thread_load_seq_;
    }

    // [G1035; Fable C1] Newest page first, then back through `before` while chat_module holds older
    // messages. Kept newest first, as the list shows them.
    std::vector<ChatMessageInfo> loaded;
    std::optional<std::uint64_t> before;
    for (std::size_t page = 0; page < kMaxPages; ++page) {
        auto res = client_->get_messages(convo_id, before, kPageLimit);
        if (!res.ok) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (load_seq != thread_load_seq_ || convo_id != state_.current_conversation_id) return true;
            }
            report_failure("Could not load messages", format_client_error(res.error));
            return false;
        }
        auto& msgs = res.value.messages;
        if (msgs.empty()) break;
        const std::uint64_t oldest = msgs.front().seq;
        for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) loaded.push_back(std::move(*it));
        if (!res.value.older || (before && oldest >= *before)) break;
        before = oldest;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (load_seq != thread_load_seq_ || convo_id != state_.current_conversation_id) return true;
        }
    }

    std::set<std::string> senders;
    ::chat_ui::View_state_changed_event ev;
    bool emit_ev = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (load_seq != thread_load_seq_ || convo_id != state_.current_conversation_id) return true;

        const std::int64_t now = now_ms();
        const std::uint64_t newest_loaded = loaded.empty() ? 0u : loaded.front().seq;
        std::vector<MessageRecord> next;
        next.reserve(loaded.size() + msg_items_.size());
        // Messages that events added while the load was on its way, newer than it read [G1035].
        if (msg_convo_id_ == convo_id) {
            for (auto& m : msg_items_) {
                if (m.seq <= newest_loaded) break;
                next.push_back(std::move(m));
            }
        }
        for (auto& info : loaded) {
            MessageRecord rec;
            rec.seq = info.seq;
            rec.sender = info.from_self ? std::string{} : info.sender.value_or("");
            rec.content = std::move(info.content);
            rec.timestamp_ms = info.timestamp_ms > 0u ? static_cast<std::int64_t>(info.timestamp_ms) : now;
            rec.is_me = info.from_self;
            rec.delivered = info.delivered;
            if (!rec.sender.empty()) senders.insert(rec.sender);
            next.push_back(std::move(rec));
        }

        // [G1035; Fable A4] The records this reload drops are destroyed here, which wipes their texts.
        msg_items_ = std::move(next);
        msg_convo_id_ = convo_id;
        publish_all_messages_locked();
        if (state_.loaded_conversation_id != convo_id) {
            state_.loaded_conversation_id = clamp_utf8_bytes(convo_id, 256u);
            ev.loaded_conversation_id = state_.loaded_conversation_id;
            emit_ev = true;
        }
    }

    if (emit_ev) emit_state_change(ev);
    for (const auto& s : senders) {
        lookup_name_async(s);
    }
    return true;
}

void ChatUiEngine::refresh_debug_data_after(const std::string& convo_id) {
    bool shown = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        shown = state_.debug_data_shown;
    }
    if (!shown) return;
    enqueue_async([this, convo_id] {
        bool still_current = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            still_current = state_.debug_data_shown && (state_.current_conversation_id == convo_id);
        }
        if (still_current) {
            (void)refresh_debug_data();
        }
    });
}

// ── Actions ──────────────────────────────────────────────────────────────────

::chat_ui::Create_conversation_response ChatUiEngine::create_conversation(
    const ::chat_ui::Create_conversation_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to create DM: chat is not online");
        return make_err_resp<::chat_ui::Create_conversation_response>("not-online", "chat is not online");
    }
    if (req.peer_address.empty()) {
        report_error("Failed to create DM: address cannot be empty");
        return make_err_resp<::chat_ui::Create_conversation_response>("invalid-argument",
                                                                     "address cannot be empty");
    }

    auto res = client_->create_conversation(req.peer_address);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to create DM", reason);
        return make_err_resp<::chat_ui::Create_conversation_response>(res.error.code, reason);
    }
    return make_ok_resp<::chat_ui::Create_conversation_response>(
        [&](auto& ok) { ok.convo_id = clamp_utf8_bytes(res.value, 256u); });
}

// Marked request [G1035]: the SDK wipes `req` once this returns; the client wipes its own copy.
::chat_ui::Create_group_conversation_as_typed_response ChatUiEngine::create_group_conversation_as_typed(
    const ::chat_ui::Create_group_conversation_as_typed_request& req) {
    using Resp = ::chat_ui::Create_group_conversation_as_typed_response;
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to create group: chat is not online");
        return make_err_resp<Resp>("not-online", "chat is not online");
    }

    auto res = client_->create_group_conversation(req.name, req.description);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to create group", reason);
        return make_err_resp<Resp>(res.error.code, reason);
    }
    return make_ok_resp<Resp>([&](auto& ok) { ok.convo_id = clamp_utf8_bytes(res.value, 256u); });
}

::chat_ui::Add_group_members_response ChatUiEngine::add_group_members(
    const ::chat_ui::Add_group_members_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to add member: chat is not online");
        return make_err_resp<::chat_ui::Add_group_members_response>("not-online", "chat is not online");
    }
    if (req.conversation_id.empty()) {
        report_error("Failed to add member: no conversation selected");
        return make_err_resp<::chat_ui::Add_group_members_response>("invalid-argument",
                                                                   "no conversation selected");
    }
    bool has_empty_peer = req.peer_addresses.empty();
    for (const auto& addr : req.peer_addresses) {
        if (addr.empty()) has_empty_peer = true;
    }
    if (has_empty_peer) {
        report_error("Failed to add member: address cannot be empty");
        return make_err_resp<::chat_ui::Add_group_members_response>("invalid-argument",
                                                                   "address cannot be empty");
    }

    auto res = client_->add_group_members(req.conversation_id, req.peer_addresses);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to add member", reason);
        return make_err_resp<::chat_ui::Add_group_members_response>(res.error.code, reason);
    }

    bool is_current = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        is_current = (req.conversation_id == state_.current_conversation_id);
    }
    if (is_current) (void)refresh_members();

    return make_ok_resp<::chat_ui::Add_group_members_response>([](auto& ok) { ok.added = true; });
}

// Marked request [G1035]. The message itself reaches the list through chat_module's
// message_sent_event, by its seq.
::chat_ui::Send_message_as_typed_response ChatUiEngine::send_message_as_typed(
    const ::chat_ui::Send_message_as_typed_request& req) {
    using Resp = ::chat_ui::Send_message_as_typed_response;
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to send message: chat is not online");
        return make_err_resp<Resp>("not-online", "chat is not online");
    }
    if (req.conversation_id.empty() || req.content.empty()) {
        return make_ok_resp<Resp>([](auto& ok) { ok.sent = false; });
    }

    auto res = client_->send_message(req.conversation_id, req.content);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to send message", reason);
        if (callbacks_.on_send_failed) {
            ::chat_ui::Send_failed_event ev;
            ev.conversation_id = clamp_utf8_bytes(req.conversation_id, 256u);
            callbacks_.on_send_failed(ev);
        }
        return make_err_resp<Resp>(res.error.code, reason);
    }
    return make_ok_resp<Resp>([](auto& ok) { ok.sent = true; });
}

::chat_ui::Select_conversation_response ChatUiEngine::select_conversation(
    const ::chat_ui::Select_conversation_request& req) {
    bool should_load_debug = false;
    ::chat_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (req.conversation_id == state_.current_conversation_id &&
            req.conversation_id == state_.loaded_conversation_id) {
            return make_ok_resp<::chat_ui::Select_conversation_response>([](auto& ok) { ok.selected = true; });
        }

        state_.loaded_conversation_id.clear();
        ev.loaded_conversation_id = state_.loaded_conversation_id;

        state_.current_conversation_id = clamp_utf8_bytes(req.conversation_id, 256u);
        ev.current_conversation_id = state_.current_conversation_id;

        (void)sync_current_conversation_meta_locked(ev);

        // [G1035; Fable A4] A switched thread drops the last one's records, and their texts.
        if (msg_convo_id_ != state_.current_conversation_id) {
            drop_messages_locked(state_.current_conversation_id);
        }

        // Clear unread on selected conversation
        if (const int idx = find_conversation_index_locked(req.conversation_id); idx >= 0) {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            item.unread_for_invite = false;
            if (item.unread_total > 0u) {
                item.unread_total = 0u;
                conversations_.update(static_cast<std::size_t>(idx),
                                      build_conversation_row_locked(item, now_ms()),
                                      {"unread_total"});
            }
        }

        // Reset roster & debug data on every switch
        member_items_.clear();
        members_.reset({});
        state_.num_members = 0u;
        state_.num_pending_members = 0u;
        ev.num_members = 0u;
        ev.num_pending_members = 0u;

        if (!state_.debug_data_json.empty()) {
            state_.debug_data_json.clear();
            ev.debug_data_json = state_.debug_data_json;
        }
        should_load_debug = state_.debug_data_shown;
    }

    emit_state_change(ev);
    (void)show_conversation_messages(req.conversation_id);
    (void)refresh_members();
    if (should_load_debug) {
        (void)refresh_debug_data();
    }

    return make_ok_resp<::chat_ui::Select_conversation_response>([](auto& ok) { ok.selected = true; });
}

::chat_ui::Save_my_account_name_response ChatUiEngine::save_my_account_name(
    const ::chat_ui::Save_my_account_name_request& req) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!chat_ready_ || state_.my_account_name_saving || !client_) {
            return make_ok_resp<::chat_ui::Save_my_account_name_response>([](auto& ok) { ok.saved = false; });
        }
        state_.my_account_name_problem.clear();
        state_.my_account_name_saving = true;
    }
    {
        ::chat_ui::View_state_changed_event ev;
        ev.my_account_name_problem = std::string{};
        ev.my_account_name_saving = true;
        emit_state_change(ev);
    }

    auto res = client_->set_display_name(req.name);

    {
        ::chat_ui::View_state_changed_event ev;
        {
            std::lock_guard<std::mutex> lock(mu_);
            state_.my_account_name_saving = false;
            ev.my_account_name_saving = false;
            if (!res.ok) {
                const std::string reason = format_client_error(res.error);
                state_.my_account_name_problem = clamp_utf8_bytes(
                    reason.empty()
                        ? std::string("Your name was not saved, and the chat module gave no reason.")
                        : reason,
                    1024u);
                ev.my_account_name_problem = state_.my_account_name_problem;
            }
        }
        emit_state_change(ev);
    }

    if (res.ok) {
        if (callbacks_.on_my_account_name_saved) {
            ::chat_ui::My_account_name_saved_event saved_ev;
            saved_ev.name = clamp_utf8_bytes(simplify_whitespace(req.name), 256u);
            callbacks_.on_my_account_name_saved(saved_ev);
        }
        return make_ok_resp<::chat_ui::Save_my_account_name_response>([](auto& ok) { ok.saved = true; });
    }

    return make_err_resp<::chat_ui::Save_my_account_name_response>(res.error.code,
                                                                   format_client_error(res.error));
}

::chat_ui::Refresh_members_response ChatUiEngine::refresh_members() {
    std::string convo_id;
    bool need_my_addr = false;
    std::uint64_t load_seq = 0u;
    bool empty_convo = false;
    bool offline_return = false;
    std::uint32_t cached_m = 0u;
    std::uint32_t cached_p = 0u;
    {
        std::lock_guard<std::mutex> lock(mu_);
        convo_id = state_.current_conversation_id;
        if (convo_id.empty()) {
            member_items_.clear();
            members_.reset({});
            state_.num_members = 0u;
            state_.num_pending_members = 0u;
            empty_convo = true;
        } else if (!delivery_running_locked() || !client_) {
            cached_m = state_.num_members;
            cached_p = state_.num_pending_members;
            offline_return = true;
        } else {
            need_my_addr = state_.my_address.empty();
            load_seq = ++member_load_seq_;
        }
    }
    if (empty_convo) {
        ::chat_ui::View_state_changed_event ev;
        ev.num_members = 0u;
        ev.num_pending_members = 0u;
        emit_state_change(ev);
        return make_ok_resp<::chat_ui::Refresh_members_response>([](auto& ok) {
            ok.num_members = 0u;
            ok.num_pending_members = 0u;
        });
    }
    if (offline_return) {
        return make_ok_resp<::chat_ui::Refresh_members_response>([cached_m, cached_p](auto& ok) {
            ok.num_members = cached_m;
            ok.num_pending_members = cached_p;
        });
    }

    if (need_my_addr) {
        if (auto problem = refresh_my_address()) report_error(*problem);
    }

    auto res = client_->list_group_members(convo_id);
    if (!res.ok) {
        return make_err_resp<::chat_ui::Refresh_members_response>(res.error.code,
                                                                  format_client_error(res.error));
    }

    std::vector<std::string> addrs_to_lookup;
    std::uint32_t committed = 0u;
    std::uint32_t pending = 0u;
    ::chat_ui::View_state_changed_event ev;
    bool applied = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (load_seq != member_load_seq_ || convo_id != state_.current_conversation_id) {
            return make_ok_resp<::chat_ui::Refresh_members_response>([&](auto& ok) {
                ok.num_members = state_.num_members;
                ok.num_pending_members = state_.num_pending_members;
            });
        }
        member_items_.clear();
        member_items_.reserve(res.value.size());
        std::vector<::chat_ui::Member_row> rows;
        rows.reserve(res.value.size());

        for (const auto& m : res.value) {
            MemberRecord rec;
            rec.address = m.address;
            rec.is_self = !m.address.empty() && m.address == state_.my_address;
            rec.pending = m.pending;
            if (m.pending) {
                ++pending;
            } else {
                ++committed;
            }
            if (!m.address.empty()) addrs_to_lookup.push_back(m.address);
            rows.push_back(build_member_row_locked(rec));
            member_items_.push_back(std::move(rec));
        }

        members_.reset(std::move(rows));
        state_.num_members = committed;
        state_.num_pending_members = pending;
        ev.num_members = committed;
        ev.num_pending_members = pending;
        applied = true;
    }

    if (applied) emit_state_change(ev);
    for (const auto& addr : addrs_to_lookup) {
        lookup_name_async(addr);
    }
    return make_ok_resp<::chat_ui::Refresh_members_response>([committed, pending](auto& ok) {
        ok.num_members = committed;
        ok.num_pending_members = pending;
    });
}

::chat_ui::Refresh_session_logs_response ChatUiEngine::refresh_session_logs() {
    std::string mod_path;
    {
        std::lock_guard<std::mutex> lock(mu_);
        mod_path = module_log_path_;
    }

    std::vector<::chat_ui::Log_run> runs;
    append_log_runs(runs, "chat_module", mod_path);

    const std::uint32_t total = static_cast<std::uint32_t>(runs.size());
    ::chat_ui::View_state_changed_event ev;
    {
        std::lock_guard<std::mutex> lock(mu_);
        state_.log_runs = std::move(runs);
        ev.log_runs = state_.log_runs;
    }
    emit_state_change(ev);
    return make_ok_resp<::chat_ui::Refresh_session_logs_response>([total](auto& ok) { ok.total_runs = total; });
}

::chat_ui::Refresh_debug_data_response ChatUiEngine::refresh_debug_data() {
    std::string convo_id;
    std::string my_addr;
    bool skip = false;
    bool cleared = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_.current_conversation_id.empty() || state_.current_history_only ||
            !chat_ready_ || !client_) {
            cleared = !state_.debug_data_json.empty();
            state_.debug_data_json.clear();
            skip = true;
        } else {
            convo_id = state_.current_conversation_id;
            my_addr = state_.my_address;
        }
    }
    if (skip) {
        if (cleared) {
            ::chat_ui::View_state_changed_event ev;
            ev.debug_data_json = std::string{};
            emit_state_change(ev);
        }
        return make_ok_resp<::chat_ui::Refresh_debug_data_response>([](auto& ok) { ok.loaded = false; });
    }

    auto res = client_->get_debug_data(convo_id);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to read the debug data", reason);
        return make_err_resp<::chat_ui::Refresh_debug_data_response>(res.error.code, reason);
    }

    const std::string built = clamp_utf8_bytes(
        build_debug_data_json(res.value, my_addr, time_format::clock_time_hms(now_ms())), 262144u);

    ::chat_ui::View_state_changed_event ev;
    bool applied = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_.current_conversation_id == convo_id) {
            state_.debug_data_json = built;
            ev.debug_data_json = state_.debug_data_json;
            applied = true;
        }
    }
    if (applied) emit_state_change(ev);
    return make_ok_resp<::chat_ui::Refresh_debug_data_response>([applied](auto& ok) { ok.loaded = applied; });
}

::chat_ui::Set_debug_data_shown_response ChatUiEngine::set_debug_data_shown(
    const ::chat_ui::Set_debug_data_shown_request& req) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (state_.debug_data_shown != req.shown) {
            state_.debug_data_shown = req.shown;
            changed = true;
        }
    }
    if (changed) {
        ::chat_ui::View_state_changed_event ev;
        ev.debug_data_shown = req.shown;
        emit_state_change(ev);
        if (req.shown) {
            (void)refresh_debug_data();
        }
    }
    ::chat_ui::Set_debug_data_shown_response resp;
    resp.shown = req.shown;
    return resp;
}

// Marked request [G1035; Fable C3]. The nickname is kept as the conversation list holds it.
::chat_ui::Set_conversation_nickname_as_typed_response ChatUiEngine::set_conversation_nickname_as_typed(
    const ::chat_ui::Set_conversation_nickname_as_typed_request& req) {
    using Resp = ::chat_ui::Set_conversation_nickname_as_typed_response;
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = chat_ready_ && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to rename conversation: chat has not started");
        return make_err_resp<Resp>("not-ready", "chat has not started");
    }
    auto res = client_->set_conversation_nickname(req.conversation_id, req.nickname);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to rename conversation", reason);
        return make_err_resp<Resp>(res.error.code, reason);
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (const int idx = find_conversation_index_locked(req.conversation_id); idx >= 0) {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            std::string nickname = req.nickname;
            if (set_text(item.nickname, nickname)) {
                raise_texts_revision_locked(item);
                conversations_.update(static_cast<std::size_t>(idx), build_conversation_row_locked(item, now_ms()),
                                      {"texts_revision"});
            }
        }
    }
    return make_ok_resp<Resp>([](auto& ok) { ok.updated = true; });
}

::chat_ui::Delete_conversation_response ChatUiEngine::delete_conversation(
    const ::chat_ui::Delete_conversation_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = chat_ready_ && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to delete conversation: chat has not started");
        return make_err_resp<::chat_ui::Delete_conversation_response>("not-ready", "chat has not started");
    }
    auto res = client_->delete_conversation(req.conversation_id);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to delete conversation", reason);
        return make_err_resp<::chat_ui::Delete_conversation_response>(res.error.code, reason);
    }
    return make_ok_resp<::chat_ui::Delete_conversation_response>([](auto& ok) { ok.deleted = true; });
}

// ── Incoming `chat_module` event handlers ────────────────────────────────────
//
// [G1035] An event that changes the lists runs on the worker, in the order chat_module sent it:
// a message's event names it by its seq, and the worker reads its text with get_message.

bool ChatUiEngine::apply_delivery_state(const ChatDeliveryStateChangedEv& ev, bool& became_online) {
    bool valid = false;
    const std::uint32_t next = parse_delivery_state(ev.delivery_state, valid);
    became_online = false;
    if (!valid) return false;

    bool became_error = false;
    ::chat_ui::View_state_changed_event patch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        became_online = (next == kStatusOnline && state_.chat_status != kStatusOnline);
        became_error = (next == kStatusError && state_.chat_status != kStatusError);
        state_.chat_status = next;
        patch.chat_status = state_.chat_status;
    }
    emit_state_change(patch);

    if (became_error) {
        report_error(ev.detail.empty() ? "Delivery error" : ("Delivery error: " + ev.detail));
    }
    return true;
}

void ChatUiEngine::on_delivery_state_changed(const ChatDeliveryStateChangedEv& ev) {
    bool became_online = false;
    if (!apply_delivery_state(ev, became_online)) return;

    bool start_now = false;
    bool should_resync = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        start_now = !initial_snapshot_done_;
        should_resync = became_online && initial_snapshot_done_;
    }
    // chat_module answers: a start waiting out its back-off tries again now.
    if (start_now) schedule_start(std::chrono::milliseconds{0});

    if (should_resync) {
        enqueue_async([this] { read_lists_again(); });
    }
}

void ChatUiEngine::on_message_received(const ChatMessageReceivedEv& ev) {
    if (ev.convo_id.empty()) return;
    const std::int64_t when = ev.timestamp_ms > 0u ? static_cast<std::int64_t>(ev.timestamp_ms) : now_ms();
    enqueue_async([this, convo_id = ev.convo_id, seq = ev.seq, when, sender = ev.sender] {
        apply_message_event(convo_id, seq, when, sender, false);
    });
}

void ChatUiEngine::on_message_sent(const ChatMessageSentEv& ev) {
    if (ev.convo_id.empty()) return;
    const std::int64_t when = ev.timestamp_ms > 0u ? static_cast<std::int64_t>(ev.timestamp_ms) : now_ms();
    enqueue_async([this, convo_id = ev.convo_id, seq = ev.seq, when] {
        apply_message_event(convo_id, seq, when, std::string{}, true);
    });
}

void ChatUiEngine::apply_message_event(const std::string& convo_id, std::uint64_t seq, std::int64_t when,
                                       const std::string& sender, bool from_self) {
    if (!client_) return;
    // The text is read from chat_module, marked, and kept only in the records [G1035].
    auto res = client_->get_message(convo_id, seq);
    if (!res.ok) {
        report_failure("Could not read a message", format_client_error(res.error));
    }
    // [G1035; Fable A4] The preview is cut from the text in memory.
    std::string preview = res.ok ? utf8_left(res.value.content.reveal(), kPreviewMaxChars) : std::string{};

    bool need_rehydrate = false;
    bool is_current = false;
    bool need_refresh_members = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        int idx = find_conversation_index_locked(convo_id);
        if (idx < 0) {
            ConversationRecord rec;
            rec.conversation_id = convo_id;
            rec.last_activity_ms = when;
            if (res.ok) (void)set_text(rec.preview, preview);
            raise_texts_revision_locked(rec);
            conv_items_.push_back(std::move(rec));
            need_rehydrate = true;
        } else {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            item.last_activity_ms = when;
            if (res.ok && set_text(item.preview, preview)) raise_texts_revision_locked(item);
        }

        is_current = (convo_id == state_.current_conversation_id);
        if (!is_current && !from_self) {
            idx = find_conversation_index_locked(convo_id);
            if (idx >= 0) {
                auto& item = conv_items_[static_cast<std::size_t>(idx)];
                if (item.unread_for_invite) {
                    item.unread_for_invite = false;
                } else {
                    ++item.unread_total;
                }
            }
        }
        sort_and_publish_conversations_locked();

        if (is_current && res.ok && msg_convo_id_ == convo_id) {
            // Newest first, by seq; a seq the list holds already is not added twice.
            std::size_t pos = 0;
            while (pos < msg_items_.size() && msg_items_[pos].seq > seq) ++pos;
            if (pos == msg_items_.size() || msg_items_[pos].seq != seq) {
                MessageRecord mrec;
                mrec.seq = seq;
                mrec.sender = from_self ? std::string{} : res.value.sender.value_or(sender);
                mrec.content = std::move(res.value.content);
                mrec.timestamp_ms =
                    res.value.timestamp_ms > 0u ? static_cast<std::int64_t>(res.value.timestamp_ms) : when;
                mrec.is_me = from_self;
                mrec.delivered = res.value.delivered;
                msg_items_.insert(msg_items_.begin() + static_cast<std::ptrdiff_t>(pos), std::move(mrec));
                const std::int64_t now = now_ms();
                messages_.insert(pos, build_message_row_locked(pos, now));
                if (pos > 0) {
                    // The newer neighbour's run and day separator depend on this one.
                    messages_.update(pos - 1u, build_message_row_locked(pos - 1u, now),
                                     {"same_sender_as_previous", "show_day_separator"});
                }
            }
        }
        if (is_current && !from_self && !sender.empty() && !member_committed_locked(sender)) {
            need_refresh_members = true;
        }
    }
    ::logos::sdk::wipe(preview);

    if (need_rehydrate) {
        enqueue_async([this] { rehydrate_and_report(); });
    }
    if (is_current) {
        if (!from_self) lookup_name_async(sender);
        if (need_refresh_members) {
            enqueue_async([this] { (void)refresh_members(); });
        }
        refresh_debug_data_after(convo_id);
    }
}

void ChatUiEngine::on_message_delivered(const ChatMessageDeliveredEv& ev) {
    if (ev.convo_id.empty()) return;
    enqueue_async([this, convo_id = ev.convo_id, seq = ev.seq] { apply_message_delivered(convo_id, seq); });
}

void ChatUiEngine::apply_message_delivered(const std::string& convo_id, std::uint64_t seq) {
    std::lock_guard<std::mutex> lock(mu_);
    if (convo_id != msg_convo_id_) return;
    for (std::size_t i = 0; i < msg_items_.size(); ++i) {
        if (msg_items_[i].seq == seq) {
            if (!msg_items_[i].delivered) {
                msg_items_[i].delivered = true;
                messages_.update(i, build_message_row_locked(i, now_ms()), {"delivered"});
            }
            return;
        }
    }
}

void ChatUiEngine::on_conversation_created(const ChatConversationCreatedEv& ev) {
    if (ev.convo_id.empty()) return;
    enqueue_async([this, ev] {
        const bool is_group = (ev.kind == "group");
        const std::int64_t now = now_ms();
        {
            std::lock_guard<std::mutex> lock(mu_);
            int idx = find_conversation_index_locked(ev.convo_id);
            if (idx < 0) {
                ConversationRecord rec;
                rec.conversation_id = ev.convo_id;
                rec.last_activity_ms = now;
                rec.is_group = is_group;
                raise_texts_revision_locked(rec);
                if (!ev.is_outgoing && ev.convo_id != state_.current_conversation_id) {
                    rec.unread_total = 1u;
                    rec.unread_for_invite = true;
                }
                conv_items_.push_back(std::move(rec));
            } else {
                auto& item = conv_items_[static_cast<std::size_t>(idx)];
                item.last_activity_ms = now;
                if (!ev.is_outgoing && ev.convo_id != state_.current_conversation_id &&
                    item.unread_total == 0u) {
                    item.unread_total = 1u;
                    item.unread_for_invite = true;
                }
            }
            sort_and_publish_conversations_locked();
        }

        // A group's name and description are read with list_conversations [G1035].
        rehydrate_and_report();
        if (ev.is_outgoing) {
            ::chat_ui::Select_conversation_request req;
            req.conversation_id = ev.convo_id;
            (void)select_conversation(req);
        }
    });
}

void ChatUiEngine::on_conversation_updated(const std::string& convo_id) {
    enqueue_async([this, convo_id] {
        rehydrate_and_report();
        bool should_refresh_members = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            should_refresh_members =
                (convo_id == state_.current_conversation_id) && state_.current_is_group;
        }
        if (should_refresh_members) {
            (void)refresh_members();
        }
    });
}

void ChatUiEngine::on_members_changed(const std::string& convo_id) {
    enqueue_async([this, convo_id] {
        bool should_refresh = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            should_refresh = (convo_id == state_.current_conversation_id) && state_.current_is_group;
        }
        if (should_refresh) {
            (void)refresh_members();
        }
    });
    refresh_debug_data_after(convo_id);
}

void ChatUiEngine::on_conversation_deleted(const std::string& convo_id) {
    if (convo_id.empty()) return;
    enqueue_async([this, convo_id] {
        ::chat_ui::View_state_changed_event ev;
        bool was_current = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            // [G1035; Fable A4] The erased record's texts are wiped as it is destroyed.
            if (const int idx = find_conversation_index_locked(convo_id); idx >= 0) {
                conv_items_.erase(conv_items_.begin() + idx);
                conversations_.remove(static_cast<std::size_t>(idx), 1u);
            }
            if (convo_id == state_.current_conversation_id) {
                was_current = true;
                state_.current_conversation_id.clear();
                state_.loaded_conversation_id.clear();
                ev.current_conversation_id = state_.current_conversation_id;
                ev.loaded_conversation_id = state_.loaded_conversation_id;

                (void)sync_current_conversation_meta_locked(ev);

                member_items_.clear();
                members_.reset({});
                state_.num_members = 0u;
                state_.num_pending_members = 0u;
                ev.num_members = 0u;
                ev.num_pending_members = 0u;

                state_.debug_data_json.clear();
                ev.debug_data_json = state_.debug_data_json;
            }
            if (convo_id == msg_convo_id_) {
                drop_messages_locked(std::string{});
            }
        }
        if (was_current) emit_state_change(ev);
    });
}

void ChatUiEngine::on_display_name_changed(const ChatDisplayNameChangedEv& ev) {
    record_display_name(ev.address, ev.display_name);
}

}  // namespace chat_ui_backend
