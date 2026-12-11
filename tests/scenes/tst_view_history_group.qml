import QtQuick

import "scene_data.js" as Data

// A group kept from a previous session, with its details: no roster card, and the details name the
// session in place of the member count.
Scene {
    id: scene
    name: "view-history-group"
    width: 1280
    height: 800

    readonly property var d: Data.history([Data.msg(3, Data.raya, "Notes are up for review, comments welcome before Friday", "16:30", "12 September"), Data.msg(2, Data.me, "Tagged 0.3.0-rc1", "16:02", "12 September"), Data.msg(1, Data.pax, "CI is green on the release branch", "15:47", "12 September", {
            showDaySeparator: true
        })])

    viewState: Data.account(Data.me, Data.groupOpen("c4", "c4", 1, {
        currentHistoryOnly: true
    }))
    conversations: Data.rows(scene.d.conversations)
    conversationTexts: Data.texts(scene.d.conversations)
    messages: Data.rows(scene.d.messages)
    messageTexts: Data.texts(scene.d.messages)
    setup: () => {
        scene.view.detailsShown = true;
    }
    check: () => {
        compare(scene.named("threadTitle").text, "Release crew");
        compare(scene.named("threadDescription").text, "Release planning for 0.3");
        verify(scene.named("closeDetailsButton").visible, "the details are shown");
        const session = scene.named("sessionRow");
        verify(session.visible);
        compare(findChild(session, "detailValue").text, "Previous, read only");
        verify(!scene.named("membersRow").visible, "no member count");
        verify(!scene.named("memberList").visible, "no roster card");
        compare(scene.named("descriptionText").text, "Release planning for 0.3");
        verify(!scene.named("composer").visible);
        verify(scene.named("historyNotice").visible);
        tryVerify(() => scene.rowsOf(scene.named("threadList")).length === 3);
    }
}
