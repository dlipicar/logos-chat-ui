import QtQuick
import QtQuick.Layouts

import Logos.Theme
import Logos.Controls

// A conversation row: an avatar, the name, a preview, a relative last-activity
// label and an unread-count badge. Delegate roles bind by name; the texts (title
// and preview) come from the store, which reads them with
// getConversationTextsToShow [G1035]. Set currentConversationId and connect
// activated(). Focus ring when keyboard-focused, highlight when current.
LogosItemDelegate {
    id: root

    required property string conversationId
    required property bool isGroup
    // Avatar identity, computed by the model: the peer's for a direct
    // conversation, else from the conversation id.
    required property string avatarInitials
    required property int avatarRamp
    required property int unreadTotal
    readonly property int unreadCount: root.unreadTotal
    // Relative last-activity label, formatted by the model.
    required property string lastActivityDisplay
    // From a previous session, kept for its history only.
    required property bool historyOnly
    // A direct conversation's peer: its published display name (empty when none
    // is known) and its short address; both empty for a group.
    required property string peerName
    required property string peerLabel
    // The row's title [G1035]: its fetched display name, else peerName, else
    // peerLabel; set by the list from the store.
    property string title: root.peerName !== "" ? root.peerName : root.peerLabel
    // Truncated last-message text shown under the name, fetched like the title,
    // and whether the fetch answered, so "no messages" is not shown before it
    // did.
    property string preview: ""
    property bool previewKnown: false
    // The open conversation, so this row highlights when it is the current one.
    property string currentConversationId: ""

    // Carries the row's own data, so a view can render the selection before the
    // backend has switched to it. No shown text rides along: the view asks the
    // store for the title by id [G1035; Fable W2].
    signal activated(var conversation)

    // What this row is, as one value: everything a view needs to draw it as the
    // open conversation.
    readonly property var conversation: ({
            conversationId: root.conversationId,
            isGroup: root.isGroup,
            avatarInitials: root.avatarInitials,
            avatarRamp: root.avatarRamp,
            historyOnly: root.historyOnly,
            peerName: root.peerName,
            peerLabel: root.peerLabel
        })

    readonly property bool unread: root.unreadCount > 0

    // True while this is the ListView's current item and the list has focus.
    readonly property bool keyboardFocused: ListView.isCurrentItem && ListView.view && ListView.view.activeFocus

    width: 200
    implicitHeight: 68
    radius: Theme.spacing.radiusMedium
    leftPadding: Theme.spacing.small
    rightPadding: Theme.spacing.small
    highlighted: conversationId === currentConversationId
    // A raised surface rather than a tint: the row sits on a card, and a
    // translucent highlight would read as the card showing through.
    highlightColor: Theme.palette.surfaceRaised

    Accessible.role: Accessible.ListItem
    Accessible.name: {
        const base = isGroup ? qsTr("Group %1").arg(title) : title;
        if (historyOnly)
            return qsTr("%1, from a previous session").arg(base);
        return unreadCount > 0 ? qsTr("%1, %2 unread").arg(base).arg(unreadCount) : base;
    }
    Accessible.selected: highlighted

    onClicked: root.activated(root.conversation)

    contentItem: RowLayout {
        spacing: Theme.spacing.small

        Avatar {
            initials: root.avatarInitials
            ramp: root.avatarRamp
            isGroup: root.isGroup
            // Faded with the name, so a previous session's rows read as history.
            opacity: root.historyOnly ? 0.5 : 1
            Layout.alignment: Qt.AlignVCenter
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing.tiny

            LogosText {
                text: root.title
                textFormat: Text.PlainText
                color: root.historyOnly ? Theme.palette.textSecondary : Theme.palette.text
                font.pixelSize: Theme.typography.primaryText
                // An unread row leans on weight rather than on colour, so the
                // list still reads as one column of names.
                font.weight: root.unread ? Theme.typography.weightBold : Theme.typography.weightMedium
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            LogosText {
                objectName: "previewLabel"
                //: Placeholder in a conversation row that has no messages yet
                text: root.preview !== "" ? root.preview : root.previewKnown ? qsTr("No messages yet") : ""
                textFormat: Text.PlainText
                color: root.unread ? Theme.palette.textSecondary : Theme.palette.textTertiary
                font.pixelSize: Theme.typography.secondaryText
                font.italic: root.previewKnown && root.preview === ""
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
        }

        // The row's standing facts, stacked so neither pushes the name around.
        ColumnLayout {
            Layout.alignment: Qt.AlignVCenter
            Layout.minimumWidth: 40
            spacing: Theme.spacing.tiny

            LogosText {
                text: root.lastActivityDisplay
                color: root.unread ? Theme.palette.primary : Theme.palette.textTertiary
                font.family: Theme.typography.mono
                font.pixelSize: Theme.typography.secondaryText
                Layout.alignment: Qt.AlignRight
            }

            // Unread badge: a pill that widens for multi-digit counts, holding
            // its slot when there are none so the timestamps stay in line.
            Rectangle {
                implicitWidth: root.unread ? Math.max(20, badgeText.implicitWidth + 2 * Theme.spacing.small) : 0
                implicitHeight: 20
                radius: height / 2
                color: root.unread ? Theme.palette.primary : "transparent"
                Layout.alignment: Qt.AlignRight

                LogosText {
                    id: badgeText
                    anchors.centerIn: parent
                    visible: root.unread
                    text: root.unreadCount
                    // Dark ink for legible contrast on the light primary fill;
                    // the white text token drops below the readable ratio there.
                    color: Theme.palette.backgroundBlack
                    font.pixelSize: Theme.typography.secondaryText
                    font.weight: Theme.typography.weightBold
                }
            }
        }
    }

    // The open conversation's marker, on the row's leading edge so a glance down
    // the list finds it without reading any text.
    Rectangle {
        visible: root.highlighted
        x: 0
        y: Theme.spacing.large
        width: 3
        height: root.height - 2 * Theme.spacing.large
        radius: width / 2
        color: Theme.palette.primary
    }

    // Keyboard focus ring, drawn over the row without disturbing its background.
    Rectangle {
        anchors.fill: parent
        color: "transparent"
        visible: root.keyboardFocused
        border.width: 1
        border.color: Theme.palette.focus
    }
}
