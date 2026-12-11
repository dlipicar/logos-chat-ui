.pragma library

// Rows, view state and scripted answers for chat_ui_backend under Logos.Testing's FakeBackend
// [G1035; QML surface design §5 item 7]. Field names are the view's (camelCase); uint64 values are
// decimal text.

function viewState(over) {
    const s = {
        chatStatus: 2,
        myAddress: "0xme",
        myLabel: "0xme",
        myInitials: "ME",
        myAccountName: "",
        myAccountNameSaving: false,
        myAccountNameProblem: "",
        currentConversationId: "",
        loadedConversationId: "",
        currentIsGroup: false,
        currentAvatarInitials: "",
        currentAvatarRamp: 0,
        numMembers: 0,
        numPendingMembers: 0,
        currentPeerAddress: "",
        currentPeerLabel: "",
        currentPeerName: "",
        currentHistoryOnly: false,
        currentProtocol: "",
        logDir: "",
        logRuns: [],
        errors: [],
        debugDataJson: "",
        debugDataShown: false
    };
    for (const k of Object.keys(over || {}))
        s[k] = over[k];
    return s;
}

function conversation(id, over) {
    const r = {
        conversationId: id,
        lastActivity: "1",
        unreadTotal: 0,
        isGroup: false,
        lastActivityDisplay: "now",
        avatarInitials: "AB",
        avatarRamp: 1,
        historyOnly: false,
        peerLabel: "",
        peerName: "",
        textsRevision: "1"
    };
    for (const k of Object.keys(over || {}))
        r[k] = over[k];
    return r;
}

function message(seq, over) {
    const r = {
        seq: String(seq),
        sender: "0xpeer",
        timestamp: "1700000000000",
        isMe: false,
        sameSenderAsPrevious: false,
        showDaySeparator: false,
        dayLabel: "",
        timeDisplay: "12:00",
        avatarInitials: "PE",
        avatarRamp: 2,
        delivered: false,
        senderName: ""
    };
    for (const k of Object.keys(over || {}))
        r[k] = over[k];
    return r;
}

function member(address, over) {
    const r = {
        address: address,
        label: address,
        isSelf: false,
        pending: false,
        avatarInitials: "ME",
        avatarRamp: 3,
        accountName: ""
    };
    for (const k of Object.keys(over || {}))
        r[k] = over[k];
    return r;
}

// Every action answers success, so a call is never refused for want of a script. The two `_to_show`
// methods are scripted by each test.
function scriptActions(fake) {
    fake.answer("createConversation", {
        convoId: "c-new"
    });
    fake.answer("createGroupConversationAsTyped", {
        convoId: "g-new"
    });
    fake.answer("addGroupMembers", {
        added: true
    });
    fake.answer("sendMessageAsTyped", {
        sent: true
    });
    fake.answer("selectConversation", {
        selected: true
    });
    fake.answer("saveMyAccountName", {
        saved: true
    });
    fake.answer("refreshMembers", {
        numMembers: 0,
        numPendingMembers: 0
    });
    fake.answer("refreshSessionLogs", {
        totalRuns: 0
    });
    fake.answer("refreshDebugData", {
        loaded: true
    });
    fake.answer("setDebugDataShown", {
        shown: true
    });
    fake.answer("setConversationNicknameAsTyped", {
        updated: true
    });
    fake.answer("deleteConversation", {
        deleted: true
    });
}

// [G1035; Fable W2] The methods whose recorded calls carry `word`, of all the contract's methods
// (`methods`, wire names) but the three `_as_typed` ones.
function leaks(fake, methods, word) {
    const out = [];
    for (const m of methods) {
        if (m.endsWith("_as_typed"))
            continue;
        if (JSON.stringify(fake.calls(m)).indexOf(word) >= 0)
            out.push(m);
    }
    return out;
}

// The `_as_typed` methods whose calls carry `word`.
function typed(fake, methods, word) {
    const out = [];
    for (const m of methods) {
        if (m.endsWith("_as_typed") && JSON.stringify(fake.calls(m)).indexOf(word) >= 0)
            out.push(m);
    }
    return out;
}

// [G1035; Fable W2] Scripts both `_to_show` methods to answer texts holding `word`, then drives `store`
// as the views do: the list, a thread and its header, a conversation opened, and every action the
// views take, typed text holding shown text included. Returns what the views would show.
function driveW2(test, fake, store, word) {
    fake.answer("getConversationTextsToShow", {
        conversations: [
            {
                conversationId: "c1",
                displayName: "Club " + word,
                description: "About " + word,
                preview: "Last " + word
            },
            {
                conversationId: "c2",
                preview: "Hi " + word
            }
        ]
    });
    fake.answer("getMessageTextsToShow", {
        texts: [
            {
                seq: "1",
                content: "First " + word
            },
            {
                seq: "2",
                content: "Second " + word
            }
        ]
    });
    fake.setState({
        currentConversationId: "c1",
        loadedConversationId: "c1",
        currentIsGroup: true,
        numMembers: 2
    });
    fake.setRows("conversations", [conversation("c1", {
                isGroup: true
            }), conversation("c2", {
                peerName: "Alice",
                peerLabel: "0xa1"
            })]);
    fake.setRows("messages", [message(1), message(2, {
                isMe: true
            })]);
    fake.setRows("members", [member("0xme", {
                isSelf: true
            }), member("0xa1")]);
    test.tryVerify(() => store.conversationTextsKnown("c1") && store.conversationTextsKnown("c2") && store.messageTextKnown("1") && store.messageTextKnown("2"));

    // The list, the thread and the header.
    const shown = [];
    const list = store.conversationModel;
    for (let i = 0; i < list.count; ++i) {
        const row = list.get(i);
        shown.push(store.conversationTitle(row.conversationId, row.peerName, row.peerLabel), store.conversationPreview(row.conversationId));
    }
    const thread = store.messageModel;
    for (let i = 0; i < thread.count; ++i)
        shown.push(store.messageText(thread.get(i).seq));
    test.tryCompare(store, "currentTitle", "Club " + word);
    shown.push(store.currentTitle, store.currentDescription);

    // The other conversation opened, as a click on its row does.
    store.selectConversation("c2");
    fake.setState({
        currentConversationId: "c2",
        loadedConversationId: "c2",
        currentIsGroup: false,
        currentPeerName: "Alice",
        currentPeerLabel: "0xa1"
    });
    test.tryCompare(store, "currentTitle", "Alice");
    test.tryVerify(() => fake.calls("getMessageTextsToShow").some(c => c.conversationId === "c2") && store.messageTextKnown("1"));
    shown.push(store.messageText("1"));

    // Every other action the views take.
    store.createConversation("0xb2");
    store.addMembers("c1", ["0xc3"]);
    store.saveMyAccountName("Me");
    store.refreshLogRuns();
    store.refreshDebugData();
    store.debugDataShown = true;
    store.debugDataShown = false;
    store.deleteConversation("c9");
    // What the person types may hold shown text (a quote, a copied title): it goes as typed.
    store.createGroup("Re " + shown[0], "From " + shown[1]);
    store.setConversationNickname("c1", shown[0] + " too");
    store.drafts.setDraft("c2", "Quote: " + store.messageText("1"));
    store.drafts.submit("c2");
    test.tryVerify(() => !store.drafts.sending("c2") && store.drafts.draft("c2") === "");
    test.tryVerify(() => fake.callCount("deleteConversation") === 1 && fake.callCount("setConversationNicknameAsTyped") === 1 && fake.callCount("createGroupConversationAsTyped") === 1 && fake.callCount("setDebugDataShown") === 2);
    return shown;
}
