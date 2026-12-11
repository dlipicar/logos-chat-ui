import QtQuick

import "scene_data.js" as Data

// Delivery still coming up: no address yet, nothing to start.
Scene {
    id: scene
    name: "view-initialising"
    viewState: ({
            chatStatus: Data.statusInitialising,
            myAddress: "",
            myLabel: "",
            myInitials: ""
        })
    check: () => {
        compare(scene.named("statusLabel").text, "Initialising...");
        verify(!scene.named("newMenuButton").enabled, "nothing to start");
        verify(!scene.named("myAddressText").visible, "no address yet");
        const composer = scene.named("composer");
        verify(!composer.submitEnabled);
        compare(composer.disabledPlaceholder, "Chat not connected");
        const empty = scene.named("threadEmptyState");
        verify(empty.visible);
        compare(empty.text, "No conversations yet. Use New chat in the sidebar to start one.");
    }
}
