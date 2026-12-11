import QtQuick

import "scene_data.js" as Data

// A group just opened, with its details, one member still waiting to join, a thread spanning two
// days, and failures held on the developer tools icon. Opening it is what hands the composer the
// caret. The window is wide enough for all three columns.
Scene {
    id: scene
    name: "view-group-pending"
    width: 1280
    height: 800

    readonly property var d: Data.designTeam()

    viewState: Data.account(Data.me, Data.groupOpen("c2", "c2", 3, {
        numMembers: 3,
        numPendingMembers: 1,
        currentProtocol: "GroupV3"
    }))
    conversations: Data.rows(scene.d.conversations)
    conversationTexts: Data.texts(scene.d.conversations)
    messages: Data.rows(scene.d.messages)
    messageTexts: Data.texts(scene.d.messages)
    members: scene.d.members
    setup: () => {
        scene.view.detailsShown = true;
        scene.view.lastError = "Could not send to Design Team: delivery is not connected";
        scene.view.unseenErrorCount = 3;
    }
    check: () => {
        compare(scene.named("threadTitle").text, "Design Team");
        compare(scene.named("threadDescription").text, "Design reviews and theme work, with a description long enough to be clamped to one line in the header");
        verify(scene.named("threadDescription").truncated, "clamped to one line");

        const list = scene.named("conversationList");
        tryVerify(() => scene.rowsOf(list).length === 4);
        const rows = scene.rowsOf(list);
        compare(rows.map(r => r.title), ["Saro", "Design Team", "A group whose name is far too long for one sidebar row", "Pax"]);
        compare(rows.map(r => r.unreadCount), [3, 0, 128, 0]);
        compare(findChild(rows[3], "previewLabel").text, "No messages yet", "an untouched conversation says so");

        const thread = scene.named("threadList");
        tryVerify(() => scene.rowsOf(thread).length === 6);
        compare(scene.rowsOf(thread).map(r => r.content)[0], "Merged, thanks all");
        compare(scene.rowsOf(thread).filter(r => r.showDaySeparator).map(r => r.dayLabel), ["Today", "Yesterday"]);
        verify(scene.store.currentTracksDelivery, "a GroupV3 thread reports deliveries");

        compare(findChild(scene.named("membersRow"), "detailValue").text, "3 joined, 1 invited");
        compare(findChild(scene.named("typeRow"), "detailValue").text, "GroupV3");
        const members = scene.named("memberList");
        verify(members.visible, "the roster is shown");
        tryVerify(() => scene.rowsOf(members).length === 4);
        compare(scene.rowsOf(members).filter(r => r.pending).map(r => r.accountName), ["Pax"]);

        verify(scene.named("unseenErrorBadge").visible, "the failures wait on the icon");
        verify(scene.focusIn(scene.named("composer")), "the composer has the caret");
    }
}
