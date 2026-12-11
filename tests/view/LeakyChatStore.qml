import QtQuick

import "../../src/qml"

// Test-only, for tst_w2_control: a store that sends the shown title back through
// saveMyAccountName, a method that is not `_as_typed`. W2's check must catch it [G1035; Fable W2].
ChatStore {
    onCurrentTitleChanged: {
        if (currentTitle !== "")
            saveMyAccountName(currentTitle);
    }
}
