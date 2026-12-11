import QtQuick
import QtTest
import Logos.Testing 1.0
import Logos.View 1.0

import "../../src/qml"
import "../view/chat_fixture.js" as Fixture

// One scene of the chat view under Logos.Testing [G1035; QML surface design §6 step 2]: Main.qml over
// a FakeBackend built from chat_ui_backend's contract, given the scene's view state, rows and texts,
// brought to the moment the scene names (`setup`), settled, and checked (`check`). The scenes were
// screenshots compared against baselines; each now says in assertions what it shows, and saves
// nothing.
//
// The views run on the design system's QML source, where ItemSizing does not exist
// [Fable's design-system input decision D3]: a call to it, which LogosTabBar makes when its tabs
// are crowded, fails the scene.
TestCase {
    id: scene

    when: Backend.ready && windowShown
    visible: true
    width: 1024
    height: 768

    // Over Fixture.viewState's.
    property var viewState: ({})
    // Each list's rows, and the texts the two `_to_show` methods answer with.
    property var conversations: []
    property var messages: []
    property var members: []
    property var conversationTexts: []
    property var messageTexts: []
    // setup(): brings the view to the scene's moment. check(): says what it shows.
    property var setup: null
    property var check: null
    // Upper bound on waiting out finite animations and single-shot timers.
    property int settleTimeout: 5000

    readonly property Item view: main
    readonly property var backend: fake
    // Main's ChatStore, found when the scene starts.
    property var store: null

    FakeHost {
        id: host
    }
    FakeBackend {
        id: fake
        contract: "../view/chat_ui_backend.lcnbd"
        host: host
        state: Fixture.viewState({})
        Component.onCompleted: Fixture.scriptActions(fake)
    }
    Main {
        id: main
        anchors.fill: parent
    }

    // Every object in the window, visual or not: the QML lists miss value sources, Behaviors and
    // objects held in plain properties, which TestCase.findChild finds. An empty name matches an
    // object whose objectName is empty, so each hit is tagged to move the search on; the names are
    // put back after.
    function objectsIn(root) {
        const tag = "\u0001scene";
        const items = [];
        const walk = item => {
            items.push(item);
            for (let i = 0; i < item.children.length; ++i)
                walk(item.children[i]);
        };
        walk(root);
        const tagged = items.filter(i => i.objectName === "");
        for (const i of tagged)
            i.objectName = tag;
        const others = [];
        for (const i of items) {
            for (let o = findChild(i, ""); o; o = findChild(i, "")) {
                others.push(o);
                o.objectName = tag;
            }
        }
        for (const o of tagged.concat(others))
            o.objectName = "";
        return items.concat(others);
    }

    // What still changes the view on its own: running finite animations and single-shot timers.
    function busy(objects) {
        // Animation.Infinite reads back as -1 from `loops`.
        return objects.filter(o => o.running && (o instanceof Animation ? o.loops >= 0 : o instanceof Timer && !o.repeat));
    }

    function settle() {
        const root = scene.Window.contentItem;
        let objects = [];
        // A timer firing can create objects (a list's delegates, a popup's content), so the walk
        // repeats until it finds nothing new.
        for (let round = 0; round < 5; ++round) {
            const before = objects.length;
            objects = objectsIn(root);
            for (let waited = 0; busy(objects).length > 0; waited += 50) {
                if (waited >= scene.settleTimeout)
                    fail("still running after " + scene.settleTimeout + " ms: " + busy(objects).join(", "));
                wait(50);
            }
            if (objects.length === before)
                break;
        }
    }

    // The items a list view holds now, in row order.
    function rowsOf(list) {
        const out = [];
        for (let i = 0; i < list.count; ++i) {
            const d = list.itemAtIndex(i);
            if (d)
                out.push(d);
        }
        return out;
    }

    // Whether the window's focus is inside `item`.
    function focusIn(item) {
        for (let f = scene.Window.activeFocusItem; f; f = f.parent) {
            if (f === item)
                return true;
        }
        return false;
    }

    // An item by name, which must be there.
    function named(name) {
        const item = findChild(main, name);
        verify(item, name + " is there");
        return item;
    }

    function test_scene() {
        failOnWarning(/ItemSizing/);
        verify(scene.check, "a scene says what it shows");
        mouseMove(scene, -1, -1);
        fake.answer("getConversationTextsToShow", {
            conversations: scene.conversationTexts
        });
        fake.answer("getMessageTextsToShow", {
            texts: scene.messageTexts
        });
        fake.setState(Fixture.viewState(scene.viewState));
        fake.setRows("conversations", scene.conversations);
        fake.setRows("messages", scene.messages);
        fake.setRows("members", scene.members);
        scene.store = findChild(main, "chatStore");
        const store = scene.store;
        verify(store, "Main's store");
        tryCompare(store, "chatStatus", Fixture.viewState(scene.viewState).chatStatus);
        tryVerify(() => (Backend.conversations?.count ?? 0) === scene.conversations.length, 2000, "the conversations arrived");
        tryVerify(() => scene.conversationTexts.every(t => store.conversationTextsKnown(t.conversationId)), 2000, "their texts arrived");
        if (store.loadedConversationId !== "")
            tryVerify(() => scene.messageTexts.every(t => store.messageTextKnown(t.seq)), 2000, "the thread's texts arrived");
        if (scene.setup)
            scene.setup();
        waitForRendering(scene);
        settle();
        scene.check();
    }
}
