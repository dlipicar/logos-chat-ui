import QtQuick

import "scene_data.js" as Data

// The first start: an unnamed account typing its name in the account card. Nothing is saved before
// Save.
Scene {
    id: scene
    name: "view-naming"
    viewState: Data.account(Data.newcomer)
    setup: () => {
        const link = scene.named("addNameLink");
        verify(link.visible);
        mouseClick(link);
        scene.named("nameField").text = "Saro";
        mouseMove(scene, -1, -1);
    }
    check: () => {
        const field = scene.named("nameField");
        verify(field.visible, "the name field is open");
        compare(field.text, "Saro");
        verify(!scene.named("addNameLink").visible);
        verify(scene.named("saveNameButton").enabled, "a new name can be saved");
        verify(scene.named("cancelNameButton").enabled);
        compare(scene.named("nameHint").text, "Anyone with your address can see this name.");
        compare(scene.backend.callCount("saveMyAccountName"), 0, "nothing saved yet");
    }
}
