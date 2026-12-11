import QtQuick
import QtQuick.Layouts

import "scene_data.js" as Data

// [Fable's design-system input decision D3] The one known spot where the design system's QML source
// differs from the compiled modules: a LogosTabBar whose tabs are crowded calls ItemSizing, which
// only the compiled modules have, and from source that call throws. At DevToolsPanel's own width the
// four tabs are not crowded, at any window size; every scene fails on that call. This scene squeezes
// the bar to show the call is there to catch, and that it is the only thing that goes wrong.
Scene {
    id: scene
    name: "view-devtools-crowded"
    width: 1280
    height: 800

    viewState: Data.account(Data.me)
    setup: () => {
        scene.view.toggleDevtools();
        ignoreWarning(/LogosTabBar\.qml:[0-9]+: ReferenceError: ItemSizing is not defined/);
        scene.named("devtoolsTabBar").Layout.preferredWidth = 120;
    }
    check: () => {
        const bar = scene.named("devtoolsTabBar");
        verify(bar.width < 200, "the bar is squeezed");
        compare(bar.currentIndex, 0);
    }
}
