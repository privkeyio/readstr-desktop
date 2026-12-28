import QtQuick

// Asks before a feed and its articles leave the library, and says when that
// cannot be undone, which it may learn once open, or only as the unsubscribe
// is refused: then it asks again.
ConfirmDialog {
    id: dialog

    property var feedId: 0
    property string feedTitle: ""
    // From asking until answered: `opened` is false as the dialog comes, and
    // `visible` true as it goes.
    property bool asking: false

    function ask(id, name) {
        feedId = id
        feedTitle = name
        cancelByDefault = false
        asking = true
        open()
        backend.checkUnsubscribe(id)
    }

    onAboutToHide: asking = false

    Connections {
        target: backend
        function onUnsubscribeTooLarge(id) {
            if (dialog.asking && dialog.feedId === id)
                dialog.cancelByDefault = true
        }
        function onUnsubscribeRefused(id, name) {
            // Another feed is being asked about: the status bar says it.
            if (dialog.asking && dialog.feedId !== id)
                return
            dialog.feedId = id
            dialog.feedTitle = name
            dialog.cancelByDefault = true
            dialog.asking = true
            dialog.open()
        }
    }

    title: qsTr("Unsubscribe?")
    // The warning first, so a long title cannot push it out.
    message: (cancelByDefault ? qsTr("This cannot be undone, as the feed is too large.") + "\n\n" : "")
             + qsTr("%1 and its articles will be removed from the library.").arg(feedTitle)
    confirmText: qsTr("Unsubscribe")
    confirmObjectName: "unsubscribeConfirm"
    onConfirmed: backend.unsubscribe(feedId, cancelByDefault)
}
