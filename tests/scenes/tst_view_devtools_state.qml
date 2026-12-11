import QtQuick

import "scene_data.js" as Data

// A GroupV3 group with the developer tools on State: one member behind this account's epoch, and one
// not heard from since joining. The window is wide enough for the tab bar's tabs [Fable's
// design-system input decision D3].
Scene {
    id: scene
    name: "view-devtools-state"
    width: 1280
    height: 800

    readonly property var group: Data.group("c2", "Design Team", "", 3, "12:41", "You: Merged, thanks all")
    readonly property var message: Data.msg(1, Data.me, "Merged, thanks all", "12:41", "Today", {
        showDaySeparator: true
    })

    viewState: Data.account(Data.me, Data.groupOpen("c2", "c2", 3, {
        numMembers: 3,
        currentProtocol: "GroupV3",
        debugDataJson: Data.groupDebugData()
    }))
    conversations: [scene.group.row]
    conversationTexts: [scene.group.texts]
    messages: [scene.message.row]
    messageTexts: [scene.message.texts]
    members: [Data.member(Data.me), Data.member(Data.raya), Data.member(Data.saro)]
    setup: () => {
        scene.named("devtoolsTabBar").currentIndex = 2;
        scene.view.toggleDevtools();
    }
    check: () => {
        verify(scene.view.devtoolsOpen);
        compare(scene.named("devtoolsTabBar").currentIndex, 2, "on State");
        tryVerify(() => scene.backend.calls("setDebugDataShown").some(c => c.shown === true), 2000, "the backend is asked to keep the data current");
        compare(scene.named("debugConversationName").text, "Design Team");
        compare(scene.named("debugReadAt").text, "read 12:41:07");
        compare(scene.named("debugEpoch").text, "4");
        verify(!scene.named("stateEmpty").visible);
        const marks = [];
        for (const m of scene.objectsIn(scene.view))
            if (m.objectName === "debugSelfMark")
                marks.push(m);
        compare(marks.length, 3, "a row per member");
        compare(marks.filter(m => m.visible).length, 1, "one of them this account");
    }
}
