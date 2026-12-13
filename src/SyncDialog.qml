import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Sets or clears the npub whose subscriptions, read articles, and saved
// views are synced with the Readstr web app. The events are public, so
// reading them needs only the public key; publishing this machine's own
// needs the account's secret key, which goes to the keyring alone, and the
// field lets go of it as soon as it is submitted or the dialog closes. That
// is as far as QML goes: the JavaScript strings it passed through are freed
// by the garbage collector, not wiped. A remote signer app (NIP-46) can sign
// instead, paired through a bunker:// link pasted here or a nostrconnect://
// link the app scans; only the pairing goes to the keyring.
Dialog {
    id: dialog

    readonly property color errorColor: Material.color(Material.Red, Material.theme === Material.Light ? Material.Shade700 : Material.Shade300)
    property bool invalid: false
    // Asking whether "Stop syncing" also removes the stored signing key.
    property bool confirmingStop: false
    // Asking whether another npub may delete the saved views of the last
    // one, or its category and tag changes not published yet, which nothing
    // brings back.
    property bool confirmingDrop: false
    readonly property bool asking: confirmingStop || confirmingDrop

    function submit() {
        if (field.text.trim() === "")
            return
        if (backend.syncNpubDropsViews(field.text)) {
            confirmingDrop = true
            scroller.ScrollBar.vertical.position = 0
            keepViewsButton.forceActiveFocus()
            return
        }
        syncWith(false)
    }

    function syncWith(dropViews) {
        confirmingDrop = false
        if (backend.setSyncNpub(field.text, dropViews))
            close()
        else
            invalid = true
    }

    // Kept from a field: the repeats of a Return held on a button land on
    // whatever field it handed the keyboard to.
    function isHeldReturn(event) {
        return event.isAutoRepeat && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
    }

    // With no Ctrl, Shift or Alt; the keypad's Enter counts.
    function plain(event) {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
    }

    function keepViews() {
        confirmingDrop = false
        field.forceActiveFocus(Qt.TabFocusReason)
    }

    function stopSyncing(removeKey) {
        backend.stopSync(removeKey)
        close()
    }

    // Asked unless the keyring has answered that it holds neither a key nor
    // a pairing: while a check is out, or after one failed, one may well be
    // there.
    function askToStop() {
        if (backend.signerMissing && !backend.signingBusy)
            return stopSyncing(false)
        confirmingStop = true
        scroller.ScrollBar.vertical.position = 0
        removeKeyButton.forceActiveFocus()
    }

    function addKey() {
        const key = keyField.text
        clearKey()
        if (key.trim() !== "")
            backend.addSigningKey(key)
    }

    // Set rather than clear()ed: clear() is an edit, which the field's undo
    // history keeps, so Ctrl+Z would bring the key back even in a password
    // field, while setting the text starts that history afresh.
    function clearKey() {
        keyField.text = ""
        bunkerField.text = ""
    }

    // The link's secret lets whoever holds it pair with the signer, so it
    // leaves the field the way a key does.
    function connectBunker() {
        const uri = bunkerField.text
        bunkerField.text = ""
        if (uri.trim() !== "")
            backend.connectBunker(uri)
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent.width - 64, 520)
    height: Math.min(implicitHeight, parent.height - 32)
    modal: true
    title: qsTr("Sync with Nostr")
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

    onOpened: {
        field.text = backend.syncNpub
        invalid = false
        confirmingStop = false
        confirmingDrop = false
        clearKey()
        backend.checkSigningKey()
        field.forceActiveFocus()
    }
    onClosed: {
        clearKey()
        confirmingStop = false
        confirmingDrop = false
    }

    // The form scrolls within a dialog no taller than the window, as the
    // pairing panel's code and link can take it past the window's bottom;
    // the footer's buttons stay in view below it.
    contentItem: ScrollView {
        id: scroller
        objectName: "syncDialogScroll"
        contentWidth: availableWidth
        clip: true

        // Scrolls the control the keyboard moves to into view. The layout is
        // brought up to date first: switching between the form and a
        // question moves the focus before the new content is laid out, and
        // the old positions and height would leave the control cut off.
        function reveal(item) {
            let inside = item
            while (inside && inside !== form)
                inside = inside.parent
            if (!inside)
                return
            form.ensurePolished()
            const flickable = scroller.contentItem
            const top = item.mapToItem(form, 0, 0).y
            if (top < flickable.contentY)
                flickable.contentY = top
            else if (top + item.height > flickable.contentY + flickable.height)
                flickable.contentY = Math.max(0, Math.min(top + item.height, flickable.contentHeight) - flickable.height)
        }

        // Cleared when the user scrolls, so the view stays where they took
        // it until the keyboard moves.
        property bool followsFocus: true

        function revealFocus() { reveal(Window.activeFocusItem) }
        function followFocus() { if (followsFocus) revealFocus() }

        Connections {
            target: scroller.Window.window
            enabled: dialog.visible
            function onActiveFocusItemChanged() {
                scroller.followsFocus = true
                scroller.revealFocus()
            }
        }
        // Content growing above the control, an error say, or a resize can
        // push it out of view with the focus left where it was. The check
        // waits for the layout to settle rather than running inside it.
        Connections {
            target: form
            enabled: dialog.visible
            function onHeightChanged() { Qt.callLater(scroller.followFocus) }
        }
        onHeightChanged: if (dialog.visible) Qt.callLater(followFocus)
        Connections {
            target: scroller.contentItem
            function onMovementStarted() { scroller.followsFocus = false }
        }
        Connections {
            target: scroller.ScrollBar.vertical
            function onPressedChanged() { if (scroller.ScrollBar.vertical.pressed) scroller.followsFocus = false }
        }

        ColumnLayout {
            id: form
            width: scroller.availableWidth
            spacing: 0

            ColumnLayout {
                Layout.fillWidth: true
                visible: !dialog.asking
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    text: qsTr("After every refresh, Readstr reads the subscriptions, read articles, and saved views the Readstr web app publishes for this npub. With the account's signing key, Readstr publishes its own subscriptions in return, and its read articles if you allow it, so a change here shows in the web app. What is published is public.")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    opacity: 0.7
                }

                TextField {
                    id: field
                    Layout.fillWidth: true
                    placeholderText: qsTr("npub or nprofile")
                    inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                    Material.roundedScale: theme.radius
                    onAccepted: dialog.submit()
                    onTextEdited: dialog.invalid = false
                    Keys.onPressed: event => event.accepted = dialog.isHeldReturn(event)
                }

                Label {
                    Layout.fillWidth: true
                    visible: backend.syncNpub !== "" && !!backend.syncedAt
                    text: {
                        translator.language
                        const date = backend.syncedAt
                        return date ? qsTr("Last synced %1").arg(date.toLocaleString(Qt.locale(), Locale.ShortFormat)) : ""
                    }
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    opacity: 0.7
                }

                Label {
                    Layout.fillWidth: true
                    visible: dialog.invalid
                    text: qsTr("That is not an npub or nprofile")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: dialog.errorColor
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    visible: backend.syncNpub !== ""
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Signing key")
                        textFormat: Text.PlainText
                        font.bold: true
                    }

                    Label {
                        Layout.fillWidth: true
                        text: backend.signingKeyStored
                              ? qsTr("A signing key for this account is stored in your keyring.")
                              : qsTr("Add this account's nsec so Readstr can sign as it. The key is kept only in your keyring.")
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        opacity: 0.7
                    }

                    // The field and its button share a row while both fit
                    // whole, and stack when a longer language needs the room.
                    GridLayout {
                        Layout.fillWidth: true
                        visible: !backend.signingKeyStored
                        columns: keyHint.advanceWidth + keyField.leftPadding + keyField.rightPadding
                                 + columnSpacing + addKeyButton.implicitWidth <= width ? 2 : 1
                        columnSpacing: 8
                        rowSpacing: 8

                        TextMetrics {
                            id: keyHint
                            font: keyField.font
                            text: keyField.placeholderText
                        }

                        TextField {
                            id: keyField
                            objectName: "signingKeyField"
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            placeholderText: qsTr("nsec or hex secret key")
                            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhHiddenText | Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                            Material.roundedScale: theme.radius
                            onAccepted: dialog.addKey()
                            Keys.onPressed: event => event.accepted = dialog.isHeldReturn(event)
                        }
                        DialogButton {
                            id: addKeyButton
                            objectName: "addSigningKeyButton"
                            text: qsTr("Add signing key")
                            enabled: keyField.text !== ""
                            onClicked: dialog.addKey()
                        }
                    }

                    DialogButton {
                        objectName: "forgetSigningKeyButton"
                        startsRemoval: true
                        text: qsTr("Forget key")
                        visible: backend.signingKeyStored
                        onClicked: backend.forgetSigningKey()
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: backend.signingBusy
                        text: qsTr("Waiting for the keyring…")
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        opacity: 0.7
                    }

                    Label {
                        objectName: "signingErrorLabel"
                        Layout.fillWidth: true
                        visible: backend.signingError !== ""
                        text: backend.signingError
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: dialog.errorColor
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 8
                        text: qsTr("Remote signer")
                        textFormat: Text.PlainText
                        font.bold: true
                    }

                    Label {
                        Layout.fillWidth: true
                        text: {
                            if (!backend.remoteSignerPaired)
                                return qsTr("Or let a signer app such as Amber sign for this account: paste its bunker:// link, or show a link for the app to scan. Only the pairing is kept, in your keyring.")
                            if (backend.signingKeyStored)
                                return qsTr("A remote signer is paired too. The signing key in your keyring is used first.")
                            return qsTr("Readstr signs through your signer app. The pairing is kept in your keyring.")
                        }
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        opacity: 0.7
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: !backend.remoteSignerPaired && !backend.remoteConnecting
                        spacing: 8

                        TextField {
                            id: bunkerField
                            objectName: "bunkerField"
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            placeholderText: qsTr("bunker:// link")
                            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                            Material.roundedScale: theme.radius
                            onAccepted: dialog.connectBunker()
                            Keys.onPressed: event => event.accepted = dialog.isHeldReturn(event)
                        }
                        DialogButton {
                            objectName: "connectBunkerButton"
                            text: qsTr("Connect")
                            enabled: bunkerField.text !== ""
                            onClicked: dialog.connectBunker()
                        }
                    }

                    DialogButton {
                        objectName: "nostrConnectButton"
                        text: qsTr("Connect with a signer app")
                        visible: !backend.remoteSignerPaired && !backend.remoteConnecting
                        onClicked: backend.startNostrConnect()
                    }

                    ColumnLayout {
                        objectName: "nostrConnectPanel"
                        Layout.fillWidth: true
                        visible: backend.remoteConnecting
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            visible: backend.nostrConnectUri !== ""
                            text: qsTr("Scan this code with your signer app, or copy the link into it.")
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }

                        // Drawn in process from the link; white around the code
                        // keeps the quiet zone a scanner needs on a dark theme.
                        Image {
                            objectName: "nostrConnectQr"
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: 200
                            Layout.preferredHeight: 200
                            visible: backend.nostrConnectQr !== ""
                            source: backend.nostrConnectQr
                            sourceSize: Qt.size(200, 200)
                            fillMode: Image.PreserveAspectFit
                            smooth: false
                            cache: false
                        }

                        TextEdit {
                            Layout.fillWidth: true
                            visible: backend.nostrConnectUri !== ""
                            text: backend.nostrConnectUri
                            textFormat: TextEdit.PlainText
                            wrapMode: TextEdit.WrapAnywhere
                            readOnly: true
                            selectByMouse: true
                            color: theme.foreground
                            opacity: 0.7
                            font.pixelSize: 11
                        }

                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Waiting for your signer app…")
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            opacity: 0.7
                        }

                        RowLayout {
                            spacing: 8

                            DialogButton {
                                objectName: "copyNostrConnectButton"
                                text: qsTr("Copy link")
                                visible: backend.nostrConnectUri !== ""
                                onClicked: backend.copyNostrConnectUri()
                            }
                            DialogButton {
                                objectName: "cancelRemoteConnectButton"
                                text: qsTr("Stop connecting")
                                onClicked: backend.cancelRemoteConnect()
                            }
                        }
                    }

                    DialogButton {
                        objectName: "disconnectSignerButton"
                        startsRemoval: true
                        text: qsTr("Disconnect signer")
                        visible: backend.remoteSignerPaired
                        onClicked: backend.disconnectSigner()
                    }

                    Label {
                        objectName: "remoteSignerWaitingLabel"
                        Layout.fillWidth: true
                        visible: backend.remoteSignerWaiting
                        text: qsTr("Approve the request in your signer app")
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                    }

                    // Shown as text to open by hand, never opened from here.
                    Label {
                        Layout.fillWidth: true
                        visible: backend.remoteAuthUrl !== ""
                        text: qsTr("Your signer app asks you to approve the request at this address:")
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                    }
                    TextEdit {
                        objectName: "remoteAuthUrl"
                        Layout.fillWidth: true
                        visible: backend.remoteAuthUrl !== ""
                        text: backend.remoteAuthUrl
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        readOnly: true
                        selectByMouse: true
                        color: theme.foreground
                    }

                    Label {
                        objectName: "remoteSignerErrorLabel"
                        Layout.fillWidth: true
                        visible: backend.remoteSignerError !== ""
                        text: backend.remoteSignerError
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: dialog.errorColor
                    }

                    CheckBox {
                        objectName: "publishReadsBox"
                        Layout.fillWidth: true
                        text: qsTr("Also publish my read articles (public)")
                        checked: backend.publishReads
                        focusPolicy: Qt.TabFocus
                        // A button's hand-off never lands here, where the
                        // next fresh key would toggle publishing.
                        property bool skipsHandOff: true
                        // Once for a held key, as each toggle publishes or
                        // stops publishing, and only with no Ctrl, Shift or
                        // Alt: Return and Enter toggle here, and are kept from
                        // the box with or without a modifier. Space's repeats,
                        // and a modified Space, are kept from the box, which
                        // toggles on each release; a release that ends a plain
                        // press still lets it go. Select, which a platform may
                        // have press the box too, is kept from it.
                        Keys.onPressed: event => {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                event.accepted = true
                                if (dialog.plain(event) && !event.isAutoRepeat) {
                                    toggle()
                                    toggled()
                                }
                            } else {
                                event.accepted = event.key === Qt.Key_Select
                                                 || (event.key === Qt.Key_Space && (event.isAutoRepeat || !dialog.plain(event)))
                            }
                        }
                        Keys.onReleased: event => event.accepted = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                                   || event.key === Qt.Key_Select
                                                   || (event.key === Qt.Key_Space && (event.isAutoRepeat || (!dialog.plain(event) && !pressed)))
                        onToggled: {
                            backend.setPublishReads(checked)
                            // Toggling broke the binding; the box shows what is stored.
                            checked = Qt.binding(() => backend.publishReads)
                        }
                    }

                    Label {
                        objectName: "confirmPublishLabel"
                        Layout.fillWidth: true
                        visible: !backend.signerMissing && !backend.publishConfirmed
                        text: qsTr("Changes are published after the first “Publish now” for this npub.")
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        opacity: 0.7
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: !backend.signerMissing
                        spacing: 8

                        Label {
                            objectName: "publishedLabel"
                            Layout.fillWidth: true
                            text: {
                                translator.language
                                if (backend.publishing)
                                    return qsTr("Publishing…")
                                const date = backend.publishedAt
                                return date ? qsTr("Last published %1").arg(date.toLocaleString(Qt.locale(), Locale.ShortFormat)) : ""
                            }
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            opacity: 0.7
                        }
                        DialogButton {
                            objectName: "publishNowButton"
                            text: qsTr("Publish now")
                            // Kept on while publishing, dimmed, so it never
                            // hands the keyboard on to "Stop syncing".
                            opacity: backend.publishing ? 0.5 : 1
                            onClicked: if (!backend.publishing) backend.publishNow()
                        }
                    }

                    Label {
                        objectName: "publishErrorLabel"
                        Layout.fillWidth: true
                        visible: backend.publishError !== ""
                        text: backend.publishError
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: dialog.errorColor
                    }
                }
            }

            // Asked in place of the form, as there is no confirm dialog to
            // borrow. Removing the key is the default, focused first; Tab moves
            // between the answers and Enter takes the focused one. Here only
            // a fresh Return or Enter with no modifier removes the key: a
            // repeat is the held key that asked, and a modified one is what
            // a focused answer leaves alone.
            ColumnLayout {
                id: confirmation
                objectName: "stopSyncConfirmation"
                Layout.fillWidth: true
                visible: dialog.confirmingStop
                spacing: 12
                Keys.onReturnPressed: event => confirmation.removeOnKey(event)
                Keys.onEnterPressed: event => confirmation.removeOnKey(event)

                function removeOnKey(event) {
                    if (!event.isAutoRepeat && dialog.plain(event))
                        dialog.stopSyncing(true)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Also remove this account's signing key and remote signer pairing from your keyring? Syncing stops either way.")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }

                // Here rather than in the footer, whose DialogButtonBox resets
                // the highlight that marks the default.
                RowLayout {
                    Layout.alignment: Qt.AlignRight
                    spacing: 8

                    DialogButton {
                        objectName: "keepKeyButton"
                        text: qsTr("Keep key")
                        onClicked: dialog.stopSyncing(false)
                    }
                    DialogButton {
                        id: removeKeyButton
                        objectName: "removeKeyButton"
                        startsRemoval: true
                        text: qsTr("Remove key")
                        // Flat, as Material's raised fill is drawn through the
                        // elevation layer the software scene graph leaves out,
                        // and highlighted, it takes the accent color.
                        highlighted: true
                        onClicked: dialog.stopSyncing(true)
                    }
                }
            }

            // Asked in place of the form, as for "Stop syncing". Keeping the
            // views is the default, focused first, as removing them cannot
            // be undone.
            ColumnLayout {
                objectName: "dropViewsConfirmation"
                Layout.fillWidth: true
                visible: dialog.confirmingDrop
                spacing: 12

                Label {
                    Layout.fillWidth: true
                    text: qsTr("The saved views here, or category and tag changes not published yet, came from another npub. Syncing with this one removes them from this computer, with the views' mute words and any edits not published yet, and that cannot be undone.")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }

                RowLayout {
                    Layout.alignment: Qt.AlignRight
                    spacing: 8

                    DialogButton {
                        id: keepViewsButton
                        objectName: "keepViewsButton"
                        text: qsTr("Keep them")
                        highlighted: true
                        onClicked: dialog.keepViews()
                    }
                    DialogButton {
                        objectName: "dropViewsButton"
                        startsRemoval: true
                        text: qsTr("Remove them")
                        onClicked: dialog.syncWith(true)
                    }
                }
            }
        }
    }

    footer: DialogButtonBox {
        background: null
        DialogButton {
            objectName: "stopSyncButton"
            startsRemoval: true
            text: qsTr("Stop syncing")
            visible: backend.syncNpub !== "" && !dialog.asking
            onClicked: dialog.askToStop()
        }
        DialogButton {
            text: qsTr("Cancel")
            onClicked: dialog.close()
        }
        DialogButton {
            text: qsTr("Sync")
            visible: !dialog.asking
            enabled: field.text.trim() !== "" && !backend.syncing
            onClicked: dialog.submit()
        }
    }
}
