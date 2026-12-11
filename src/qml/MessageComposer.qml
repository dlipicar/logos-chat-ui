import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// The thread composer: one field on a pill with the send action at its end.
// Enter sends; Shift+Enter inserts a newline. The field grows with its content
// up to maxLines, then scrolls internally. Emits submitted() with the trimmed
// text and leaves the field as it is: the caller clears it once the send was
// answered, and keeps it when the send failed [G1035].
Rectangle {
    id: root

    property string placeholder: ""
    // Placeholder shown while submitEnabled is false (e.g. "offline").
    property string disabledPlaceholder: ""
    // External gate (connectivity, a selected conversation, ...). The button is
    // additionally disabled while the trimmed text is empty.
    property bool submitEnabled: true
    // A send is under way: the text stays as it is until it is answered.
    property bool sending: false
    property alias text: field.text

    signal submitted(string text)

    // Put the caret in the field, for a caller that has just given the user a
    // conversation to type into.
    function takeFocus() {
        field.forceActiveFocus();
    }

    // The field grows from one line up to this many, then scrolls.
    readonly property int maxLines: 4

    implicitWidth: 200
    implicitHeight: layout.implicitHeight + 2 * Theme.spacing.small
    radius: height / 2
    color: Theme.palette.surfaceRecessed
    border.width: 1
    border.color: hover.hovered || field.activeFocus ? Theme.palette.borderStrong : Theme.palette.borderDark

    HoverHandler {
        id: hover
    }

    QtObject {
        id: d

        // Emit the trimmed text. No-op when gated off, sending or empty, so
        // neither Enter nor the button can submit blank input or send twice.
        function submit() {
            const value = field.text.trim();
            if (value === "" || !root.submitEnabled || root.sending)
                return;
            root.submitted(value);
        }
    }

    FontMetrics {
        id: fontMetrics
        font: field.font
    }

    RowLayout {
        id: layout
        anchors.fill: parent
        anchors.leftMargin: Theme.spacing.large
        anchors.rightMargin: Theme.spacing.small
        anchors.topMargin: Theme.spacing.small
        anchors.bottomMargin: Theme.spacing.small
        spacing: Theme.spacing.small

        LogosScrollView {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            readonly property real chromeHeight: field.topPadding + field.bottomPadding
            readonly property real oneLine: fontMetrics.height + chromeHeight
            readonly property real maxHeight: root.maxLines * fontMetrics.height + chromeHeight
            Layout.preferredHeight: Math.max(oneLine, Math.min(field.implicitHeight, maxHeight))

            LogosTextArea {
                id: field
                enabled: root.submitEnabled
                readOnly: root.sending
                placeholderText: root.submitEnabled ? root.placeholder : root.disabledPlaceholder
                // The pill is the field's surface; the control's own would draw
                // a second one inside it.
                background: null

                // Enter sends; Shift+Enter falls through to insert a newline.
                Keys.onReturnPressed: function (event) {
                    if (event.modifiers & Qt.ShiftModifier) {
                        event.accepted = false;
                    } else {
                        d.submit();
                        event.accepted = true;
                    }
                }
                Keys.onEnterPressed: function (event) {
                    if (event.modifiers & Qt.ShiftModifier) {
                        event.accepted = false;
                    } else {
                        d.submit();
                        event.accepted = true;
                    }
                }
            }
        }

        LogosIconButton {
            id: sendButton
            objectName: "sendButton"
            size: 40
            iconSize: 18
            iconSource: Qt.resolvedUrl("send.png")
            iconColor: Theme.palette.backgroundBlack
            enabled: root.submitEnabled && !root.sending && field.text.trim() !== ""
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Send")
            onClicked: d.submit()
            Layout.alignment: Qt.AlignBottom

            // The one accent action in the thread, so it takes the accent fill
            // rather than the control's neutral pill.
            Binding {
                target: sendButton.backgroundItem
                property: "color"
                value: sendButton.isActive ? Theme.palette.primaryHover : Theme.palette.primary
            }
            Binding {
                target: sendButton.backgroundItem
                property: "border.color"
                value: "transparent"
            }
        }
    }
}
