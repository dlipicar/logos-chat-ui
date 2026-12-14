// The views on Logos.View under Logos.Testing [G1035; QML surface design §6 step 2]: Main.qml, with
// the design system's QML source, over a FakeBackend built from the contract.
// - W2's views half [Fable W2]: both `_to_show` methods answer a planted word; the list, the thread
//   and the header show it, a click opens a conversation, the composer sends; the word is in no call
//   but an `_as_typed` one. tst_views_control is its control.
// - The composer when sendMessageAsTyped never answers [IMPL; Fable G1035 S1, S2]: read-only while
//   it waits, editable again after the bound with the text and unconfirmed notice, and a late
//   `{sent: true}` clears both.
import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0
import "../../src/qml"
import "chat_fixture.js" as Fixture
import "contract_methods.js" as Contract

TestCase {
    id: test
    name: "Views"
    when: Backend.ready && windowShown
    width: 1000
    height: 700
    visible: true

    readonly property string plant: "quillwortplant"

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
    Main {
        id: main
        anchors.fill: parent
    }

    function test_1_aShownWordGoesBackOnlyAsTyped() {
        const shown = Fixture.driveViews(test, fake, main, test.plant);
        for (const text of shown)
            verify(text.indexOf(test.plant) >= 0, "shown: " + text);
        compare(Fixture.leaks(fake, Contract.methods, test.plant), []);
        compare(Fixture.typed(fake, Contract.methods, test.plant), ["send_message_as_typed"]);
    }

    function test_2_theComposerWhenTheSendIsNeverAnswered() {
        const store = findChild(main, "chatStore");
        const composer = findChild(main, "composer");
        const sendButton = findChild(main, "sendButton");
        const notice = findChild(main, "unconfirmedSendNotice");
        verify(store && composer && sendButton && notice);
        tryVerify(() => !composer.sending && composer.text === "");
        verify(!notice.visible);
        store.drafts.answerTimeoutMs = 300;
        composer.text = "anyone there?";
        fake.hold("sendMessageAsTyped");
        const before = fake.callCount("sendMessageAsTyped");
        mouseClick(sendButton);
        tryVerify(() => fake.callCount("sendMessageAsTyped") === before + 1);
        verify(composer.sending);
        verify(!sendButton.enabled, "no second send while it waits");
        tryVerify(() => !composer.sending, 3000);
        compare(composer.text, "anyone there?");
        verify(notice.visible, "unconfirmed notice shown after give-up");
        verify(sendButton.enabled, "it can be sent again");
        // The late answer says it went: a late `{sent: true}` clears the matching draft and notice
        // [Fable G1035 S1, S2].
        fake.answerOnce("sendMessageAsTyped", {
            sent: true
        });
        fake.release("sendMessageAsTyped");
        tryVerify(() => composer.text === "", 3000);
        verify(!notice.visible);
        verify(!composer.sending);
    }
}
