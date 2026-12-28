import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import "ToggleKeys.js" as ToggleKeys

// The settings kept in settings.json. Each change is saved at once.
Dialog {
    id: dialog
    objectName: "settingsDialog"

    readonly property var markChoices: [
        { value: "on-open", text: qsTr("On open"), help: qsTr("As soon as I open the article") },
        { value: "after-10s", text: qsTr("After 10 seconds"), help: qsTr("Gives me a moment before marking it read") },
        { value: "never", text: qsTr("Never automatically"), help: qsTr("Only when I mark it read myself") }
    ]
    readonly property color errorColor: Material.color(Material.Red, Material.theme === Material.Light ? Material.Shade700 : Material.Shade300)

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent.width - 64, 520)
    // The settings scroll in a window too short for them.
    height: Math.min(implicitHeight, parent.height - 32)
    modal: true
    title: qsTr("Settings")
    Material.roundedScale: theme.radius
    onOpened: remoteImages.forceActiveFocus()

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

    contentItem: Flickable {
        id: scroller
        implicitWidth: column.implicitWidth
        implicitHeight: column.implicitHeight
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: column
            width: scroller.width
            spacing: 8

            // Takes the keyboard when the dialog opens, so Space or Enter turns
            // it on or off; the window's single keys are off while it is open.
            Switch {
                id: remoteImages
                objectName: "loadRemoteImages"
                Layout.fillWidth: true
                text: qsTr("Load remote images")
                checked: backend.settings.loadRemoteImages
                onToggled: backend.settings.loadRemoteImages = checked
                onActiveFocusChanged: if (activeFocus) scroller.contentY = 0
                // Once for a held key, and only with no Ctrl, Shift or Alt: the
                // Return that picked Settings… in the menu may still be held.
                Keys.onPressed: event => ToggleKeys.press(remoteImages, event)
                Keys.onReleased: event => ToggleKeys.release(remoteImages, event)
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Shows the images of the article you open, and the feeds' icons in the sidebar. Fetching an article's images tells their sites that you read it, and fetching the icons tells the feeds' sites that you follow them. When this is off, images are links and no icons are fetched, except for feeds set to always load remote images, and an article's images can be loaded for it alone.")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                opacity: 0.7
            }

            Label {
                Layout.fillWidth: true
                Layout.topMargin: 8
                text: qsTr("Mark as read")
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.pixelSize: 11
                opacity: 0.7
            }

            ComboBox {
                id: markBox
                objectName: "markAsRead"
                // Set rather than bound: a new model, as another language
                // makes one, puts it back to the first.
                function follow() {
                    currentIndex = Math.max(0, dialog.markChoices.findIndex(choice => choice.value === backend.settings.markAsRead))
                }
                Layout.fillWidth: true
                model: dialog.markChoices
                textRole: "text"
                valueRole: "value"
                Accessible.name: qsTr("Mark as read")
                Material.roundedScale: theme.radius
                onActivated: backend.settings.markAsRead = currentValue
                onModelChanged: follow()
                onActiveFocusChanged: if (activeFocus) scroller.contentY = Math.max(0, Math.min(y, scroller.contentHeight - scroller.height))
                Component.onCompleted: follow()

                Connections {
                    target: backend.settings
                    function onMarkAsReadChanged() { markBox.follow() }
                }
            }

            Label {
                Layout.fillWidth: true
                text: dialog.markChoices[markBox.currentIndex]?.help ?? ""
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                opacity: 0.7
            }

            Label {
                Layout.fillWidth: true
                visible: backend.settings.error !== ""
                text: backend.settings.error
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                color: dialog.errorColor
            }

            Label {
                objectName: "version"
                Layout.fillWidth: true
                Layout.topMargin: 8
                text: qsTr("Version %1").arg(backend.version)
                textFormat: Text.PlainText
                font.pixelSize: 11
                opacity: 0.55
            }
        }
    }

    footer: DialogButtonBox {
        background: null
        DialogButton {
            text: qsTr("Close")
            onClicked: dialog.close()
        }
    }
}
