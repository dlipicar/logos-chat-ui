import QtQuick

// The composer's drafts, one per conversation, in memory only while the view runs [Fable C6].
// A draft is kept until sendMessageAsTyped answers [G1035]: it is cleared once the message went, and
// stays, to be sent again, when it did not. One send per conversation at a time.
QtObject {
    id: root

    // send(conversationId, text): sendMessageAsTyped's call, a thenable answering {sent}; null when
    // nothing was sent.
    property var send: null
    // Raised at every change, so a binding that reads draft() or sending() follows it.
    property int version: 0

    property var _drafts: ({})    // conversation id -> the text typed
    property var _sending: ({})   // conversation id -> the text being sent

    // The draft of a conversation whose message went was cleared.
    signal cleared(string conversationId)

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
        root._sending[conversationId] = text;
        root.version += 1;
        const send = root.send;
        const call = send(conversationId, text);
        if (!call) {
            root._answered(conversationId, text, false);
            return false;
        }
        call.then(answer => root._answered(conversationId, text, answer !== undefined && answer.sent === true), () => root._answered(conversationId, text, false));
        return true;
    }

    function _answered(conversationId: string, text: string, sent: bool) {
        delete root._sending[conversationId];
        if (sent && (root._drafts[conversationId] ?? "").trim() === text) {
            delete root._drafts[conversationId];
            root.cleared(conversationId);
        }
        root.version += 1;
    }
}
