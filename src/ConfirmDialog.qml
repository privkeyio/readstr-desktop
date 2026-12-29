import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asks before something goes: `title`, then `message`, with Cancel and
// `confirmText`, which Return or Enter presses too unless Tab has taken the
// keyboard to Cancel, and which emits `confirmed` before the dialog closes.
Dialog {
    id: dialog

    property string message: ""
    property string confirmText: ""
    property string confirmObjectName: ""
    // For what cannot be undone: Cancel has the keyboard from the start, and
    // Return or Enter cancels unless Tab has taken it to `confirmText`, which
    // stays off until the question has been up long enough to be `seen`, so
    // no click or key meant for what was there before confirms it.
    property bool cancelByDefault: false
    property bool seen: false

    signal confirmed()

    function confirm() {
        confirmed()
        close()
    }

    function focusCancel() {
        if (cancelByDefault && visible)
            cancelButton.forceActiveFocus(Qt.TabFocusReason)
    }

    onOpened: focusCancel()
    onOpenedChanged: seen = false
    onCancelByDefaultChanged: {
        seen = false
        // Asking next about what can be undone, Return confirms again.
        if (!cancelByDefault)
            cancelButton.focus = false
        focusCancel()
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent.width - 64, 460)
    modal: true
    // Holds the keyboard, so Tab goes from it to the buttons.
    focus: true
    Material.roundedScale: theme.radius

    // Drawn plainly rather than through Material's elevation layer, which
    // the software scene graph leaves out.
    background: Rectangle {
        radius: theme.radius
        color: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.06))
        border.color: Qt.alpha(theme.foreground, 0.15)
        border.width: 1
    }

    // The title sits in an Item whose implicitHeight reads the label's at
    // once. A bare Label works out its implicit size only when first resized,
    // and when that happens while the dialog is setting its implicitHeight
    // (a window resize rewrapping the content) the binding loops.
    header: Item {
        implicitWidth: heading.implicitWidth
        implicitHeight: heading.implicitHeight

        Label {
            id: heading
            width: parent.width
            text: dialog.title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            padding: 24
            bottomPadding: 0
            font.pixelSize: 20
        }
    }

    contentItem: Label {
        text: dialog.message
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        maximumLineCount: 6
        elide: Text.ElideRight
    }

    // Once for a held key, and not while the dialog comes or goes, so a
    // Return that closed it from Cancel does not confirm as it fades.
    Shortcut { sequences: ["Return", "Enter"]; enabled: dialog.opened; autoRepeat: false; context: Qt.ApplicationShortcut; onActivated: dialog.cancelByDefault ? dialog.close() : dialog.confirm() }

    Timer { interval: 500; running: dialog.opened && dialog.cancelByDefault; onTriggered: dialog.seen = true }

    footer: DialogButtonBox {
        background: null
        DialogButton {
            id: cancelButton
            text: qsTr("Cancel")
            onClicked: dialog.close()
        }
        DialogButton {
            objectName: dialog.confirmObjectName
            text: dialog.confirmText
            enabled: !dialog.cancelByDefault || dialog.seen
            onClicked: dialog.confirm()
        }
    }
}
