import QtQuick

import "scene_data.js" as Data

// Delivery's node runs with no peers for the moment: the card says Offline, and New chat stays
// enabled.
Scene {
    id: scene
    name: "view-offline"
    viewState: Data.account(Data.newcomer, {
        chatStatus: Data.statusOffline
    })
    check: () => {
        compare(scene.named("statusLabel").text, "Offline");
        verify(scene.named("newMenuButton").enabled, "New chat stays enabled");
        compare(scene.named("myAddressText").text, Data.newcomer.address);
        compare(scene.named("composer").disabledPlaceholder, "Select a conversation to start chatting");
    }
}
