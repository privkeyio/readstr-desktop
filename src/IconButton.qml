import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A header's button: an icon from icons/ in the theme's foreground, or its
// accent, named for screen readers, with a tip on hover. It takes no focus,
// so the window's single keys keep working after a click. One that toggles
// is `checkable`, and shows `on` rather than flipping by itself.
ToolButton {
    id: button

    property string name: ""
    property string tip: ""
    property bool accented: false
    property bool on: false

    implicitWidth: 36
    implicitHeight: 36
    icon.width: 20
    icon.height: 20
    icon.color: !enabled ? Qt.alpha(theme.foreground, 0.35) : accented ? theme.accent : theme.foreground
    focusPolicy: Qt.NoFocus
    checked: on
    Accessible.name: name
    Accessible.checkable: checkable
    Accessible.checked: checked
    Material.roundedScale: theme.radius
    // Not every desktop's Qt platform theme turns hover on.
    hoverEnabled: true
    ToolTip.visible: hovered
    ToolTip.delay: 500
    // Qt's own 10 s run on from one button to the next, so a tip could go
    // just after it came.
    ToolTip.timeout: -1
    ToolTip.text: tip
    // A click flips `checked` before the action it asks for has happened,
    // or failed; this puts it back to following `on`.
    onToggled: checked = Qt.binding(() => button.on)
}
