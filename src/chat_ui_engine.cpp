#include "chat_ui_engine.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <utility>
#include <variant>

namespace chat_ui_backend {

namespace {

inline constexpr std::size_t kPreviewMaxChars = 160u;
inline constexpr const char* kDefaultDeliveryPreset = "logos.test";
inline constexpr const char* kDefaultLogLevel = "info";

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

std::string default_delivery_preset() {
    if (const char* env = std::getenv("LOGOS_CHAT_DELIVERY_PRESET"); env != nullptr && env[0] != '\0') {
        return clamp_utf8_bytes(std::string(env), 128u);
    }
    return std::string(kDefaultDeliveryPreset);
}

std::string format_client_error(const ClientError& err) {
    if (!err.detail.empty()) return err.detail;
    return err.code;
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
    state_.delivery_adopted = false;
    state_.delivery_preset = default_delivery_preset();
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
        client_->set_event_sink(std::move(sink));
    }
}

ChatUiEngine::~ChatUiEngine() { shutdown(); }

void ChatUiEngine::shutdown() noexcept {
    {
        std::lock_guard<std::mutex> lock(worker_mu_);
        if (worker_stopping_) return;
        worker_stopping_ = true;
        worker_queue_.clear();
    }
    worker_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_idle_cv_.notify_all();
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
        {
            std::unique_lock<std::mutex> lock(worker_mu_);
            worker_cv_.wait(lock, [this] { return worker_stopping_ || !worker_queue_.empty(); });
            if (worker_stopping_) return;
            task = std::move(worker_queue_.front());
            worker_queue_.pop_front();
            worker_busy_ = true;
        }
        try {
            task();
        } catch (...) {
            // Isolate background tasks from terminating the module host.
        }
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
        return worker_stopping_ || (worker_queue_.empty() && !worker_busy_);
    });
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

void ChatUiEngine::report_failure(const std::string& action, const std::string& reason) {
    if (reason.empty()) {
        report_error(action + ": the chat module gave no reason");
    } else {
        report_error(action + ": " + reason);
    }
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

// ── Model helpers (caller holds mu_) ─────────────────────────────────────────

std::string ChatUiEngine::conversation_title_locked(const ConversationRecord& item) const {
    if (!item.display_name.empty()) {
        return simplify_whitespace(item.display_name);
    }
    if (!item.peer.empty()) {
        const std::string name = names_.name(item.peer);
        return name.empty() ? identity::short_label(item.peer) : name;
    }
    return (item.is_group ? "Group " : "DM ") + identity::short_label(item.conversation_id);
}

std::string ChatUiEngine::conversation_face(const ConversationRecord& item) {
    return item.peer.empty() ? item.conversation_id : item.peer;
}

::chat_ui::Conversation_row ChatUiEngine::build_conversation_row_locked(const ConversationRecord& item,
                                                                        std::int64_t now) const {
    const std::string face = conversation_face(item);
    ::chat_ui::Conversation_row row;
    row.conversation_id = clamp_utf8_bytes(item.conversation_id, 256u);
    row.display_name = clamp_utf8_bytes(conversation_title_locked(item), 512u);
    row.last_activity = item.last_activity_ms > 0 ? static_cast<std::uint64_t>(item.last_activity_ms) : 0u;
    row.unread_total = item.unread_total;
    row.is_group = item.is_group;
    row.last_activity_display =
        clamp_utf8_bytes(time_format::last_activity_label(item.last_activity_ms, now), 64u);
    row.preview = clamp_utf8_bytes(simplify_whitespace(item.preview), 640u);
    row.description = clamp_utf8_bytes(item.description, 1024u);
    row.avatar_initials = clamp_utf8_bytes(identity::initials(face), 16u);
    row.avatar_ramp = identity::avatar_ramp(identity::short_label(face));
    row.history_only = item.history_only;
    row.peer_label = item.peer.empty() ? std::string{} : clamp_utf8_bytes(identity::short_label(item.peer), 64u);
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

void ChatUiEngine::sync_current_conversation_meta_locked(::chat_ui::View_state_changed_event& ev) {
    const int idx = find_conversation_index_locked(state_.current_conversation_id);
    bool is_group = false;
    std::string display_name;
    std::string description;
    bool history_only = false;
    std::string protocol;
    std::string peer_addr;
    std::string peer_label;
    std::string avatar_initials;
    std::uint32_t avatar_ramp = 0u;

    if (idx >= 0) {
        const auto& item = conv_items_[static_cast<std::size_t>(idx)];
        const std::string face = conversation_face(item);
        is_group = item.is_group;
        display_name = clamp_utf8_bytes(conversation_title_locked(item), 512u);
        description = clamp_utf8_bytes(item.description, 1024u);
        history_only = item.history_only;
        protocol = clamp_utf8_bytes(item.protocol, 64u);
        peer_addr = clamp_utf8_bytes(item.peer, 256u);
        peer_label = item.peer.empty() ? std::string{} : clamp_utf8_bytes(identity::short_label(item.peer), 64u);
        avatar_initials = clamp_utf8_bytes(identity::initials(face), 16u);
        avatar_ramp = identity::avatar_ramp(identity::short_label(face));
    }

    if (state_.current_is_group != is_group) {
        state_.current_is_group = is_group;
        ev.current_is_group = is_group;
    }
    if (state_.current_display_name != display_name) {
        state_.current_display_name = display_name;
        ev.current_display_name = display_name;
    }
    if (state_.current_description != description) {
        state_.current_description = description;
        ev.current_description = description;
    }
    if (state_.current_history_only != history_only) {
        state_.current_history_only = history_only;
        ev.current_history_only = history_only;
    }
    if (state_.current_protocol != protocol) {
        state_.current_protocol = protocol;
        ev.current_protocol = protocol;
    }
    if (state_.current_peer_address != peer_addr) {
        state_.current_peer_address = peer_addr;
        ev.current_peer_address = peer_addr;
    }
    if (state_.current_peer_label != peer_label) {
        state_.current_peer_label = peer_label;
        ev.current_peer_label = peer_label;
    }
    if (state_.current_avatar_initials != avatar_initials) {
        state_.current_avatar_initials = avatar_initials;
        ev.current_avatar_initials = avatar_initials;
    }
    if (state_.current_avatar_ramp != avatar_ramp) {
        state_.current_avatar_ramp = avatar_ramp;
        ev.current_avatar_ramp = avatar_ramp;
    }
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
    row.sender = clamp_utf8_bytes(slabel, 256u);
    row.content = clamp_utf8_bytes(item.content, 65536u);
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

void ChatUiEngine::record_display_name(const std::string& address, const std::string& display_name) {
    ::chat_ui::View_state_changed_event state_ev;
    bool state_dirty = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!names_.record(address, display_name)) return;

        const std::int64_t now = now_ms();

        // Update matching conversation rows where display_name is unset and peer == address.
        for (std::size_t i = 0; i < conv_items_.size(); ++i) {
            if (conv_items_[i].display_name.empty() && conv_items_[i].peer == address) {
                conversations_.update(i, build_conversation_row_locked(conv_items_[i], now),
                                      {"display_name"});
            }
        }

        // Update matching message rows.
        for (std::size_t i = 0; i < msg_items_.size(); ++i) {
            if (!msg_items_[i].is_me && msg_items_[i].sender == address) {
                messages_.update(i, build_message_row_locked(i, now), {"sender_name"});
            }
        }

        // Update matching member rows.
        for (std::size_t i = 0; i < member_items_.size(); ++i) {
            if (member_items_[i].address == address) {
                members_.update(i, build_member_row_locked(member_items_[i]), {"account_name"});
            }
        }

        if (!state_.my_address.empty() && state_.my_address == address) {
            const std::string my_name = clamp_utf8_bytes(names_.name(address), 256u);
            if (state_.my_account_name != my_name) {
                state_.my_account_name = my_name;
                state_ev.my_account_name = my_name;
                state_dirty = true;
            }
        }

        const std::string prev_title = state_.current_display_name;
        sync_current_conversation_meta_locked(state_ev);
        if (state_.current_display_name != prev_title) {
            state_dirty = true;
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

void ChatUiEngine::refresh_my_address() {
    if (!client_) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!module_initialised_) return;
    }
    auto res = client_->get_address();
    if (!res.ok || res.value.empty()) {
        report_error("Failed to get your address");
        return;
    }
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
}

void ChatUiEngine::rehydrate_conversations() {
    if (!client_) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!module_initialised_) return;
    }

    auto res = client_->list_conversations();
    if (!res.ok) {
        report_failure("Could not list conversations", format_client_error(res.error));
        return;
    }

    std::vector<std::string> peers_to_lookup;
    ::chat_ui::View_state_changed_event ev;
    bool meta_changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        struct SavedUnread {
            std::uint32_t count = 0u;
            bool for_invite = false;
        };
        std::unordered_map<std::string, SavedUnread> saved_unread;
        for (const auto& item : conv_items_) {
            if (item.unread_total > 0u) {
                saved_unread[item.conversation_id] = {item.unread_total, item.unread_for_invite};
            }
        }

        const std::int64_t now = now_ms();
        conv_items_.clear();
        conv_items_.reserve(res.value.size());

        for (const auto& c : res.value) {
            if (c.convo_id.empty()) continue;
            ConversationRecord rec;
            rec.conversation_id = c.convo_id;
            const std::string nick = c.nickname.value_or("");
            const std::string name = c.name.value_or("");
            rec.display_name = !nick.empty() ? nick : name;
            rec.description = c.description.value_or("");
            rec.last_activity_ms =
                c.last_activity_ms > 0u ? static_cast<std::int64_t>(c.last_activity_ms) : now;
            rec.is_group = (c.kind == "group");
            rec.preview = c.preview.value_or("");
            rec.history_only = c.history_only;
            rec.protocol = c.protocol.value_or("");
            rec.peer = c.peer.value_or("");

            if (auto it = saved_unread.find(rec.conversation_id); it != saved_unread.end()) {
                rec.unread_total = it->second.count;
                rec.unread_for_invite = it->second.for_invite;
            }
            if (!rec.peer.empty()) {
                peers_to_lookup.push_back(rec.peer);
            }
            conv_items_.push_back(std::move(rec));
        }

        sort_and_publish_conversations_locked();

        const auto prev_is_group = state_.current_is_group;
        const auto prev_name = state_.current_display_name;
        const auto prev_desc = state_.current_description;
        const auto prev_hist = state_.current_history_only;
        const auto prev_proto = state_.current_protocol;
        const auto prev_peer = state_.current_peer_address;
        const auto prev_init = state_.current_avatar_initials;
        const auto prev_ramp = state_.current_avatar_ramp;
        sync_current_conversation_meta_locked(ev);
        meta_changed = (prev_is_group != state_.current_is_group || prev_name != state_.current_display_name ||
                        prev_desc != state_.current_description || prev_hist != state_.current_history_only ||
                        prev_proto != state_.current_protocol || prev_peer != state_.current_peer_address ||
                        prev_init != state_.current_avatar_initials || prev_ramp != state_.current_avatar_ramp);
    }

    if (meta_changed) emit_state_change(ev);
    for (const auto& peer : peers_to_lookup) {
        lookup_name_async(peer);
    }
}

bool ChatUiEngine::show_conversation_messages(const std::string& convo_id) {
    std::uint64_t load_seq = 0u;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (convo_id.empty() || !module_initialised_ || !client_) {
            msg_items_.clear();
            messages_.reset({});
            return true;
        }
        load_seq = ++thread_load_seq_;
    }

    auto res = client_->get_messages(convo_id);
    if (!res.ok) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (load_seq != thread_load_seq_ || convo_id != state_.current_conversation_id) return true;
        }
        report_failure("Could not load messages", format_client_error(res.error));
        return false;
    }

    std::set<std::string> senders;
    ::chat_ui::View_state_changed_event ev;
    bool emit_ev = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (load_seq != thread_load_seq_ || convo_id != state_.current_conversation_id) return true;

        const std::int64_t now = now_ms();
        msg_items_.clear();
        msg_items_.reserve(res.value.size());
        // chat_module returns messages oldest-first; reverse so index 0 is newest.
        for (auto it = res.value.rbegin(); it != res.value.rend(); ++it) {
            MessageRecord rec;
            rec.sender = it->from_self ? std::string{} : it->sender.value_or("");
            rec.content = it->content;
            rec.timestamp_ms =
                it->timestamp_ms > 0u ? static_cast<std::int64_t>(it->timestamp_ms) : now;
            rec.is_me = it->from_self;
            rec.message_id = it->message_id.value_or("");
            rec.delivered = it->delivered;
            if (!rec.sender.empty()) senders.insert(rec.sender);
            msg_items_.push_back(std::move(rec));
        }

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

::chat_ui::Init_chat_response ChatUiEngine::init_chat(const ::chat_ui::Init_chat_request& req) {
    if (!client_) {
        return make_err_resp<::chat_ui::Init_chat_response>("unavailable", "chat client not configured");
    }

    std::string preset;
    std::string log_level = req.log_level.value_or(kDefaultLogLevel);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (module_initialised_) {
            const std::uint32_t cur = state_.chat_status;
            return make_ok_resp<::chat_ui::Init_chat_response>([cur](auto& ok) {
                ok.initialized = true;
                ok.chat_status = cur;
            });
        }
        if (req.delivery_preset.has_value() && !req.delivery_preset->empty()) {
            state_.delivery_preset = clamp_utf8_bytes(*req.delivery_preset, 128u);
        }
        preset = state_.delivery_preset;
        state_.chat_status = kStatusInitialising;
    }

    {
        ::chat_ui::View_state_changed_event ev;
        ev.chat_status = kStatusInitialising;
        ev.delivery_preset = preset;
        emit_state_change(ev);
    }

    auto init_res = client_->init(preset, log_level);
    if (!init_res.ok) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            state_.chat_status = kStatusError;
        }
        {
            ::chat_ui::View_state_changed_event ev;
            ev.chat_status = kStatusError;
            emit_state_change(ev);
        }
        const std::string reason = format_client_error(init_res.error);
        report_failure("Failed to initialise chat", reason);
        return make_err_resp<::chat_ui::Init_chat_response>(init_res.error.code, reason);
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        module_initialised_ = true;
    }

    open_run_logs();
    refresh_my_address();
    rehydrate_conversations();

    {
        std::lock_guard<std::mutex> lock(mu_);
        initial_snapshot_done_ = true;
    }

    if (auto st = client_->status(); st.ok) {
        on_delivery_state_changed({st.value.delivery_state, st.value.detail, st.value.delivery_adopted});
    }

    std::uint32_t final_status = kStatusInitialising;
    {
        std::lock_guard<std::mutex> lock(mu_);
        final_status = state_.chat_status;
    }
    return make_ok_resp<::chat_ui::Init_chat_response>([final_status](auto& ok) {
        ok.initialized = true;
        ok.chat_status = final_status;
    });
}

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

::chat_ui::Create_group_conversation_response ChatUiEngine::create_group_conversation(
    const ::chat_ui::Create_group_conversation_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to create group: chat is not online");
        return make_err_resp<::chat_ui::Create_group_conversation_response>("not-online",
                                                                           "chat is not online");
    }

    auto res = client_->create_group_conversation(req.name, req.description);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to create group", reason);
        return make_err_resp<::chat_ui::Create_group_conversation_response>(res.error.code, reason);
    }
    return make_ok_resp<::chat_ui::Create_group_conversation_response>(
        [&](auto& ok) { ok.convo_id = clamp_utf8_bytes(res.value, 256u); });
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

::chat_ui::Send_message_response ChatUiEngine::send_message(const ::chat_ui::Send_message_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = delivery_running_locked() && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to send message: chat is not online");
        return make_err_resp<::chat_ui::Send_message_response>("not-online", "chat is not online");
    }
    if (req.conversation_id.empty() || req.content.empty()) {
        return make_ok_resp<::chat_ui::Send_message_response>([](auto& ok) { ok.sent = false; });
    }

    auto res = client_->send_message(req.conversation_id, req.content);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to send message", reason);
        if (callbacks_.on_send_failed) {
            ::chat_ui::Send_failed_event ev;
            ev.conversation_id = clamp_utf8_bytes(req.conversation_id, 256u);
            ev.content = clamp_utf8_bytes(req.content, 65536u);
            callbacks_.on_send_failed(ev);
        }
        return make_err_resp<::chat_ui::Send_message_response>(res.error.code, reason);
    }
    return make_ok_resp<::chat_ui::Send_message_response>([](auto& ok) { ok.sent = true; });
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

        sync_current_conversation_meta_locked(ev);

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
        if (!module_initialised_ || state_.my_account_name_saving || !client_) {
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

    if (need_my_addr) refresh_my_address();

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
            !module_initialised_ || !client_) {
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

::chat_ui::Set_conversation_nickname_response ChatUiEngine::set_conversation_nickname(
    const ::chat_ui::Set_conversation_nickname_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = module_initialised_ && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to rename conversation: chat is not initialised");
        return make_err_resp<::chat_ui::Set_conversation_nickname_response>(
            "not-initialised", "chat is not initialised");
    }
    auto res = client_->set_conversation_nickname(req.conversation_id, req.nickname);
    if (!res.ok) {
        const std::string reason = format_client_error(res.error);
        report_failure("Failed to rename conversation", reason);
        return make_err_resp<::chat_ui::Set_conversation_nickname_response>(res.error.code, reason);
    }

    ::chat_ui::View_state_changed_event ev;
    bool meta_changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (const int idx = find_conversation_index_locked(req.conversation_id); idx >= 0) {
            conv_items_[static_cast<std::size_t>(idx)].display_name = req.nickname;
            conversations_.update(static_cast<std::size_t>(idx),
                                  build_conversation_row_locked(conv_items_[static_cast<std::size_t>(idx)],
                                                                now_ms()),
                                  {"display_name"});
            const std::string prev = state_.current_display_name;
            sync_current_conversation_meta_locked(ev);
            meta_changed = (prev != state_.current_display_name);
        }
    }
    if (meta_changed) emit_state_change(ev);
    return make_ok_resp<::chat_ui::Set_conversation_nickname_response>([](auto& ok) { ok.updated = true; });
}

::chat_ui::Delete_conversation_response ChatUiEngine::delete_conversation(
    const ::chat_ui::Delete_conversation_request& req) {
    bool can_run = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        can_run = module_initialised_ && client_ != nullptr;
    }
    if (!can_run) {
        report_error("Failed to delete conversation: chat is not initialised");
        return make_err_resp<::chat_ui::Delete_conversation_response>(
            "not-initialised", "chat is not initialised");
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

void ChatUiEngine::on_delivery_state_changed(const ChatDeliveryStateChangedEv& ev) {
    bool valid = false;
    const std::uint32_t next = parse_delivery_state(ev.delivery_state, valid);
    if (!valid) return;

    bool became_online = false;
    bool became_error = false;
    bool should_resync = false;
    ::chat_ui::View_state_changed_event patch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        became_online = (next == kStatusOnline && state_.chat_status != kStatusOnline);
        became_error = (next == kStatusError && state_.chat_status != kStatusError);
        should_resync = became_online && initial_snapshot_done_;

        state_.delivery_adopted = ev.delivery_adopted;
        state_.chat_status = next;
        patch.delivery_adopted = state_.delivery_adopted;
        patch.chat_status = state_.chat_status;
    }
    emit_state_change(patch);

    if (became_error) {
        report_error(ev.detail.empty() ? "Delivery error" : ("Delivery error: " + ev.detail));
    }

    if (should_resync) {
        enqueue_async([this] {
            rehydrate_conversations();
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
        });
    }
}

void ChatUiEngine::on_message_received(const ChatMessageReceivedEv& ev) {
    if (ev.convo_id.empty()) return;
    const std::int64_t when = ev.timestamp_ms > 0u ? static_cast<std::int64_t>(ev.timestamp_ms) : now_ms();
    const std::string preview = utf8_left(ev.content, kPreviewMaxChars);

    bool need_rehydrate = false;
    bool is_current = false;
    bool need_refresh_members = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        int idx = find_conversation_index_locked(ev.convo_id);
        if (idx < 0) {
            ConversationRecord rec;
            rec.conversation_id = ev.convo_id;
            rec.last_activity_ms = when;
            rec.preview = preview;
            conv_items_.push_back(std::move(rec));
            need_rehydrate = true;
        } else {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            item.last_activity_ms = when;
            item.preview = preview;
        }

        is_current = (ev.convo_id == state_.current_conversation_id);
        if (!is_current) {
            idx = find_conversation_index_locked(ev.convo_id);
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

        if (is_current) {
            const bool dup = !msg_items_.empty() && !msg_items_.front().is_me &&
                             msg_items_.front().sender == ev.sender &&
                             msg_items_.front().timestamp_ms == when &&
                             msg_items_.front().content == ev.content;
            if (!dup) {
                MessageRecord mrec;
                mrec.sender = ev.sender;
                mrec.content = ev.content;
                mrec.timestamp_ms = when;
                mrec.is_me = false;
                msg_items_.insert(msg_items_.begin(), std::move(mrec));
                messages_.push_front(build_message_row_locked(0u, now_ms()));
            }
            if (!ev.sender.empty() && !member_committed_locked(ev.sender)) {
                need_refresh_members = true;
            }
        }
    }

    if (need_rehydrate) {
        enqueue_async([this] { rehydrate_conversations(); });
    }
    if (is_current) {
        lookup_name_async(ev.sender);
        if (need_refresh_members) {
            enqueue_async([this] { (void)refresh_members(); });
        }
        refresh_debug_data_after(ev.convo_id);
    }
}

void ChatUiEngine::on_message_sent(const ChatMessageSentEv& ev) {
    if (ev.convo_id.empty()) return;
    const std::int64_t when = ev.timestamp_ms > 0u ? static_cast<std::int64_t>(ev.timestamp_ms) : now_ms();
    const std::string preview = utf8_left(ev.content, kPreviewMaxChars);

    bool is_current = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        int idx = find_conversation_index_locked(ev.convo_id);
        if (idx < 0) {
            ConversationRecord rec;
            rec.conversation_id = ev.convo_id;
            rec.last_activity_ms = when;
            rec.preview = preview;
            conv_items_.push_back(std::move(rec));
        } else {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            item.last_activity_ms = when;
            item.preview = preview;
        }
        sort_and_publish_conversations_locked();

        is_current = (ev.convo_id == state_.current_conversation_id);
        if (is_current) {
            const bool dup = !msg_items_.empty() && msg_items_.front().is_me &&
                             msg_items_.front().sender.empty() &&
                             msg_items_.front().timestamp_ms == when &&
                             msg_items_.front().content == ev.content;
            if (!dup) {
                MessageRecord mrec;
                mrec.content = ev.content;
                mrec.timestamp_ms = when;
                mrec.is_me = true;
                mrec.message_id = ev.message_id;
                msg_items_.insert(msg_items_.begin(), std::move(mrec));
                messages_.push_front(build_message_row_locked(0u, now_ms()));
            }
        }
    }

    if (is_current) {
        refresh_debug_data_after(ev.convo_id);
    }
}

void ChatUiEngine::on_message_delivered(const ChatMessageDeliveredEv& ev) {
    if (ev.convo_id.empty() || ev.message_id.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    if (ev.convo_id != state_.current_conversation_id) return;
    for (std::size_t i = 0; i < msg_items_.size(); ++i) {
        if (msg_items_[i].message_id == ev.message_id) {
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
    const bool is_group = (ev.kind == "group");
    const std::int64_t now = now_ms();

    {
        std::lock_guard<std::mutex> lock(mu_);
        int idx = find_conversation_index_locked(ev.convo_id);
        if (idx < 0) {
            ConversationRecord rec;
            rec.conversation_id = ev.convo_id;
            rec.display_name = ev.name;
            rec.description = ev.desc;
            rec.last_activity_ms = now;
            rec.is_group = is_group;
            if (!ev.is_outgoing && ev.convo_id != state_.current_conversation_id) {
                rec.unread_total = 1u;
                rec.unread_for_invite = true;
            }
            conv_items_.push_back(std::move(rec));
        } else {
            auto& item = conv_items_[static_cast<std::size_t>(idx)];
            item.display_name = ev.name;
            item.description = ev.desc;
            item.last_activity_ms = now;
            if (!ev.is_outgoing && ev.convo_id != state_.current_conversation_id &&
                item.unread_total == 0u) {
                item.unread_total = 1u;
                item.unread_for_invite = true;
            }
        }
        sort_and_publish_conversations_locked();
    }

    enqueue_async([this] { rehydrate_conversations(); });
    if (ev.is_outgoing) {
        const std::string cid = ev.convo_id;
        enqueue_async([this, cid] {
            ::chat_ui::Select_conversation_request req;
            req.conversation_id = cid;
            (void)select_conversation(req);
        });
    }
}

void ChatUiEngine::on_conversation_updated(const std::string& convo_id) {
    enqueue_async([this, convo_id] {
        rehydrate_conversations();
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

    ::chat_ui::View_state_changed_event ev;
    bool was_current = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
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

            sync_current_conversation_meta_locked(ev);

            msg_items_.clear();
            messages_.reset({});

            member_items_.clear();
            members_.reset({});
            state_.num_members = 0u;
            state_.num_pending_members = 0u;
            ev.num_members = 0u;
            ev.num_pending_members = 0u;

            state_.debug_data_json.clear();
            ev.debug_data_json = state_.debug_data_json;
        }
    }
    if (was_current) emit_state_change(ev);
}

void ChatUiEngine::on_display_name_changed(const ChatDisplayNameChangedEv& ev) {
    record_display_name(ev.address, ev.display_name);
}

}  // namespace chat_ui_backend
