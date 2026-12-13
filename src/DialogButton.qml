import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A dialog's flat button. Tab reaches it but a click does not focus it, so
// clicking leaves the keyboard where it was, in a field say. Space, Return
// and Enter press it, before any Shortcut on those keys, and a ring in the
// accent shows when it has the keyboard.
//
// A held key presses it once, as its repeats would land on whatever the
// press took the keyboard to, "Remove key" after "Stop syncing" say. With
// Ctrl, Shift or Alt the keys do not press it. And a button that hides or
// turns off with the keyboard hands it on, as a hidden one still takes keys.
Button {
    id: control

    readonly property bool takesKeys: visible && enabled

    function plain(event) {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
    }

    // Only while the dialog around it shows: one closing gives the keyboard
    // back itself.
    function handOnFocus() {
        if (takesKeys || !activeFocus)
            return
        let top = control
        while (top.parent && top.parent !== Overlay.overlay)
            top = top.parent
        if (!top.visible)
            return
        const next = nextItemInFocusChain(true)
        if (next && next !== control)
            next.forceActiveFocus(Qt.TabFocusReason)
    }

    flat: true
    focusPolicy: Qt.TabFocus
    Material.roundedScale: theme.radius
    onTakesKeysChanged: handOnFocus()

    Keys.onShortcutOverride: event => event.accepted = takesKeys && plain(event)
                             && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)
    // Return and Enter click here. Space presses the button itself, which
    // clicks on the release, so a repeat or a modified Space is kept from it.
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            event.accepted = plain(event)
            if (event.accepted && !event.isAutoRepeat && takesKeys)
                clicked()
        } else if (event.key === Qt.Key_Space) {
            event.accepted = !plain(event) || event.isAutoRepeat || !takesKeys
        }
    }
    Keys.onReleased: event => event.accepted = event.key === Qt.Key_Space && event.isAutoRepeat

    Rectangle {
        objectName: "focusRing"
        anchors.fill: control.background
        visible: control.visualFocus
        radius: control.background.radius
        color: "transparent"
        border.color: control.Material.accentColor
        border.width: 2
    }
}
