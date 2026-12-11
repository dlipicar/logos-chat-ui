// The control for tst_views' W2 half [G1035; Fable W2]: the same drive over LeakyMain, a test-only
// view that sends the shown title back through saveMyAccountName. The check must name it.
import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0
import "chat_fixture.js" as Fixture
import "contract_methods.js" as Contract

TestCase {
    id: test
    name: "ViewsControl"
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
    LeakyMain {
        id: main
        anchors.fill: parent
    }

    function test_theCheckCatchesALeakingView() {
        Fixture.driveViews(test, fake, main, test.plant);
        compare(Fixture.leaks(fake, Contract.methods, test.plant), ["save_my_account_name"]);
    }
}
