import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The articles of the selected source, as the ⋮ menu has them shown and
// sorted, or those of them a search finds, best match first.
Rectangle {
    id: pane

    property bool active: false
    // Whether Esc has a search to clear: one typed, or the field ready for one.
    readonly property bool searchOpen: searchField.activeFocus || searchField.text !== ""

    property bool sourcesShown: true
    // The sources header's buttons sit here while the sources are hidden.
    readonly property Item actionsSlot: actionsPlace
    readonly property bool menuOpen: optionsMenu.visible

    signal activated()
    signal toggleSourcesRequested()

    color: theme.background

    function focusSearch() {
        searchField.forceActiveFocus()
        searchField.selectAll()
    }

    function clearSearch() {
        searchDelay.stop()
        searchField.clear()
        backend.searchQuery = ""
        leaveSearch()
    }

    // Opens the ⋮ menu under its button, with nothing highlighted, as F10
    // opens the ☰ one.
    function openMenu() {
        optionsMenu.popup(optionsButton, pane.LayoutMirroring.enabled ? 0 : optionsButton.width - optionsMenu.width, optionsButton.height)
    }

    // The keyboard goes back to the list, so J, K and the other single keys
    // act on it rather than type into the field.
    function leaveSearch() {
        if (searchField.activeFocus)
            list.forceActiveFocus()
    }

    function viewName() {
        switch (backend.sourceKind) {
        case "unread": return qsTr("Unread")
        case "starred": return qsTr("Starred")
        case "category":
        case "feed":
        case "view": return backend.sourceTitle
        case "tag": return "#" + backend.sourceTitle
        default: return qsTr("All articles")
        }
    }

    // What the list is narrowed to or sorted by beyond what its source is
    // itself, for the line under the title; empty for nothing.
    function chosenOptions() {
        const chosen = []
        if (backend.articleShow !== backend.ownArticleShow)
            chosen.push(backend.articleShow === "unread" ? qsTr("Unread only")
                        : backend.articleShow === "read" ? qsTr("Read only") : qsTr("All articles"))
        if (backend.articleSort !== backend.ownArticleSort)
            chosen.push(backend.articleSort === "oldest" ? qsTr("Oldest first") : qsTr("Newest first"))
        return chosen
    }

    // A heading of the ⋮ menu, which the arrow keys pass over.
    component OptionHeading: Label {
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignLeft
        leftPadding: 16
        rightPadding: 16
        topPadding: 8
        bottomPadding: 4
        elide: Text.ElideRight
        font.pixelSize: 11
        font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase
        opacity: 0.55
    }

    // One of a group's choices, the one in force checked and washed in the
    // accent, with a line on what it does when it needs one.
    component Option: MenuItem {
        id: option
        property string help: ""
        checkable: true
        leftPadding: 16
        rightPadding: 16
        implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
        implicitHeight: Math.max(36, contentItem.implicitHeight + 12)
        Accessible.description: help
        Accessible.checkable: checkable
        Accessible.checked: checked

        indicator: Label {
            x: option.mirrored ? option.width - width - option.rightPadding : option.leftPadding
            y: (option.height - height) / 2
            visible: option.checked
            opacity: option.enabled ? 1 : 0.5
            text: "✓"
            textFormat: Text.PlainText
            color: theme.accent
            Accessible.ignored: true
        }

        contentItem: Item {
            readonly property int indent: 24
            // By the text, as nothing is visible in a closed menu, whose
            // width openMenu() places it by.
            readonly property bool helped: option.help !== ""
            implicitWidth: indent + Math.max(title.implicitWidth, helped ? hint.implicitWidth : 0)
            implicitHeight: title.implicitHeight + (helped ? hint.implicitHeight : 0)
            opacity: option.enabled ? 1 : 0.5

            Column {
                x: option.mirrored ? 0 : parent.indent
                width: parent.width - parent.indent
                anchors.verticalCenter: parent.verticalCenter

                Label {
                    id: title
                    width: parent.width
                    text: option.text
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    font.weight: option.checked ? Font.DemiBold : Font.Normal
                }

                Label {
                    id: hint
                    width: parent.width
                    visible: option.help !== ""
                    text: option.help
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    opacity: 0.6
                }
            }
        }

        background: Rectangle {
            color: option.highlighted ? Qt.alpha(theme.foreground, 0.12)
                 : option.checked ? Qt.alpha(theme.accent, 0.16) : "transparent"
        }
    }

    ButtonGroup { id: showGroup }
    ButtonGroup { id: sortGroup }
    ButtonGroup { id: markGroup }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            Layout.leftMargin: 4
            Layout.rightMargin: 4
            spacing: 0

            IconButton {
                objectName: "sourcesButton"
                icon.source: "qrc:/icons/sidebar.svg"
                // The sources are on the right in a right-to-left window,
                // and the icon is the same upside down.
                contentItem.rotation: mirrored ? 180 : 0
                name: qsTr("Show or hide the sources")
                tip: qsTr("Show or hide the sources (F9)")
                checkable: true
                on: pane.sourcesShown
                onClicked: pane.toggleSourcesRequested()
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 6
                Layout.rightMargin: 6
                spacing: 0

                Label {
                    objectName: "viewTitle"
                    Layout.fillWidth: true
                    text: pane.viewName()
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }

                Label {
                    objectName: "articleCount"
                    Layout.fillWidth: true
                    text: [qsTr("%Ln articles", "", backend.articles.count)].concat(pane.chosenOptions()).join(" · ")
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.pixelSize: 11
                    opacity: 0.55
                }
            }

            IconButton {
                objectName: "markViewReadButton"
                icon.source: "qrc:/icons/check-all.svg"
                name: qsTr("Mark everything in the view read")
                tip: qsTr("Mark everything in the view read (Ctrl+Shift+A)")
                enabled: backend.articles.count > 0
                onClicked: backend.markViewRead()
            }

            IconButton {
                id: optionsButton
                objectName: "listOptionsButton"
                icon.source: "qrc:/icons/more.svg"
                name: qsTr("View options")
                tip: qsTr("View options (Shift+F10)")
                accented: pane.chosenOptions().length > 0
                ToolTip.visible: hovered && !optionsMenu.visible
                onClicked: pane.openMenu()

                Menu {
                    id: optionsMenu
                    objectName: "listOptionsMenu"
                    // As wide as its widest item, up to half the window, as
                    // the sources pane's menus are.
                    implicitWidth: {
                        let widest = 0
                        for (let i = 0; i < count; ++i)
                            widest = Math.max(widest, itemAt(i)?.implicitWidth ?? 0)
                        return Math.max(220, Math.min(widest + leftPadding + rightPadding, pane.Window.width / 2))
                    }
                    Material.roundedScale: theme.radius
                    background: Rectangle {
                        radius: Math.min(4, theme.radius)
                        color: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.08))
                        border.color: Qt.alpha(theme.foreground, 0.15)
                        border.width: 1
                    }

                    // The Unread source lists unread articles alone.
                    OptionHeading { text: qsTr("Show") }
                    Option { objectName: "showAll"; text: qsTr("All articles"); enabled: backend.sourceKind !== "unread"; ButtonGroup.group: showGroup; checked: backend.articleShow === "all"; onTriggered: backend.articleShow = "all" }
                    Option { objectName: "showUnread"; text: qsTr("Unread only"); enabled: backend.sourceKind !== "unread"; ButtonGroup.group: showGroup; checked: backend.articleShow === "unread"; onTriggered: backend.articleShow = "unread" }
                    Option { objectName: "showRead"; text: qsTr("Read only"); enabled: backend.sourceKind !== "unread"; ButtonGroup.group: showGroup; checked: backend.articleShow === "read"; onTriggered: backend.articleShow = "read" }
                    MenuSeparator {}
                    OptionHeading { text: qsTr("Sort") }
                    Option { objectName: "sortNewest"; text: qsTr("Newest first"); ButtonGroup.group: sortGroup; checked: backend.articleSort === "newest"; onTriggered: backend.articleSort = "newest" }
                    Option { objectName: "sortOldest"; text: qsTr("Oldest first"); ButtonGroup.group: sortGroup; checked: backend.articleSort === "oldest"; onTriggered: backend.articleSort = "oldest" }
                    MenuSeparator {}
                    OptionHeading { text: qsTr("Mark as read") }
                    Option { objectName: "markOnOpen"; text: qsTr("On open"); help: qsTr("As soon as I open the article"); ButtonGroup.group: markGroup; checked: backend.settings.markAsRead === "on-open"; onTriggered: backend.settings.markAsRead = "on-open" }
                    Option { objectName: "markAfterDelay"; text: qsTr("After 10 seconds"); help: qsTr("Gives me a moment before marking it read"); ButtonGroup.group: markGroup; checked: backend.settings.markAsRead === "after-10s"; onTriggered: backend.settings.markAsRead = "after-10s" }
                    Option { objectName: "markNever"; text: qsTr("Never automatically"); help: qsTr("Only when I mark it read myself"); ButtonGroup.group: markGroup; checked: backend.settings.markAsRead === "never"; onTriggered: backend.settings.markAsRead = "never" }
                }
            }

            Item {
                id: actionsPlace
                visible: children.length > 0
                implicitWidth: visible ? children[0].implicitWidth : 0
                implicitHeight: visible ? children[0].implicitHeight : 0
            }
        }

        TextField {
            id: searchField
            objectName: "searchField"
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 6
            placeholderText: qsTr("Search articles")
            // As much as the library searches for; the rest would be ignored.
            maximumLength: 256
            inputMethodHints: Qt.ImhNoAutoUppercase
            Material.roundedScale: theme.radius
            // The list follows a pause in typing rather than every key, so a
            // large library is not searched once a letter.
            onTextEdited: searchDelay.restart()
            onAccepted: {
                searchDelay.stop()
                backend.searchQuery = text
                pane.leaveSearch()
            }
        }

        Timer {
            id: searchDelay
            interval: 250
            onTriggered: backend.searchQuery = searchField.text
        }

        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: backend.articles
            currentIndex: backend.articleIndex
            keyNavigationEnabled: false
            boundsBehavior: Flickable.StopAtBounds
            onCurrentIndexChanged: if (currentIndex >= 0) positionViewAtIndex(currentIndex, ListView.Contain)
            ScrollBar.vertical: ScrollBar {}

            delegate: Item {
                id: row
                required property int index
                required property string feedTitle
                required property string title
                required property var published
                required property bool read
                required property bool starred
                required property bool highlighted
                required property string preview

                readonly property bool selected: index === backend.articleIndex

                width: ListView.view.width
                height: content.implicitHeight + 20

                // A filter rule's highlight: a faint wash of the accent, which
                // the text reads over in a light and a dark theme alike, and
                // a bar of it at the leading edge.
                Rectangle {
                    objectName: "highlight"
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    anchors.topMargin: 1
                    anchors.bottomMargin: 1
                    radius: Math.min(4, theme.radius)
                    visible: row.highlighted
                    color: Qt.alpha(theme.accent, 0.1)

                    Rectangle {
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        width: 3
                        color: theme.accent
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    anchors.topMargin: 1
                    anchors.bottomMargin: 1
                    radius: Math.min(4, theme.radius)
                    visible: row.selected || hover.hovered
                    color: row.selected ? Qt.alpha(theme.accent, pane.active ? 0.28 : 0.16) : Qt.alpha(theme.foreground, 0.06)
                }

                Rectangle {
                    visible: !row.read
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    y: 17
                    width: 7
                    height: 7
                    radius: 3.5
                    color: theme.accent
                }

                ColumnLayout {
                    id: content
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 26
                    anchors.rightMargin: 16
                    spacing: 4

                    Label {
                        Layout.fillWidth: true
                        text: row.title
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        font.weight: row.read ? Font.Normal : Font.DemiBold
                        opacity: row.read ? 0.7 : 1
                    }

                    Label {
                        objectName: "articlePreview"
                        Layout.fillWidth: true
                        visible: text !== ""
                        text: row.preview
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        opacity: 0.6
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            text: row.feedTitle
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            maximumLineCount: 1
                            font.pixelSize: 11
                            opacity: 0.55
                        }

                        Label {
                            text: {
                                translator.language
                                return row.published ? row.published.toLocaleDateString(Qt.locale(), Locale.ShortFormat) : ""
                            }
                            textFormat: Text.PlainText
                            font.pixelSize: 11
                            opacity: 0.55
                        }

                        Label {
                            visible: row.starred
                            text: "★"
                            Accessible.name: qsTr("Starred")
                            textFormat: Text.PlainText
                            font.pixelSize: 12
                            color: theme.accent
                        }
                    }
                }

                HoverHandler { id: hover }

                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        pane.leaveSearch()
                        pane.activated()
                        // Last, as opening the last unread article takes
                        // this row away.
                        backend.selectArticle(row.index)
                    }
                }
            }
        }

        // A view's keywords are looked for in only so many of its articles,
        // so a view of rare ones over a large library says it may hold more.
        Label {
            objectName: "viewScanCapped"
            visible: backend.viewScanCapped
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 6
            Layout.bottomMargin: 6
            text: {
                translator.language
                return qsTr("Showing keyword matches among this view's first %1 articles")
                    .arg(backend.viewScanLimit.toLocaleString(Qt.locale(), 'f', 0))
            }
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.pixelSize: 11
            opacity: 0.6
        }
    }

    Label {
        objectName: "emptyList"
        anchors.centerIn: parent
        width: parent.width - 48
        visible: backend.articles.count === 0 && backend.feedCount > 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: backend.searching ? qsTr("No articles match the search")
            // Past the scan of a view's words there may be more.
            : backend.articleShow === "unread" && !backend.viewScanCapped ? qsTr("All caught up")
            : backend.articleShow === "read" && !backend.viewScanCapped ? qsTr("No read articles")
            : backend.sourceKind === "starred" ? qsTr("Press S to star an article")
            : backend.sourceKind === "view" ? qsTr("No articles in this view")
            : qsTr("No articles yet")
        textFormat: Text.PlainText
        opacity: 0.55
    }
}
