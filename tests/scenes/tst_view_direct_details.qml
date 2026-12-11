import QtQuick

import "scene_data.js" as Data

// A direct conversation open on a short exchange, with its details beside it and no roster below
// them.
Scene {
    id: scene
    name: "view-direct-details"

    readonly property var d: Data.twoDirect()

    viewState: Data.account(Data.me, Data.directOpen("c1", Data.saro, {
        currentProtocol: "DirectV1"
    }))
    conversations: Data.rows(scene.d.conversations)
    conversationTexts: Data.texts(scene.d.conversations)
    messages: Data.rows(scene.d.messages)
    messageTexts: Data.texts(scene.d.messages)
    members: scene.d.members
    setup: () => {
        mouseClick(scene.named("detailsButton"));
    }
    check: () => {
        verify(scene.view.detailsShown);
        verify(scene.named("closeDetailsButton").visible, "the details are shown");
        compare(findChild(scene.named("typeRow"), "detailValue").text, "DirectV1");
        const address = scene.named("peerAddressRow");
        verify(address.visible);
        compare(findChild(address, "detailValue").text, Data.saro.address);
        compare(findChild(scene.named("conversationIdRow"), "detailValue").text, "c1");
        verify(!scene.named("membersRow").visible, "no member count for a direct conversation");
        verify(!scene.named("sessionRow").visible);
        verify(!scene.named("memberList").visible, "and no roster");
        tryVerify(() => scene.rowsOf(scene.named("threadList")).length === 3);
    }
}
