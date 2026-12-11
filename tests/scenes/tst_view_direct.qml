import QtQuick

import "scene_data.js" as Data

// A direct conversation open on a short exchange, its details hidden. Opening it hands the composer
// the caret.
Scene {
    id: scene
    name: "view-direct"

    readonly property var d: Data.twoDirect()

    viewState: Data.account(Data.me, Data.directOpen("c1", Data.saro))
    conversations: Data.rows(scene.d.conversations)
    conversationTexts: Data.texts(scene.d.conversations)
    messages: Data.rows(scene.d.messages)
    messageTexts: Data.texts(scene.d.messages)
    members: scene.d.members
    check: () => {
        compare(scene.named("threadTitle").text, "Saro");
        compare(scene.named("threadTitleLabel").text, "a1b2c3d4");
        const list = scene.named("conversationList");
        tryVerify(() => scene.rowsOf(list).length === 2);
        compare(scene.rowsOf(list).map(r => r.title), ["Saro", "Raya"]);
        compare(scene.rowsOf(list).map(r => r.preview), ["Sounds good, talk soon", "Did the build go through?"]);
        verify(scene.rowsOf(list)[0].highlighted, "the open one is highlighted");
        const thread = scene.named("threadList");
        verify(thread.visible);
        tryVerify(() => scene.rowsOf(thread).length === 3);
        compare(scene.rowsOf(thread).map(r => r.content), ["Sounds good, talk soon", "I'll send the notes after lunch", "Hi, did the new theme land?"]);
        compare(scene.rowsOf(thread).map(r => r.isMe), [false, true, false]);
        verify(!findChild(scene.view, "closeDetailsButton").visible, "the details are hidden");
        verify(!scene.named("memberList").visible, "a direct conversation has no roster");
        const composer = scene.named("composer");
        verify(composer.submitEnabled);
        verify(scene.focusIn(composer), "the composer has the caret");
    }
}
