import QtQuick

// The composer's drafts, one per conversation, in memory only while the view runs [Fable C6].
// A draft is kept until sendMessageAsTyped answers [G1035]: it is cleared once the message went, and
// stays, to be sent again, when it did not. One send per conversation at a time.
//
// An answer that never comes [IMPL]: logosd ends a view's call at its 30 s default deadline, and a
// closed connection fails every call under way, so the send normally fails and the draft stays. For
// an answer that comes neither way (a stalled connection, a backend that holds the call), the send
// is given up after answerTimeoutMs, a little after that deadline: the composer is editable again
// with the draft in it, and the late answer, when it comes, changes nothing. If that message did go,
// it shows in the thread as its row arrives.
QtObject {
    id: root

    // send(conversationId, text): sendMessageAsTyped's call, a thenable answering {sent}; null when
    // nothing was sent.
    property var send: null
    // How long a send waits for its answer before it is given up [IMPL].
    property int answerTimeoutMs: 35000
    // Raised at every change, so a binding that reads draft() or sending() follows it.
    property int version: 0

    property var _drafts: ({})    // conversation id -> the text typed
    property var _sending: ({})   // conversation id -> {text, token, deadline}, while a send waits
    property int _token: 0

    // The draft of a conversation whose message went was cleared.
    signal cleared(string conversationId)
    // A send got no answer in answerTimeoutMs and was given up; its draft stays.
    signal gaveUp(string conversationId)

    function draft(conversationId: string): string {
        root.version;
        return root._drafts[conversationId] ?? "";
    }
    function sending(conversationId: string): bool {
        root.version;
        return root._sending[conversationId] !== undefined;
    }
    function setDraft(conversationId: string, text: string) {
        if (conversationId === "" || (root._drafts[conversationId] ?? "") === text)
            return;
        if (text === "")
            delete root._drafts[conversationId];
        else
            root._drafts[conversationId] = text;
        root.version += 1;
    }

    // Sends the conversation's draft, trimmed. False when there is nothing to send, or a send of it is
    // under way.
    function submit(conversationId: string): bool {
        const text = root.draft(conversationId).trim();
        if (conversationId === "" || text === "" || root.sending(conversationId) || !root.send)
            return false;
        root._token += 1;
        const token = root._token;
        root._sending[conversationId] = {
            text: text,
            token: token,
            deadline: Date.now() + root.answerTimeoutMs
        };
        root.version += 1;
        root._schedule();
        const send = root.send;
        const call = send(conversationId, text);
        if (!call) {
            root._answered(conversationId, token, false);
            return false;
        }
        call.then(answer => root._answered(conversationId, token, answer !== undefined && answer.sent === true), () => root._answered(conversationId, token, false));
        return true;
    }

    // Only the answer to the send under way counts: one that comes after its send was given up, or
    // after another send started, is dropped.
    function _answered(conversationId: string, token: int, sent: bool) {
        const pending = root._sending[conversationId];
        if (pending === undefined || pending.token !== token)
            return;
        delete root._sending[conversationId];
        if (sent && (root._drafts[conversationId] ?? "").trim() === pending.text) {
            delete root._drafts[conversationId];
            root.cleared(conversationId);
        }
        root.version += 1;
    }

    // Gives up the sends past their deadline, and sets the clock for the next one.
    function _expire() {
        const now = Date.now();
        for (const conversationId of Object.keys(root._sending)) {
            if (root._sending[conversationId].deadline <= now) {
                delete root._sending[conversationId];
                root.version += 1;
                root.gaveUp(conversationId);
            }
        }
        root._schedule();
    }

    function _schedule() {
        let next = 0;
        for (const conversationId of Object.keys(root._sending)) {
            const deadline = root._sending[conversationId].deadline;
            if (next === 0 || deadline < next)
                next = deadline;
        }
        if (next === 0) {
            root._clock.stop();
            return;
        }
        root._clock.interval = Math.max(1, next - Date.now());
        root._clock.restart();
    }

    property Timer _clock: Timer {
        onTriggered: root._expire()
    }
}
