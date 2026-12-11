import QtQuick

import "scene_data.js" as Data

// A direct conversation just picked and not loaded yet: the thread holds its skeleton while the
// composer already has the caret.
Scene {
    id: scene
    name: "view-loading"

    readonly property var c1: Data.direct("c1", Data.saro, 1, "12:44", "Did you get a chance to look?")

    viewState: Data.account(Data.me, Data.directOpen("c1", Data.saro, {
        loadedConversationId: ""
    }))
    conversations: [scene.c1.row]
    conversationTexts: [scene.c1.texts]
    check: () => {
        compare(scene.named("threadTitle").text, "Saro");
        verify(scene.named("threadSkeleton").visible, "the skeleton, past the grace interval");
        verify(!scene.named("threadList").visible);
        verify(!scene.named("threadEmptyState").visible, "not claimed empty");
        verify(scene.focusIn(scene.named("composer")), "the composer has the caret");
    }
}
