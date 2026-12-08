import QtQuick

// `logos` is host-injected by LogosQmlBridge v2; static analysis does not see it.
// qmllint disable unqualified

// The sole reader of the host `logos` context: resolves `chat_ui_backend` and
// its three CborListModel replicas (`conversations`, `messages`, `members`),
// exposes the view state as reactive bindings, and wraps all backend actions.
QtObject {
    id: root

    // ChatStatus enum constants matching `chat_ui_backend` (`chat_status: uint32`).
    readonly property int statusStopped: 0
    readonly property int statusInitialising: 1
    readonly property int statusOnline: 2
    readonly property int statusError: 3
    readonly property int statusOffline: 4

    readonly property string moduleName: "chat_ui_backend"
    readonly property var backend: typeof logos !== "undefined" && logos ? logos.module(moduleName) : null
    readonly property var conversationModel: typeof logos !== "undefined" && logos ? logos.model(moduleName, "conversations", true) : null
    readonly property var messageModel: typeof logos !== "undefined" && logos ? logos.model(moduleName, "messages", true) : null
    readonly property var memberModel: typeof logos !== "undefined" && logos ? logos.model(moduleName, "members", true) : null

    property bool ready: backend !== null && typeof logos !== "undefined" && logos ? logos.isViewModuleReady(moduleName) : false
    property bool _initRequested: false

    readonly property int chatStatus: backend && backend.chatStatus !== undefined ? Number(backend.chatStatus) : statusStopped
    readonly property bool online: backend ? chatStatus === statusOnline : false
    // Delivery's node runs, online or offline, so the actions work.
    readonly property bool running: online || (backend ? chatStatus === statusOffline : false)
    readonly property bool hasError: backend ? chatStatus === statusError : false

    // The delivery node: whether it was already running when Chat opened, and
    // the network Chat asks for when it starts the node itself.
    readonly property bool deliveryAdopted: Boolean(backend && backend.deliveryAdopted)
    readonly property string deliveryPreset: backend && backend.deliveryPreset ? String(backend.deliveryPreset) : ""
    readonly property string currentConversationId: backend && backend.currentConversationId ? String(backend.currentConversationId) : ""
    readonly property string loadedConversationId: backend && backend.loadedConversationId ? String(backend.loadedConversationId) : ""
    readonly property bool currentIsGroup: Boolean(backend && backend.currentIsGroup)
    readonly property string currentDisplayName: backend && backend.currentDisplayName ? String(backend.currentDisplayName) : ""
    readonly property string currentDescription: backend && backend.currentDescription ? String(backend.currentDescription) : ""
    readonly property string currentAvatarInitials: backend && backend.currentAvatarInitials ? String(backend.currentAvatarInitials) : ""
    readonly property int currentAvatarRamp: backend && backend.currentAvatarRamp !== undefined ? Number(backend.currentAvatarRamp) : 0
    readonly property int memberCount: backend && backend.numMembers !== undefined ? Number(backend.numMembers) : 0
    readonly property int pendingMemberCount: backend && backend.numPendingMembers !== undefined ? Number(backend.numPendingMembers) : 0
    readonly property string currentPeerAddress: backend && backend.currentPeerAddress ? String(backend.currentPeerAddress) : ""
    readonly property string currentPeerLabel: backend && backend.currentPeerLabel ? String(backend.currentPeerLabel) : ""
    // The current conversation is from a previous session, kept for its history only.
    readonly property bool currentHistoryOnly: Boolean(backend && backend.currentHistoryOnly)
    // The protocol the current conversation runs ("GroupV3").
    readonly property string currentProtocol: backend && backend.currentProtocol ? String(backend.currentProtocol) : ""
    // Only GroupV3 reports when another member received a message.
    readonly property bool currentTracksDelivery: currentProtocol === "GroupV3"
    // This account's own address, empty until the module has initialised, and its short form.
    readonly property string myAddress: backend && backend.myAddress ? String(backend.myAddress) : ""
    readonly property string myLabel: backend && backend.myLabel ? String(backend.myLabel) : ""
    readonly property string myInitials: backend && backend.myInitials ? String(backend.myInitials) : ""
    // The name this account set; empty when it set none.
    readonly property string myAccountName: backend && backend.myAccountName ? String(backend.myAccountName) : ""
    readonly property bool myAccountNameSaving: Boolean(backend && backend.myAccountNameSaving)
    readonly property string myAccountNameProblem: backend && backend.myAccountNameProblem ? String(backend.myAccountNameProblem) : ""

    // The run's logs: every failure it reported, every run each writer kept, and the directory they share.
    readonly property var errors: backend && backend.errors ? backend.errors : []
    readonly property var logRuns: {
        const raw = backend && backend.logRuns ? backend.logRuns : [];
        const out = [];
        for (let i = 0; i < raw.length; ++i) {
            const r = raw[i];
            out.push({
                writer: r.writer ?? "",
                label: r.label ?? "",
                sizeLabel: r.sizeLabel ?? r.size_label ?? "",
                fileCount: Number(r.fileCount ?? r.totalFiles ?? r.total_files ?? 0),
                path: r.path ?? "",
                paths: r.paths ?? "",
                stamp: r.stamp ?? "",
                current: Boolean(r.current)
            });
        }
        return out;
    }
    readonly property string logDir: backend && backend.logDir ? String(backend.logDir) : ""

    // What the current conversation reports about itself for debugging, kept
    // current by the backend while debugDataShown is set.
    readonly property var debugData: {
        const raw = backend && backend.debugDataJson ? String(backend.debugDataJson) : "";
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
        if (root.backend && root.ready)
            root.backend.setDebugDataShown({ shown: root.debugDataShown });
    }

    // Short connectivity label for the account card.
    readonly property string statusLabel: {
        if (!backend)
            return qsTr("No backend");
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

    // Backend one-shot signals, relayed so the view never touches the backend object directly.
    signal errorOccurred(string message)
    signal sendFailed(string conversationId, string content)
    // The name saveMyAccountName sent was published.
    signal myAccountNameSaved

    function _maybeInitChat() {
        if (!root.ready || !root.backend)
            return;
        if (root.debugDataShown)
            root.backend.setDebugDataShown({ shown: true });
        if (!root._initRequested && root.chatStatus === root.statusStopped) {
            root._initRequested = true;
            root.backend.initChat({});
        }
    }

    Component.onCompleted: {
        root.ready = root.backend !== null && typeof logos !== "undefined" && logos && logos.isViewModuleReady(root.moduleName);
        if (root.ready)
            root._maybeInitChat();
    }

    // Actions. Discrete effects, so imperative here is appropriate.
    // Pass named parameter objects so argument binding is independent of canonical CBOR field order.
    function selectConversation(conversationId) {
        if (backend)
            backend.selectConversation({ conversation_id: conversationId });
    }
    function sendMessage(conversationId, text) {
        if (backend && conversationId !== "")
            backend.sendMessage({ conversation_id: conversationId, content: text });
    }
    function createConversation(address) {
        if (backend)
            backend.createConversation({ peer_address: address });
    }
    function createGroup(name, description) {
        if (backend)
            backend.createGroupConversation({ name: name, description: description });
    }
    function addMembers(conversationId, addresses) {
        if (backend && conversationId !== "")
            backend.addGroupMembers({ conversation_id: conversationId, peer_addresses: addresses });
    }
    function saveMyAccountName(name) {
        if (backend)
            backend.saveMyAccountName({ name: name });
    }
    function refreshLogRuns() {
        if (backend)
            backend.refreshSessionLogs();
    }
    function refreshDebugData() {
        if (backend)
            backend.refreshDebugData();
    }
    function setConversationNickname(conversationId, nickname) {
        if (backend && conversationId !== "")
            backend.setConversationNickname({ conversation_id: conversationId, nickname: nickname });
    }
    function deleteConversation(conversationId) {
        if (backend && conversationId !== "")
            backend.deleteConversation({ conversation_id: conversationId });
    }

    property Connections _bridgeSignals: Connections {
        target: typeof logos !== "undefined" && logos ? logos : null
        ignoreUnknownSignals: true

        function onViewModuleReadyChanged(mod, isReady) {
            if (mod !== root.moduleName && mod !== "chat_ui")
                return;
            root.ready = isReady && root.backend !== null;
            if (root.ready)
                root._maybeInitChat();
        }

        function onViewModuleCrashed(mod) {
            if (mod !== root.moduleName && mod !== "chat_ui")
                return;
            root.ready = false;
            root._initRequested = false;
            root.errorOccurred(qsTr("chat_ui_backend disconnected unexpectedly."));
        }
    }

    property Connections _backendSignals: Connections {
        target: root.backend
        ignoreUnknownSignals: true

        function onError(payload) {
            const msg = payload && payload.message ? String(payload.message) : String(payload || "");
            if (msg !== "")
                root.errorOccurred(msg);
        }
        function onSendFailed(payload) {
            const cid = payload ? String(payload.conversation_id ?? payload.conversationId ?? "") : "";
            const text = payload ? String(payload.content ?? "") : "";
            root.sendFailed(cid, text);
        }
        function onMyAccountNameSaved(payload) {
            root.myAccountNameSaved();
        }
    }
}
