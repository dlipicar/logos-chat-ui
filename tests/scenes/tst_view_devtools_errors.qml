import QtQuick

import "scene_data.js" as Data

// The developer tools opened from the account card's icon while failures are unseen, which lands
// them on Errors and marks the failures seen.
Scene {
    id: scene
    name: "view-devtools-errors"
    viewState: Data.account(Data.me, {
        logDir: "/home/saro/.local/share/logos/chat_module",
        errors: [
            {
                when: "14:32:07",
                message: "Could not send to Design Team: delivery is not connected",
                count: 3
            },
            {
                when: "14:29:02",
                message: "Could not add a member: address is not an account key",
                count: 1
            }
        ]
    })
    setup: () => {
        scene.view.lastError = "Could not send to Design Team: delivery is not connected";
        scene.view.unseenErrorCount = 4;
        verify(scene.named("unseenErrorBadge").visible, "the icon carries the unseen failures");
        mouseClick(scene.named("devtoolsButton"));
    }
    check: () => {
        verify(scene.view.devtoolsOpen);
        compare(scene.named("devtoolsTabBar").currentIndex, 0, "on Errors");
        compare(scene.view.unseenErrorCount, 0, "the failures are seen");
        verify(!scene.named("unseenErrorBadge").visible);
        const list = scene.named("errorList");
        compare(list.count, 2);
        tryVerify(() => scene.rowsOf(list).length === 2);
        const shown = [];
        for (const row of scene.rowsOf(list))
            shown.push(findChild(row, "errorMessage").text);
        // A failure reported more than once carries its count.
        compare(shown, ["Could not send to Design Team: delivery is not connected \u00d73", "Could not add a member: address is not an account key"]);
    }
}
