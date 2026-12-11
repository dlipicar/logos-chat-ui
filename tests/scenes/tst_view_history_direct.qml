import QtQuick

import "scene_data.js" as Data

// A direct conversation kept from a previous session, under its heading in the list: it reads back,
// and a notice stands where the composer was.
Scene {
    id: scene
    name: "view-history-direct"

    readonly property var d: Data.history([Data.msg(3, Data.saro, "Sounds good, talk soon", "18:12", "Monday"), Data.msg(2, Data.me, "I'll send the notes after lunch", "18:05", "Monday"), Data.msg(1, Data.saro, "Hi, did the new theme land?", "17:58", "Monday", {
            showDaySeparator: true
        })])

    viewState: Data.account(Data.me, Data.directOpen("c3", Data.saro, {
        currentHistoryOnly: true
    }))
    conversations: Data.rows(scene.d.conversations)
    conversationTexts: Data.texts(scene.d.conversations)
    messages: Data.rows(scene.d.messages)
    messageTexts: Data.texts(scene.d.messages)
    check: () => {
        compare(scene.named("threadTitle").text, "Saro");
        const list = scene.named("conversationList");
        tryVerify(() => scene.rowsOf(list).length === 5);
        const rows = scene.rowsOf(list);
        compare(rows.map(r => r.title), ["Pax", "Theme review", "Saro", "Release crew", "Raya"]);
        const headings = scene.objectsIn(list).filter(o => o.objectName === "previousSessionsHeading" && o.visible);
        compare(headings.length, 1, "one heading for the kept conversations");
        const top = headings[0].mapToItem(list.contentItem, 0, 0).y;
        verify(top > rows[1].y && top < rows[2].y, "between this session's and the kept ones");

        tryVerify(() => scene.rowsOf(scene.named("threadList")).length === 3, 2000, "it reads back");
        verify(!scene.named("composer").visible, "no composer");
        verify(scene.named("historyNotice").visible, "a notice in its place");
    }
}
