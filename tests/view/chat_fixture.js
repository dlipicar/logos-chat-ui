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

// The items a list view holds now, in row order.
function delegates(list) {
    const out = [];
    for (let i = 0; i < list.count; ++i) {
        const d = list.itemAtIndex(i);
        if (d)
            out.push(d);
    }
    return out;
}

// [G1035; Fable W2] The views' half of W2: `main` (Main.qml) under the fake, with both `_to_show`
// methods answering texts holding `word`. Reads what the list, the thread and the header show, opens
// the other conversation by a click on its row, and sends from the composer: a failed send keeps the
// text, a sent one clears it. Returns what the views showed.
function driveViews(test, fake, main, word) {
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

    const convList = test.findChild(main, "conversationList");
    const thread = test.findChild(main, "threadList");
    const composer = test.findChild(main, "composer");
    const title = test.findChild(main, "threadTitle");
    const description = test.findChild(main, "threadDescription");
    test.verify(convList && thread && composer && title && description, "the views' items");

    // The list, the thread and the header.
    test.tryVerify(() => delegates(convList).length === 2 && delegates(convList).map(d => d.title).sort().join("|") === ["Alice", "Club " + word].sort().join("|"));
    test.tryVerify(() => delegates(convList).every(d => d.preview.indexOf(word) >= 0));
    test.tryVerify(() => delegates(thread).length === 2 && delegates(thread).every(d => d.content.indexOf(word) >= 0));
    test.tryCompare(title, "text", "Club " + word);
    test.tryCompare(description, "text", "About " + word);
    const shown = delegates(convList).map(d => d.preview).concat(delegates(thread).map(d => d.content), [title.text, description.text]);

    // c2 opened by a click on its row: the header follows before the backend does.
    const row2 = delegates(convList).find(d => d.conversationId === "c2");
    test.mouseClick(row2);
    test.tryCompare(title, "text", "Alice");
    test.tryVerify(() => fake.callCount("selectConversation") >= 1);
    test.compare(fake.calls("selectConversation").slice(-1)[0].conversationId, "c2");
    fake.setState({
        currentConversationId: "c2",
        loadedConversationId: "c2",
        currentIsGroup: false,
        currentPeerName: "Alice",
        currentPeerLabel: "0xa1"
    });
    test.tryCompare(title, "text", "Alice");
    test.tryVerify(() => delegates(thread).length === 2 && delegates(thread).every(d => d.content.indexOf(word) >= 0));

    // The composer: what the person types may quote a shown text, and goes as typed. A failed send
    // keeps it; a sent one clears it.
    const sendButton = test.findChild(main, "sendButton");
    const sendsBefore = fake.callCount("sendMessageAsTyped");
    composer.text = "Quote: " + shown[2];
    fake.hold("sendMessageAsTyped");
    fake.fail("sendMessageAsTyped", {
        code: "send-failed"
    });
    test.mouseClick(sendButton);
    test.tryVerify(() => fake.callCount("sendMessageAsTyped") === sendsBefore + 1);
    test.verify(composer.sending, "read-only while the send waits");
    fake.release("sendMessageAsTyped");
    test.tryVerify(() => !composer.sending);
    test.compare(composer.text, "Quote: " + shown[2]);
    fake.answerOnce("sendMessageAsTyped", {
        sent: true
    });
    test.mouseClick(sendButton);
    test.tryCompare(composer, "text", "");
    test.compare(fake.calls("sendMessageAsTyped").slice(-1)[0].content, "Quote: " + shown[2]);
    return shown;
}
