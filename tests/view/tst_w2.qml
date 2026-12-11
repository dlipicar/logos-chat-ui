// [G1035; Fable W2] The app's own control under Logos.Testing (QML surface design §3.9): both
// `_to_show` methods answer texts holding a planted word; the store is driven as the views drive it
// (the list, a thread and its header, a conversation opened, every action); the word reaches what the
// views show, and appears in no backend call but an `_as_typed` one.
import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0
import "../../src/qml"
import "chat_fixture.js" as Fixture
import "contract_methods.js" as Contract

TestCase {
    id: test
    name: "W2"
    when: Backend.ready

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
    ChatStore {
        id: store
    }

    function test_aShownWordGoesBackOnlyAsTyped() {
        verify(Contract.methods.indexOf("get_message_texts_to_show") >= 0 && Contract.methods.indexOf("get_conversation_texts_to_show") >= 0, "the contract's method list");
        const shown = Fixture.driveW2(test, fake, store, test.plant);
        // The word reached the list, the thread and the header.
        for (const text of shown.filter(t => t !== "Alice"))
            verify(text.indexOf(test.plant) >= 0, "shown: " + text);
        compare(Fixture.leaks(fake, Contract.methods, test.plant), []);
        compare(Fixture.typed(fake, Contract.methods, test.plant).sort(), ["create_group_conversation_as_typed", "send_message_as_typed", "set_conversation_nickname_as_typed"]);
    }
}
