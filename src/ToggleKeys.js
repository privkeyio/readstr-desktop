.pragma library

// The keys of a box or a switch that toggles once a press, held or not, and
// only with no Ctrl, Shift or Alt. Return and Enter toggle it here, and are
// kept from it with or without a modifier; one pressed while Space holds it
// down leaves the toggle to Space's release. Space's repeats, and a modified
// Space, are kept from it, as it toggles on each release; a release that
// ends a plain press still lets it go. Select, which a platform may have
// press it too, is kept from it.

// With no Ctrl, Shift or Alt; the keypad's Enter counts.
function plain(event) {
    return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
}

// Whether a press of Space or Select is kept from a button, which would
// press it.
function keepsPress(event) {
    return event.key === Qt.Key_Select
           || (event.key === Qt.Key_Space && (event.isAutoRepeat || !plain(event)))
}

// Whether a release of Space or Select is kept from `control`, which would
// click it.
function keepsRelease(control, event) {
    return event.key === Qt.Key_Select
           || (event.key === Qt.Key_Space && (event.isAutoRepeat || (!plain(event) && !control.pressed)))
}

function press(control, event) {
    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
        event.accepted = true
        if (plain(event) && !event.isAutoRepeat && !control.pressed) {
            control.toggle()
            control.toggled()
        }
    } else {
        event.accepted = keepsPress(event)
    }
}

function release(control, event) {
    event.accepted = event.key === Qt.Key_Return || event.key === Qt.Key_Enter || keepsRelease(control, event)
}
