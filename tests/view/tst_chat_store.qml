// ChatStore on Logos.View under Logos.Testing's FakeBackend [G1035; QML surface design §6 step 2]:
// the texts maps (filled on a list's reset, refetched when texts_revision moves, cleared on a reset,
// a removed row's text gone), the title fallbacks of a row and of the thread header, the composer's
// draft kept until sendMessageAsTyped answers, and the relayed events.
//
// FakeBackend changes a list only by a new snapshot (setRows), which the model reads as a reset; the
// insert, update and remove deltas are covered by tst_texts_cache over a ListModel.
import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0
import "../../src/qml"
import "chat_fixture.js" as Fixture

TestCase {
    id: test
    name: "ChatStore"
    when: Backend.ready

    FakeHost {
        id: host
    }
    FakeBackend {
        id: fake
        contract: "chat_ui_backend.lcnbd"
        host: host
        state: Fixture.viewState({})
        Component.onCompleted: Fixture.scriptActions(fake)
    }
    ChatStore {
        id: store
    }
    SignalSpy {
        id: draftCleared
        target: store.drafts
        signalName: "cleared"
    }
    SignalSpy {
        id: gaveUp
        target: store.drafts
        signalName: "gaveUp"
    }
    SignalSpy {
        id: errorSpy
        target: store
        signalName: "errorOccurred"
    }
    SignalSpy {
        id: nameSavedSpy
        target: store
        signalName: "myAccountNameSaved"
    }

    // t1: a group with a name and a description; t2: a direct conversation whose peer published a
    // name; t3: one whose peer did not, and whose texts the backend leaves out.
    function loadConversations(revision2) {
        fake.answer("getConversationTextsToShow", {
            conversations: [
                {
                    conversationId: "t1",
                    displayName: "Book club",
                    description: "Monthly"
                },
                {
                    conversationId: "t2",
                    preview: "hey"
                }
            ]
        });
        fake.setRows("conversations", [Fixture.conversation("t1", {
                isGroup: true
            }), Fixture.conversation("t2", {
                peerName: "Alice",
                peerLabel: "0xa1",
                textsRevision: revision2 || "1"
            }), Fixture.conversation("t3", {
                peerLabel: "0xc3"
            })]);
        tryVerify(() => store.conversationModel.count === 3 && store.conversationTextsKnown("t1") && store.conversationTextsKnown("t2"));
    }

    // The title a row of the list shows, as ConversationsPane asks for it.
    function rowTitle(conversationId) {
        const list = store.conversationModel;
        for (let i = 0; i < list.count; ++i) {
            const row = list.get(i);
            if (row.conversationId === conversationId)
                return store.conversationTitle(row.conversationId, row.peerName, row.peerLabel);
        }
        return undefined;
    }

    function test_rowTitleFallbacks() {
        loadConversations();
        compare(rowTitle("t1"), "Book club");   // the fetched display name
        compare(rowTitle("t2"), "Alice");       // else the peer's published name
        compare(rowTitle("t3"), "0xc3");        // else the peer's short address
        verify(!store.conversationTextsKnown("t3"), "a key the backend leaves out stays out");
        compare(store.conversationPreview("t2"), "hey");
        compare(store.conversationDescription("t1"), "Monthly");
        const calls = fake.calls("getConversationTextsToShow");
        compare(calls[calls.length - 1].conversationIds.slice().sort(), ["t1", "t2", "t3"]);
    }

    function test_headerTitleFallbacks() {
        loadConversations();
        fake.setState({
            currentConversationId: "t2",
            currentPeerName: "Alice",
            currentPeerLabel: "0xa1",
            currentIsGroup: false
        });
        tryCompare(store, "currentTitle", "Alice");
        compare(store.currentDescription, "");
        fake.setState({
            currentConversationId: "t1",
            currentPeerName: "",
            currentPeerLabel: "",
            currentIsGroup: true
        });
        tryCompare(store, "currentTitle", "Book club");
        compare(store.currentDescription, "Monthly");
        fake.setState({
            currentConversationId: "t3",
            currentPeerName: "",
            currentPeerLabel: "0xc3",
            currentIsGroup: false
        });
        tryCompare(store, "currentTitle", "0xc3");
    }

    // [Fable A2] A nickname set on t2 moves its texts_revision; the store asks again and the nickname
    // wins over the peer's name.
    function test_textsRevisionRefetches() {
        // FakeBackend moves a revision only by a new snapshot, a reset; the update delta is
        // tst_texts_cache's test_aMovedRevisionAsksAgain, over the field the store names here.
        compare(store.conversationTexts.keyRole, "conversationId");
        compare(store.conversationTexts.revisionRole, "textsRevision");
        loadConversations();
        compare(rowTitle("t2"), "Alice");
        const before = fake.callCount("getConversationTextsToShow");
        fake.answer("getConversationTextsToShow", {
            conversations: [
                {
                    conversationId: "t2",
                    displayName: "Ali",
                    preview: "hey"
                }
            ]
        });
        fake.setRows("conversations", [Fixture.conversation("t1", {
                isGroup: true
            }), Fixture.conversation("t2", {
                peerName: "Alice",
                peerLabel: "0xa1",
                textsRevision: "2"
            }), Fixture.conversation("t3", {
                peerLabel: "0xc3"
            })]);
        tryVerify(() => rowTitle("t2") === "Ali");
        verify(fake.callCount("getConversationTextsToShow") > before);
    }

    // [Fable A3] A reset clears the map; a row that went takes its text with it.
    function test_resetClearsTheMap() {
        loadConversations();
        compare(store.conversationTexts.size(), 2);
        fake.hold("getConversationTextsToShow");
        fake.setRows("conversations", [Fixture.conversation("t1", {
                isGroup: true
            })]);
        tryVerify(() => store.conversationModel.count === 1);
        compare(store.conversationTexts.size(), 0);
        verify(!store.conversationTextsKnown("t2"));
        fake.release("getConversationTextsToShow");
        tryVerify(() => store.conversationTextsKnown("t1"));
        verify(!store.conversationTextsKnown("t2"), "t2's row went, so its text is not taken from the answer");
        compare(store.conversationTexts.size(), 1);
    }

    function test_messageTexts() {
        fake.answer("getMessageTextsToShow", {
            texts: [
                {
                    seq: "1",
                    content: "one"
                },
                {
                    seq: "2",
                    content: "two"
                }
            ]
        });
        fake.setState({
            currentConversationId: "m1",
            loadedConversationId: "m1"
        });
        fake.setRows("messages", [Fixture.message(1), Fixture.message(2), Fixture.message(3)]);
        tryVerify(() => store.messageModel.count === 3 && store.messageTextKnown("1") && store.messageTextKnown("2"));
        compare(store.messageText("1"), "one");
        compare(store.messageText("2"), "two");
        verify(!store.messageTextKnown("3"), "a seq the backend leaves out stays out");
        const calls = fake.calls("getMessageTextsToShow");
        const last = calls[calls.length - 1];
        compare(last.conversationId, "m1");
        compare(last.seqs.slice().sort(), ["1", "2", "3"]);

        // [Fable A3] The thread's rows go: their texts with them.
        fake.setRows("messages", [Fixture.message(1)]);
        tryVerify(() => store.messageModel.count === 1 && store.messageTextKnown("1"));
        verify(!store.messageTextKnown("2"));
        compare(store.messageTexts.size(), 1);

        // Another thread loaded: nothing of the previous one is kept.
        fake.hold("getMessageTextsToShow");
        fake.setState({
            currentConversationId: "m2",
            loadedConversationId: "m2"
        });
        tryCompare(store, "loadedConversationId", "m2");
        compare(store.messageTexts.size(), 0);
        fake.release("getMessageTextsToShow");
        tryVerify(() => store.messageTextKnown("1"));
        const again = fake.calls("getMessageTextsToShow");
        compare(again[again.length - 1].conversationId, "m2");
    }

    // [G1035] Each ask holds 1 to 64 keys.
    function test_messageAsksInBatchesOf64() {
        fake.answer("getMessageTextsToShow", {
            texts: []
        });
        fake.setState({
            currentConversationId: "b1",
            loadedConversationId: "b1"
        });
        tryCompare(store, "loadedConversationId", "b1");
        wait(50);   // the ask the new scope made is in
        const before = fake.callCount("getMessageTextsToShow");
        const rows = [];
        for (let i = 1; i <= 130; ++i)
            rows.push(Fixture.message(i));
        fake.setRows("messages", rows);
        tryVerify(() => store.messageModel.count === 130 && fake.callCount("getMessageTextsToShow") >= before + 3);
        wait(50);
        const sizes = fake.calls("getMessageTextsToShow").slice(before).map(c => c.seqs.length);
        compare(sizes, [64, 64, 2]);
    }

    // [G1035] The composer's draft is kept until sendMessageAsTyped answers, and kept when the send
    // failed, whichever way it failed.
    function test_draftKeptUntilTheSendAnswers() {
        draftCleared.clear();
        store.drafts.setDraft("d1", "hello there");

        fake.hold("sendMessageAsTyped");
        fake.fail("sendMessageAsTyped", {
            code: "send-failed"
        });
        verify(store.drafts.submit("d1"));
        verify(store.drafts.sending("d1"));
        verify(!store.drafts.submit("d1"), "one send at a time");
        compare(store.drafts.draft("d1"), "hello there");
        fake.release("sendMessageAsTyped");
        tryVerify(() => !store.drafts.sending("d1"));
        compare(store.drafts.draft("d1"), "hello there");

        fake.refuse("sendMessageAsTyped", "UNAVAILABLE");
        verify(store.drafts.submit("d1"));
        tryVerify(() => !store.drafts.sending("d1"));
        compare(store.drafts.draft("d1"), "hello there");

        fake.answerOnce("sendMessageAsTyped", {
            sent: false
        });
        verify(store.drafts.submit("d1"));
        tryVerify(() => !store.drafts.sending("d1"));
        compare(store.drafts.draft("d1"), "hello there");
        compare(draftCleared.count, 0);

        fake.answerOnce("sendMessageAsTyped", {
            sent: true
        });
        verify(store.drafts.submit("d1"));
        tryVerify(() => !store.drafts.sending("d1"));
        compare(store.drafts.draft("d1"), "");
        compare(draftCleared.count, 1);
        compare(draftCleared.signalArguments[0][0], "d1");

        const calls = fake.calls("sendMessageAsTyped").filter(c => c.conversationId === "d1");
        compare(calls.length, 4);
        for (const c of calls)
            compare(c.content, "hello there");
        verify(!store.drafts.submit("d1"), "nothing left to send");
    }

    // [IMPL] An answer that never comes: the fake holds sendMessageAsTyped and does not answer. After
    // the bound the send is given up, the draft is still there and can be sent again; the late answer
    // to the first send, when it comes, changes nothing.
    function test_aSendNeverAnswered() {
        const bound = store.drafts.answerTimeoutMs;
        store.drafts.answerTimeoutMs = 300;
        draftCleared.clear();
        gaveUp.clear();
        store.drafts.setDraft("n1", "anyone there?");
        fake.hold("sendMessageAsTyped");
        const before = fake.callCount("sendMessageAsTyped");
        verify(store.drafts.submit("n1"));
        verify(store.drafts.sending("n1"));
        wait(100);
        verify(store.drafts.sending("n1"), "still waiting inside the bound");
        tryVerify(() => !store.drafts.sending("n1"), 3000);
        compare(gaveUp.count, 1);
        compare(gaveUp.signalArguments[0][0], "n1");
        compare(store.drafts.draft("n1"), "anyone there?");

        // [Fable G1035 S2] After a give-up the draft is marked unconfirmed until it changes or a
        // send succeeds.
        verify(store.drafts.unconfirmed("n1"));

        // Sent again, and still held: the late answer to the first send says it went, and the second
        // fails. A `{sent: true}` counts whenever it comes, so the draft clears and unconfirmed
        // clears too; the second send's failure only ends its wait [Fable G1035 S1, S2].
        verify(store.drafts.submit("n1"));
        tryVerify(() => fake.callCount("sendMessageAsTyped") === before + 2);
        fake.answerOnce("sendMessageAsTyped", {
            sent: true
        });
        fake.fail("sendMessageAsTyped", {
            code: "send-failed"
        });
        fake.release("sendMessageAsTyped");
        tryVerify(() => !store.drafts.sending("n1"));
        wait(50);
        compare(store.drafts.draft("n1"), "");
        compare(draftCleared.count, 1);
        verify(!store.drafts.unconfirmed("n1"));
        compare(gaveUp.count, 1);

        // Editing the draft clears the unconfirmed flag after a failed send [Fable G1035 S2].
        store.drafts.setDraft("n1", "try again");
        fake.fail("sendMessageAsTyped", {
            code: "send-failed"
        });
        verify(store.drafts.submit("n1"));
        tryVerify(() => !store.drafts.sending("n1"));
        verify(store.drafts.unconfirmed("n1"));
        store.drafts.setDraft("n1", "try again edited");
        verify(!store.drafts.unconfirmed("n1"));
        store.drafts.answerTimeoutMs = bound;
    }

    function test_eventsRelayed() {
        errorSpy.clear();
        nameSavedSpy.clear();
        fake.emitEvent("error", {
            message: "delivery is down"
        });
        tryCompare(errorSpy, "count", 1);
        compare(errorSpy.signalArguments[0][0], "delivery is down");
        fake.emitEvent("myAccountNameSaved", {
            name: "Me"
        });
        tryCompare(nameSavedSpy, "count", 1);
    }
}
