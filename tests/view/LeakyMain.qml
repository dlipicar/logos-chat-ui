import QtQuick

import Logos.View 1.0

import "../../src/qml"

// Test-only, for tst_views_control: Main, with a view element that sends the header's shown title
// back through saveMyAccountName, a method that is not `_as_typed`. W2's check must catch it
// [G1035; Fable W2].
Main {
    id: leaky
    onSelectedTitleChanged: {
        if (leaky.selectedTitle !== "")
            Backend.saveMyAccountName({
                name: leaky.selectedTitle
            });
    }
}
