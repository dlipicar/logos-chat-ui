import QtQuick

import "scene_data.js" as Data

// Online, before any conversation.
Scene {
    id: scene
    name: "view-online-empty"
    viewState: Data.account(Data.newcomer)
    check: () => {
        compare(scene.named("statusLabel").text, "Online");
        verify(scene.named("newMenuButton").enabled);
        compare(scene.named("conversationList").count, 0);
        verify(scene.named("addNameLink").visible, "an unnamed account is offered a name");
        const empty = scene.named("threadEmptyState");
        verify(empty.visible);
        compare(empty.text, "No conversations yet. Use New chat in the sidebar to start one.");
        verify(!scene.named("composer").submitEnabled);
    }
}
