import QtQuick

import Logos.View 1.0

// The one reader of Logos.View's Backend [G1035; QML surface design §6 step 2]: chat_ui_backend's view
// state as bindings, its three list models, the texts the rows name, and its actions. The views read
// this store and never Backend.
//
// Texts are read through the two `_to_show` methods and never from a row [G1035; Fable A1, U1]. The
// store keeps them in two maps in memory, seq -> text and conversation id -> texts, filled when rows
// are inserted or a list resets, read again when a conversation's texts_revision moves, and pruned
// with the rows [Fable A2, A3]. What the person types goes to the backend only through the three
// `_as_typed` methods, and a shown text goes back only through one of them [Fable W2]. Nothing goes to
// a file, a setting or a log [Fable C6].
QtObject {
    id: root

    // chat_status (uint32) of chat_ui_backend.
    readonly property int statusStopped: 0
    readonly property int statusInitialising: 1
    readonly property int statusOnline: 2
    readonly property int statusError: 3
    readonly property int statusOffline: 4

    readonly property bool ready: Backend.ready
    // Each starts on its first read [§3.7].
    readonly property var conversationModel: Backend.conversations
    readonly property var messageModel: Backend.messages
    readonly property var memberModel: Backend.members

    readonly property int chatStatus: Backend.chatStatus ?? statusStopped
    readonly property bool online: chatStatus === statusOnline
    // Delivery's node runs, online or offline, so the actions work.
    readonly property bool running: online || chatStatus === statusOffline
    readonly property bool hasError: chatStatus === statusError

    readonly property string currentConversationId: Backend.currentConversationId ?? ""
    // The conversation the message list holds.
    readonly property string loadedConversationId: Backend.loadedConversationId ?? ""
    readonly property bool currentIsGroup: Backend.currentIsGroup ?? false
    readonly property string currentAvatarInitials: Backend.currentAvatarInitials ?? ""
    readonly property int currentAvatarRamp: Backend.currentAvatarRamp ?? 0
    readonly property int memberCount: Backend.numMembers ?? 0
    readonly property int pendingMemberCount: Backend.numPendingMembers ?? 0
    readonly property string currentPeerAddress: Backend.currentPeerAddress ?? ""
    readonly property string currentPeerLabel: Backend.currentPeerLabel ?? ""
    // The peer's published display name, not marked [G1035].
    readonly property string currentPeerName: Backend.currentPeerName ?? ""
    // The current conversation is from a previous session, kept for its history only.
    readonly property bool currentHistoryOnly: Backend.currentHistoryOnly ?? false
    // The protocol the current conversation runs ("GroupV3").
    readonly property string currentProtocol: Backend.currentProtocol ?? ""
    // Only GroupV3 reports when another member received a message.
    readonly property bool currentTracksDelivery: currentProtocol === "GroupV3"
    // This account's own address, empty until the module has initialised, and its short form.
    readonly property string myAddress: Backend.myAddress ?? ""
    readonly property string myLabel: Backend.myLabel ?? ""
    readonly property string myInitials: Backend.myInitials ?? ""
    // The name this account set; empty when it set none.
    readonly property string myAccountName: Backend.myAccountName ?? ""
    readonly property bool myAccountNameSaving: Backend.myAccountNameSaving ?? false
    readonly property string myAccountNameProblem: Backend.myAccountNameProblem ?? ""

    // The run's logs: every failure it reported, every run each writer kept, and the directory they
    // share.
    readonly property var errors: Backend.errors ?? []
    readonly property var logRuns: (Backend.logRuns ?? []).map(r => ({
                writer: r.writer ?? "",
                label: r.label ?? "",
                sizeLabel: r.sizeLabel ?? "",
                fileCount: Number(r.totalFiles ?? 0),
                path: r.path ?? "",
                paths: r.paths ?? "",
                stamp: r.stamp ?? "",
                current: Boolean(r.current)
            }))
    readonly property string logDir: Backend.logDir ?? ""

    // What the current conversation reports about itself for debugging, kept current by the backend
    // while debugDataShown is set.
    readonly property var debugData: {
        const raw = Backend.debugDataJson ?? "";
        if (raw === "")
            return ({});
        try {
            const parsed = JSON.parse(raw);
            return parsed && typeof parsed === "object" ? parsed : ({});
        } catch (e) {
            return ({});
        }
    }
    property bool debugDataShown: false
    onDebugDataShownChanged: {
        if (Backend.ready)
            Backend.setDebugDataShown({
                shown: root.debugDataShown
            });
    }

    // Short connectivity label for the account card.
    readonly property string statusLabel: {
        if (!Backend.ready)
            return qsTr("Starting...");
        switch (chatStatus) {
        case statusStopped:
            return qsTr("Stopped");
        case statusInitialising:
            return qsTr("Initialising...");
        case statusOnline:
            return qsTr("Online");
        case statusOffline:
            return qsTr("Offline");
        case statusError:
            return qsTr("Error");
        default:
            return "";
        }
    }

    // ── The texts [G1035; Fable A1-A5, U1] ──

    // conversation id -> {displayName, description, preview}, each "" when the conversation has none.
    readonly property TextsCache conversationTexts: TextsCache {
        model: Backend.conversations
        keyRole: "conversationId"
        revisionRole: "textsRevision"
        ask: (scope, ids) => Backend.getConversationTextsToShow({
                conversationIds: ids
            })
        entries: answer => (answer.conversations ?? []).map(c => [c.conversationId, {
                        displayName: c.displayName ?? "",
                        description: c.description ?? "",
                        preview: c.preview ?? ""
                    }])
    }

    // seq -> the message's text, for the thread the message list holds.
    readonly property TextsCache messageTexts: TextsCache {
        model: Backend.messages
        keyRole: "seq"
        scoped: true
        scope: root.loadedConversationId
        ask: (conversationId, seqs) => Backend.getMessageTextsToShow({
                conversationId: conversationId,
                seqs: seqs
            })
        entries: answer => (answer.texts ?? []).map(t => [t.seq, t.content])
    }

    // [G1035] A conversation's title: its display name (a nickname, else a group's name), else the
    // peer's published name, else the peer's short address.
    function conversationTitle(conversationId: string, peerName: string, peerLabel: string): string {
        const texts = root.conversationTexts.value(conversationId);
        if (texts !== undefined && texts.displayName !== "")
            return texts.displayName;
        return peerName !== "" ? peerName : peerLabel;
    }
    function conversationDescription(conversationId: string): string {
        const texts = root.conversationTexts.value(conversationId);
        return texts === undefined ? "" : texts.description;
    }
    function conversationPreview(conversationId: string): string {
        const texts = root.conversationTexts.value(conversationId);
        return texts === undefined ? "" : texts.preview;
    }
    // Whether a conversation's texts have arrived, so "no preview" can be told from "not yet".
    function conversationTextsKnown(conversationId: string): bool {
        return root.conversationTexts.has(conversationId);
    }
    function messageText(seq: string): string {
        return root.messageTexts.value(seq) ?? "";
    }
    function messageTextKnown(seq: string): bool {
        return root.messageTexts.has(seq);
    }

    // The thread header [G1035]: the fetched display name, else the peer's published name, else its
    // short address; the description from the texts.
    readonly property string currentTitle: conversationTitle(currentConversationId, currentPeerName, currentPeerLabel)
    readonly property string currentDescription: conversationDescription(currentConversationId)

    // The composer's drafts, kept until sendMessageAsTyped answers [G1035].
    readonly property ComposerDrafts drafts: ComposerDrafts {
        send: (conversationId, text) => root.sendMessage(conversationId, text)
    }

    // The backend's one-shot events, relayed so the views never touch Backend.
    signal errorOccurred(string message)
    // The name saveMyAccountName sent was published.
    signal myAccountNameSaved

    // ── Actions: named parameter objects, camelCase [§3.2] ──

    function selectConversation(conversationId: string) {
        if (conversationId !== "")
            Backend.selectConversation({
                conversationId: conversationId
            });
    }
    // Text the person typed [G1035]. Returns the call, so the composer keeps its draft until it
    // answers; null when nothing was sent.
    function sendMessage(conversationId: string, text: string): var {
        if (conversationId === "")
            return null;
        return Backend.sendMessageAsTyped({
            conversationId: conversationId,
            content: text
        });
    }
    function createConversation(address: string) {
        Backend.createConversation({
            peerAddress: address
        });
    }
    // Text the person typed [G1035].
    function createGroup(name: string, description: string) {
        Backend.createGroupConversationAsTyped({
            name: name,
            description: description
        });
    }
    function addMembers(conversationId: string, addresses) {
        if (conversationId !== "")
            Backend.addGroupMembers({
                conversationId: conversationId,
                peerAddresses: addresses
            });
    }
    function saveMyAccountName(name: string) {
        Backend.saveMyAccountName({
            name: name
        });
    }
    function refreshLogRuns() {
        Backend.refreshSessionLogs();
    }
    function refreshDebugData() {
        Backend.refreshDebugData();
    }
    // Text the person typed [G1035].
    function setConversationNickname(conversationId: string, nickname: string) {
        if (conversationId !== "")
            Backend.setConversationNicknameAsTyped({
                conversationId: conversationId,
                nickname: nickname
            });
    }
    function deleteConversation(conversationId: string) {
        if (conversationId !== "")
            Backend.deleteConversation({
                conversationId: conversationId
            });
    }

    property Connections _backendSignals: Connections {
        target: Backend

        function onReadyChanged() {
            if (Backend.ready && root.debugDataShown)
                Backend.setDebugDataShown({
                    shown: true
                });
        }
        function onStopped(error) {
            root.errorOccurred(qsTr("chat_ui_backend disconnected unexpectedly."));
        }
        // An error event's message is a reason, never text a person wrote [G1035].
        function onError(event) {
            const message = event.message ?? "";
            if (message !== "")
                root.errorOccurred(message);
        }
        function onMyAccountNameSaved(event) {
            root.myAccountNameSaved();
        }
    }
}
