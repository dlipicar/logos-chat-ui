// [G1035; Fable W2] The control for tst_w2: the same drive over a store that sends a shown text back
// through a method that is not `_as_typed` (LeakyChatStore, test-only). The check must name it.
import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0
import "chat_fixture.js" as Fixture
import "contract_methods.js" as Contract

TestCase {
    id: test
    name: "W2Control"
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
    LeakyChatStore {
        id: store
    }

    function test_theCheckCatchesALeak() {
        Fixture.driveW2(test, fake, store, test.plant);
        compare(Fixture.leaks(fake, Contract.methods, test.plant), ["save_my_account_name"]);
    }
}
