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
// turns off with the keyboard hands it on: a hidden one still takes keys,
// and one turned off leaves the keyboard with the dialog. The hand-off
// passes over a button that starts removing something, and over any item
// that sets skipsHandOff, a box a fresh key would toggle say. Select, which
// a platform may have press a button too, is kept from it.
Button {
    id: control

    property bool startsRemoval: false
    property bool skipsHandOff: startsRemoval
    readonly property bool takesKeys: visible && enabled

    function plain(event) {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
    }

    // Only while the dialog around it shows: one closing gives the keyboard
    // back itself.
    function handOnFocus() {
        if (takesKeys || !activeFocus)
            return
        handOn()
    }

    // Turned off, the button has already lost the keyboard to the scope
    // around it, so this waits for that to settle and hands it on unless
    // something else has taken it since. A holder outside the dialog, as
    // after close(), keeps it.
    function handOnLostFocus() {
        if (takesKeys || activeFocus)
            return
        const holder = Window.activeFocusItem
        let around = control.parent
        while (holder && around && around !== holder && around.parent !== Overlay.overlay)
            around = around.parent
        if (!holder || around === holder)
            handOn()
    }

    function handOn() {
        let top = control
        while (top.parent && top.parent !== Overlay.overlay)
            top = top.parent
        if (!top.visible)
            return
        let next = nextItemInFocusChain(true)
        for (let i = 0; i < 100 && next && next !== control && next.skipsHandOff; ++i)
            next = next.nextItemInFocusChain(true)
        if (next && next !== control && !next.skipsHandOff)
            next.forceActiveFocus(Qt.TabFocusReason)
    }

    flat: true
    focusPolicy: Qt.TabFocus
    Material.roundedScale: theme.radius
    onTakesKeysChanged: handOnFocus()
    onActiveFocusChanged: if (!activeFocus) Qt.callLater(handOnLostFocus)

    Keys.onShortcutOverride: event => event.accepted = takesKeys && plain(event)
                             && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)
    // Return and Enter click here, and are kept from the button itself with
    // or without a modifier, as a platform theme may have them press it too,
    // modifiers and all. Space presses the button itself, which clicks on the
    // release, so a repeat or a modified Space is kept from it.
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            event.accepted = true
            if (plain(event) && !event.isAutoRepeat && takesKeys)
                clicked()
        } else if (event.key === Qt.Key_Space) {
            event.accepted = !plain(event) || event.isAutoRepeat || !takesKeys
        } else {
            event.accepted = event.key === Qt.Key_Select
        }
    }
    Keys.onReleased: event => event.accepted = event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Select
                                               || (event.key === Qt.Key_Space && event.isAutoRepeat)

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
