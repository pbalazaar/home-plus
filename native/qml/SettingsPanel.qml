import QtQuick 2.4
import QtGraphicalEffects 1.0

// Settings over what's playing (opened by ControlCenterView.qml): Home+'s two panes, as it draws them
// (sheet.c: draw_split, draw_row; the same sizes), its pages on the left and the one on show on the right,
// with its keys (settings.c: settings_keydown). The service has the pages and changes a row when asked
// (service/src/settings.c): this draws them and says which row. A row that can't be done over an app opens Home+; one
// that `closes` closes the panel once the service has done it (what it opened is under the panel).
Item {
    id: panel
    anchors.fill: parent

    property var view              // ControlCenterView.qml
    property var pages: []         // the service's pages (service/src/settings.c: settings_state())
    property int cat: 0            // the page on show
    property bool side: true       // the focus is on the list of pages; else on row `index` of the page
    property int index: 0
    property int first: 0          // the row at the top of the list
    property var changes: []       // what's been pressed and not yet answered: the first is on its way
    property int openings: 0       // an answer to an older opening is let be
    property string problem: ""    // a change that didn't work says so in the hint's place
    property alias rowItems: rowRepeater

    // Home+'s two panes (home.h: SPLIT_*, SWATCH_D; settings.c: SWATCH_PITCH; its list's words at 29 px)
    readonly property int splitW: 1600
    readonly property int splitH: 860
    readonly property int splitSide: 460
    readonly property int splitCat: 64
    readonly property int splitCatGap: 6
    readonly property int splitRow: 96
    readonly property int splitGap: 12
    readonly property int splitTitlePx: 40
    readonly property int splitDescPx: 24
    readonly property int splitHintPx: 22
    readonly property int swatchD: 34
    readonly property int swatchPitch: 50
    readonly property int catPx: 29
    readonly property int pad: view.sheetPad
    readonly property int rad: 28 + pad // corners concentric with the rows

    readonly property var page: pages[cat] || ({ id: "", name: "", about: "", body: "", rows: [] })
    readonly property var rows: page.rows || []
    readonly property var row: rows[index] || ({})
    readonly property string focusedText: problem || (side ? page.name : (row.label || "")
        + (row.value ? ". " + row.value : "") + (row.desc ? ". " + row.desc : ""))
    readonly property string hint: side ? view.tr("OK or → opens  ·  Back closes Settings")
        : row.kind === "step" ? view.tr("← → change  ·  Back returns to the list")
        : row.kind === "home" ? view.tr("OK opens Home+  ·  Back returns to the list") : view.tr("OK selects  ·  Back returns to the list")

    // Larger type reflows both panes. Each icon page has a taller first row and thin
    // dividers between groups at normal size. With larger type use four equal rows.
    readonly property bool big: view.large > 0
    readonly property bool extra: view.large > 1
    readonly property bool remote: page.id === "remote"
    readonly property bool illustrated: rows.length > 0 && !!rows[0].icon
    readonly property bool compact: illustrated && !big
    readonly property int sideW: extra ? 550 : big ? 510 : splitSide
    readonly property int sectionPx: extra ? 38 : big ? 35 : catPx
    readonly property int catH: big ? 76 : splitCat
    readonly property int catStep: catH + (big ? 8 : splitCatGap)
    readonly property int catTop: pad + title.height + 32
    readonly property int catFit: Math.max(1, Math.floor((splitH - pad - catTop + catStep - catH) / catStep))
    readonly property int catFirst: Math.max(0, cat + 1 - catFit)
    readonly property int rowH: extra ? 128 : big ? 118 : compact ? (remote ? 77 : 85) : splitRow
    readonly property int rowGap: big ? 24 : compact ? 10 : splitGap
    readonly property int step: rowH + rowGap
    readonly property int mainPx: extra ? 42 : big ? 37 : view.sheetButtonPx
    readonly property int subPx: extra ? 38 : big ? 34 : illustrated ? 28 : view.sheetBodyPx
    readonly property real listTop: pageAbout.y + pageAbout.height + (big && illustrated ? 46 : compact && !remote ? 21 : 28)
        + (body.visible ? body.height + 24 : 0)
    function divider(i) {
        if (!compact || i < 1 || i >= rows.length) return 0;
        if (!remote) return i === 1 ? 20 : 0;
        return rows[i].id === "settingsButton" || rows[i].id === "remoteGuide" ? 24 : 0;
    }
    function offset(i) {
        if (!compact || i <= 0) return 0;
        var y = (remote ? 96 : 92) - rowH;
        for (var j = 1; j <= i; j++) y += divider(j);
        return y;
    }
    readonly property real listRoom: box.height - pad - hintText.height - (illustrated ? 12 : 20) - listTop
    readonly property int fit: Math.floor((listRoom + rowGap - offset(rows.length)) / step)
    readonly property int shown: rows.length < fit ? rows.length : Math.max(fit, 1)

    property real scroll: first
    Behavior on scroll { enabled: !panel.side && !panel.view.still; NumberAnimation { duration: panel.view.standard; easing.type: Easing.OutCubic } }

    property real t: view.listKind === 4 ? 1 : 0 // (closing, it goes with the panel)
    Behavior on t { NumberAnimation { duration: panel.view.standard; easing.type: Easing.OutCubic } }
    visible: t > 0.01
    opacity: view.fadeIn(view.shown)

    // ---- the service's pages

    // Settings, on the list of pages, or with the focus in page `to`
    function open(to) {
        var mine = ++openings;
        changes = [];
        view.host.call("settings", {}, function (a) {
            if (mine !== openings || view.closing || (view.listKind && view.listKind !== 4)) return;
            if (a.returnValue === false || !a.pages || !a.pages.length) {
                view.problem = view.tr("The TV didn’t do that");
                return;
            }
            pages = a.pages;
            if (a.prefs) view.follow(a.prefs, a.frame);
            problem = "";
            showPage(Math.max(0, pageOf(to)));
            if (pageOf(to) >= 0) enter();
            view.listKind = 4;
        });
    }

    function pageOf(id) {
        for (var i = 0; i < pages.length; i++) if (pages[i].id === id) return i;
        return -1;
    }

    function rowOf(id) {
        for (var i = 0; i < rows.length; i++) if (rows[i].id === id) return i;
        return -1;
    }

    // the pages again: on the same row, if it's still there (a look's choice comes and goes)
    function load(a) {
        if (!a || !a.pages) return;
        var was = page.id, at = row.id;
        pages = a.pages;
        if (a.prefs) view.follow(a.prefs, a.frame);
        cat = Math.max(0, pageOf(was));
        index = rowOf(at) >= 0 ? rowOf(at) : Math.max(0, Math.min(index, rows.length - 1));
        keep();
    }

    // One change at a time, in order: each is made from what the one before left, and two requests at once
    // needn't reach the service in the order they were sent
    function change(r, dir) {
        problem = "";
        changes.push({ row: r.id, dir: dir, closes: r.closes === true });
        if (changes.length === 1) sendChange();
    }

    function sendChange() {
        if (!changes.length) return;
        var c = changes[0], mine = openings;
        view.host.call("settings", { row: c.row, dir: c.dir }, function (a) {
            if (mine !== openings || view.closing) {
                if (view.closing) changes = [];
                return;
            }
            changes.shift();
            if (a.returnValue === false || (!c.closes && !a.pages)) problem = view.tr("The TV didn’t do that"); // (as it was: nothing has changed)
            else if (c.closes) { changes = []; view.close(); return; } // (what it opened is under the panel; what's still to send goes with it)
            else load(a);
            if (changes.length) sendChange();
        });
    }

    // ---- moving (settings.c: settings_keydown, settings_enter; util.c: keep_in_view)

    function keep() {
        var margin = shown > 4 ? 1 : 0, f = first;
        if (f > index - margin) f = index - margin;
        if (f < index + margin - (shown - 1)) f = index + margin - (shown - 1);
        if (f > rows.length - shown) f = rows.length - shown;
        first = Math.max(0, f);
    }

    function showPage(c) {
        if (c < 0 || c >= pages.length) return;
        cat = c;
        side = true;
        index = first = 0;
    }

    // from the list into the page on show (App Tiles: on the look that's on)
    function enter() {
        if (!rows.length) return;
        var on = 0;
        for (var i = 0; i < rows.length; i++) if (rows[i].kind === "check" && rows[i].on) on = i;
        side = false;
        index = on;
        keep();
    }

    function move(dx, dy) {
        problem = "";
        if (side) {
            if (dy && cat + dy >= 0 && cat + dy < pages.length) {
                showPage(cat + dy);
                view.tick();
            } else if (dx > 0 && rows.length) {
                enter();
                view.tick();
            }
        } else if (dy) {
            var to = Math.max(0, Math.min(rows.length - 1, index + dy));
            if (to !== index) view.tick();
            index = to;
            keep();
        } else if (row.kind === "step") {
            view.tick();
            change(row, dx);
        } else if (row.kind === "tint") {
            if (row.colours && row.on + dx >= 0 && row.on + dx < row.colours.length) {
                view.tick();
                change(row, dx);
            }
        } else if (dx < 0) {
            side = true;
            view.tick();
        }
    }

    function ok() {
        if (side) {
            enter();
        } else if (row.kind === "home") { // what can't be done over an app: Home+, on this page
            view.overlay({ event: "open", target: row.page });
            view.close();
        } else if (row.kind === "app") {
            view.overlay({ event: "open", app: row.app });
            view.close();
        } else if (row.kind) {
            change(row, row.kind === "tint" ? "next" : 1); // (Left and Right stop at the last colour; OK goes round)
        }
    }

    function back() {
        if (side) view.listKind = 0;
        else side = true;
    }

    // ---- what's behind steps back, as behind a sheet

    Rectangle {
        anchors.fill: parent
        color: "black"
        opacity: (panel.view.contrast ? 0.6 : 80 / 255) * panel.t
        MouseArea { anchors.fill: parent; hoverEnabled: true; enabled: panel.view.pointerEnabled && panel.view.listKind === 4 && !panel.view.closing } // clicks behind it do nothing
    }

    Item {
        id: box
        width: panel.splitW
        height: panel.splitH
        x: (panel.width - width) / 2
        y: (panel.height - height) / 2
        opacity: panel.t
        scale: panel.view.still ? 1 : 0.96 + 0.04 * panel.t

        Glass {
            anchors.fill: parent
            radius: panel.rad
            sourceA: panel.view.pictureA; sourceB: panel.view.pictureB; fade: panel.view.fade
            live: panel.view.hasFrame
            solid: panel.view.solid; dim: panel.view.editDim
            screenX: box.x
            screenY: box.y
        }
        Rectangle {
            anchors.fill: parent
            radius: panel.rad
            color: panel.view.contrast ? "#07090e" : Qt.rgba(16 / 255, 16 / 255, 20 / 255, 0.35)
            border.width: panel.view.contrast ? 2 : 0
            border.color: "#deefff"
        }

        // ---- the list of pages, under Settings' name

        Text {
            id: title
            x: panel.pad + 24
            y: panel.pad
            width: Math.min(implicitWidth, panel.sideW - panel.pad - 40)
            elide: Text.ElideRight
            text: panel.view.tr("Settings")
            color: "white"
            opacity: (panel.view.contrast || panel.illustrated ? 1 : panel.view.textStatic / 255)
            font.family: panel.view.fontSemi
            font.weight: Font.DemiBold
            font.pixelSize: panel.big ? 38 : panel.illustrated ? 32 : panel.view.sheetTitlePx
        }
        Repeater {
            model: panel.pages.length
            delegate: Item {
                property var p: panel.pages[index] || ({})
                property bool f: panel.side && index === panel.cat
                x: panel.pad
                visible: index >= panel.catFirst && index < panel.catFirst + panel.catFit
                y: panel.catTop + (index - panel.catFirst) * panel.catStep
                width: panel.sideW - panel.pad - panel.pad / 2
                height: panel.catH
                RectangularGlow { // focused, it lifts
                    visible: parent.f
                    x: 0; y: 8; width: parent.width; height: parent.height
                    glowRadius: 18; spread: 0.1; cornerRadius: height / 2 + glowRadius
                    color: "black"
                    opacity: 0.4
                }
                Rectangle { // focused: white; the page on show, while the focus is in it: a tint
                    anchors.fill: parent
                    radius: height / 2
                    color: parent.f ? panel.view.white : panel.view.contrast ? "#34445d" : "white"
                    border.width: !parent.f && panel.view.contrast ? 2 : 0
                    border.color: "#deefff"
                    opacity: parent.f ? 1 : index !== panel.cat ? 0 : panel.view.contrast ? 1 : 0.15
                }
                FocusRing { visible: panel.view.strong && parent.f; corner: parent.height / 2; spread: 6 }
                Image {
                    id: catGlyph
                    x: 24
                    anchors.verticalCenter: parent.verticalCenter
                    width: panel.big ? 38 : 34; height: width
                    source: "glyphs/" + (parent.p.icon || "settings") + ".png"
                    smooth: true; mipmap: true; visible: false
                }
                Tint {
                    anchors.fill: catGlyph
                    src: catGlyph
                    color: parent.f ? panel.view.ink : "white"
                    opacity: parent.f ? 1 : (panel.view.contrast || panel.illustrated ? 1 : panel.view.textStatic / 255)
                }
                Text {
                    x: catGlyph.x + catGlyph.width + 18
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, parent.width - x - 24) // (in its pill, as Home+'s: settings.c)
                    elide: Text.ElideRight
                    text: parent.p.name || ""
                    color: parent.f ? panel.view.ink : "white"
                    opacity: parent.f ? 1 : (panel.view.contrast || panel.illustrated ? 1 : panel.view.textStatic / 255)
                    font.family: panel.view.fontMedium
                    font.weight: Font.Medium
                    font.pixelSize: panel.sectionPx
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: panel.view.pointerEnabled && panel.view.listKind === 4 && !panel.view.sheet && !panel.view.closing
                    onPositionChanged: if (panel.view.pointerMoved(parent, mouse.x, mouse.y) && (!panel.side || panel.cat !== index)) panel.showPage(index)
                    onClicked: { panel.showPage(index); panel.view.ok(); }
                }
            }
        }
        Rectangle {
            visible: panel.pages.length > panel.catFit
            x: panel.sideW - 14
            y: panel.catTop + (panel.catFit * panel.catStep - height) * panel.catFirst / Math.max(1, panel.pages.length - panel.catFit)
            width: 6
            height: (panel.catFit * panel.catStep) * panel.catFit / Math.max(1, panel.pages.length)
            radius: width / 2
            color: panel.view.contrast ? "white" : "#70ffffff"
        }
        Rectangle { x: panel.sideW; y: panel.pad; width: 2; height: parent.height - 2 * panel.pad; color: Qt.rgba(1, 1, 1, 26 / 255) }

        // ---- the page on show: its name, a line on it, its words, its rows, and what the keys do

        Text {
            id: pageName
            x: pane.x
            y: panel.pad
            width: Math.min(pane.width, 900)
            elide: Text.ElideRight
            text: panel.page.name
            color: "white"
            opacity: (panel.view.contrast || panel.illustrated ? 1 : panel.view.textStatic / 255)
            font.family: panel.view.fontSemi
            font.weight: Font.DemiBold
            font.pixelSize: panel.extra ? 60 : panel.big ? 54 : panel.illustrated ? 45 : panel.splitTitlePx
        }
        Text {
            id: pageAbout
            x: pane.x
            y: pageName.y + pageName.height + 8
            width: Math.min(pane.width, 1000)
            elide: Text.ElideRight
            wrapMode: panel.big ? Text.WordWrap : Text.NoWrap
            maximumLineCount: panel.big ? 2 : 1
            text: panel.page.about
            color: "white"
            opacity: (panel.view.contrast ? 1 : panel.illustrated ? 0.9 : panel.view.textSecondary / 255)
            font.family: panel.view.fontMedium
            font.weight: Font.Medium
            font.pixelSize: panel.subPx
        }
        Column {
            id: body
            x: pane.x
            y: pageAbout.y + pageAbout.height + 28
            spacing: 6
            visible: !!panel.page.body
            Repeater {
                model: panel.page.body ? panel.page.body.split("\n") : []
                Text {
                    width: Math.min(pane.width, 900) // (as Home+ wraps it: sheet_body())
                    wrapMode: Text.Wrap
                    text: modelData
                    color: "white"
                    opacity: (panel.view.contrast ? 1 : panel.illustrated ? 0.9 : panel.view.textSecondary / 255)
                    font.family: panel.view.fontMedium
                    font.weight: Font.Medium
                    font.pixelSize: panel.view.sheetBodyPx + 3 * panel.view.large
                }
            }
        }
        Item {
            id: pane
            x: panel.sideW + panel.pad
            y: panel.listTop
            width: parent.width - panel.pad - x
            height: Math.max(0, panel.shown * panel.step - panel.rowGap + panel.offset(panel.shown))

            Repeater {
                id: rowRepeater
                model: panel.rows.length
                delegate: Item {
                    id: rowItem
                    property var r: panel.rows[index] || ({})
                    property bool f: !panel.side && index === panel.index
                    property bool stepper: r.kind === "step" && !!r.value
                    property bool chevron: r.kind === "home" || r.kind === "app"
                    property real ry: (index - panel.scroll) * panel.step + panel.offset(index)
                    // rows sliding out of the list fade out; the rows at its edges dim while more lie beyond them
                    // (not the row in focus: with four rows or fewer on show it can be the one at an edge)
                    property real out: Math.max(-ry, ry + height - pane.height)
                    property real above: Math.max(0, Math.min(1, panel.scroll))
                    property real below: Math.max(0, Math.min(1, panel.rows.length - panel.shown - panel.scroll))
                    property real fromTop: Math.max(0, Math.min(1, ry / panel.step))
                    property real fromBottom: Math.max(0, Math.min(1, (pane.height - ry - height) / panel.step))
                    property real k: Math.max(0, 1 - Math.max(out, 0) / (height * 0.6)) * (f || panel.view.contrast ? 1 : (1 - 0.55 * above * (1 - fromTop)) * (1 - 0.55 * below * (1 - fromBottom)))
                    property color labelColor: r.destructive ? (f ? panel.view.redOnWhite : panel.view.red) : f ? panel.view.ink : "white"
                    property real labelOpacity: f ? 1 : (panel.view.contrast || panel.illustrated ? 1 : panel.view.textStatic / 255)
                    // where what's on its right begins (a tick, the colours, its value and arrows): its name and the line
                    // under it end 24 px before that, as Home+'s (settings.c: row_room)
                    property real ends: checkMark.visible ? checkMark.x
                        : r.kind === "tint" && r.colours && r.colours.length ? width - 36 - panel.swatchD - (r.colours.length - 1) * panel.swatchPitch - 6
                        : backArrow.visible ? backArrow.x : value.visible ? value.x : forward.visible ? forward.x : width - 36

                    y: ry
                    width: pane.width
                    height: panel.compact && !index ? (panel.remote ? 96 : 92) : panel.rowH
                    opacity: k
                    visible: k > 0
                    Rectangle {
                        visible: panel.divider(index) > 0
                        x: 12; width: parent.width - 24
                        y: -(panel.divider(index) + panel.rowGap) / 2 - 1
                        height: 2
                        color: "#30ffffff"
                    }

                    RectangularGlow { // focused, it lifts
                        visible: rowItem.f
                        x: 0; y: 8; width: parent.width; height: parent.height
                        glowRadius: 18; spread: 0.1; cornerRadius: 28 + glowRadius
                        color: "black"
                        opacity: 0.4
                    }
                    FocusRing { visible: panel.view.strong && rowItem.f }
                    Rectangle { anchors.fill: parent; radius: 28; color: panel.view.white; visible: rowItem.f }
                    Rectangle { // not focused: dark under the glass, so its label reads over anything bright
                        anchors.fill: parent
                        radius: 28
                        color: panel.view.contrast ? "#222937" : Qt.rgba(12 / 255, 12 / 255, 16 / 255, 95 / 255)
                        visible: !rowItem.f
                        Rectangle { anchors.fill: parent; visible: !panel.view.contrast; radius: 28; color: Qt.rgba(1, 1, 1, 18 / 255) }
                    }
                    Image {
                        id: rowGlyph
                        x: 32
                        anchors.verticalCenter: parent.verticalCenter
                        width: panel.big ? 42 : 36; height: width
                        source: rowItem.r.icon ? "glyphs/" + rowItem.r.icon + ".png" : ""
                        smooth: true; mipmap: true; visible: false
                    }
                    Tint {
                        visible: !!rowItem.r.icon
                        anchors.fill: rowGlyph
                        src: rowGlyph
                        color: rowItem.labelColor
                        opacity: rowItem.labelOpacity
                    }
                    Text {
                        id: label
                        x: rowItem.r.icon ? rowGlyph.x + rowGlyph.width + 20 : 36
                        y: (rowItem.height - height - (desc.visible ? desc.height + 2 : 0)) / 2
                        width: Math.max(0, rowItem.ends - 24 - x)
                        elide: Text.ElideRight
                        text: rowItem.r.label || ""
                        color: rowItem.labelColor
                        opacity: rowItem.labelOpacity
                        font.family: panel.big ? panel.view.fontSemi : panel.view.fontMedium
                        font.weight: panel.big ? Font.DemiBold : Font.Medium
                        font.pixelSize: panel.mainPx
                    }
                    Text {
                        id: desc
                        x: label.x
                        y: label.y + label.height + 2
                        width: Math.max(0, Math.min(760, rowItem.ends - 24 - x))
                        elide: Text.ElideRight
                        visible: !!rowItem.r.desc && !panel.extra
                        text: rowItem.r.desc || ""
                        color: rowItem.f ? "#58585e" : "white"
                        opacity: rowItem.f ? 1 : (panel.view.contrast ? 1 : panel.illustrated ? 0.9 : panel.view.textSecondary / 255)
                        font.family: panel.view.fontMedium
                        font.weight: Font.Medium
                        font.pixelSize: panel.splitDescPx + 3 * panel.view.large
                    }
                    Text { // the choice that's on: a tick, in its label's colour
                        id: checkMark
                        visible: !!rowItem.r.on && rowItem.r.kind === "check"
                        anchors.right: parent.right
                        anchors.rightMargin: 36
                        anchors.verticalCenter: parent.verticalCenter
                        text: "✓"
                        color: rowItem.labelColor
                        opacity: rowItem.labelOpacity
                        font.family: panel.view.fontMedium
                        font.weight: Font.Medium
                        font.pixelSize: panel.extra ? 40 : panel.big ? 36 : panel.view.sheetButtonPx
                    }
                    Repeater { // the colours, the one that's on ringed in the label's colour
                        model: rowItem.r.kind === "tint" && rowItem.r.colours ? rowItem.r.colours.length : 0
                        delegate: Rectangle {
                            x: rowItem.width - 36 - panel.swatchD - ((rowItem.r.colours ? rowItem.r.colours.length : 0) - 1 - index) * panel.swatchPitch
                            anchors.verticalCenter: parent.verticalCenter
                            width: panel.swatchD
                            height: width
                            radius: width / 2
                            color: (rowItem.r.colours && rowItem.r.colours[index]) || "transparent"
                            Rectangle {
                                visible: index === rowItem.r.on
                                anchors.centerIn: parent
                                width: parent.width + 12
                                height: width
                                radius: width / 2
                                color: "transparent"
                                border.width: 2.5
                                border.color: rowItem.labelColor
                            }
                        }
                    }
                    Text { // ‹ value ›: Left and Right change it; › alone: OK goes somewhere
                        id: forward
                        visible: rowItem.stepper || rowItem.chevron
                        anchors.right: parent.right
                        anchors.rightMargin: 36
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.verticalCenterOffset: -2
                        text: "›"
                        color: rowItem.f ? panel.illustrated ? "#454652" : "#78787e" : "white"
                        opacity: rowItem.f ? 1 : (panel.view.contrast ? 1 : panel.illustrated ? 0.9 : panel.view.textTertiary / 255)
                        font.family: panel.view.fontSemi
                        font.weight: Font.DemiBold
                        font.pixelSize: panel.big ? 48 : panel.illustrated ? 42 : 34
                    }
                    Text {
                        id: value
                        visible: !!rowItem.r.value
                        anchors.right: forward.visible ? forward.left : parent.right
                        anchors.rightMargin: rowItem.stepper ? 16 : rowItem.chevron ? 14 : 36
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, panel.big ? 425 : 380)
                        elide: Text.ElideRight
                        text: rowItem.r.value || ""
                        color: rowItem.f ? "#58585e" : "white"
                        opacity: rowItem.f ? 1 : (panel.view.contrast ? 1 : panel.illustrated ? 0.9 : panel.view.textTertiary / 255)
                        font.family: panel.view.fontMedium
                        font.weight: Font.Medium
                        font.pixelSize: panel.extra ? 40 : panel.big ? 36 : panel.view.sheetButtonPx
                    }
                    Text {
                        id: backArrow
                        visible: rowItem.stepper
                        anchors.right: value.left
                        anchors.rightMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.verticalCenterOffset: -2
                        text: "‹"
                        color: forward.color
                        opacity: forward.opacity
                        font: forward.font
                    }
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: panel.view.pointerEnabled && panel.view.listKind === 4 && rowItem.k > 0.4 && !panel.view.sheet && !panel.view.closing
                        onPositionChanged: {
                            if (!panel.view.pointerMoved(parent, mouse.x, mouse.y)) return;
                            panel.side = false;
                            panel.index = index;
                            panel.keep();
                        }
                        onClicked: { panel.side = false; panel.index = index; panel.view.ok(); }
                    }
                }
            }
        }
        Rectangle {
            visible: panel.shown < panel.rows.length
            x: pane.x + pane.width + 16
            y: pane.y + (pane.height - height) * panel.scroll / Math.max(1, panel.rows.length - panel.shown)
            width: 7
            height: pane.height * panel.shown / Math.max(1, panel.rows.length)
            radius: width / 2
            color: panel.view.contrast ? "white" : "#70ffffff"
        }
        Text {
            id: hintText
            x: pane.x
            y: parent.height - panel.pad - height
            width: pane.width
            elide: Text.ElideRight
            visible: !!panel.problem || (!panel.view.cc.hideHints && !keyHints.visible)
            height: Math.max(implicitHeight, keyHints.visible ? keyHints.height : 0)
            text: panel.problem || panel.hint
            color: "white"
            opacity: panel.view.contrast ? 1 : (panel.problem ? panel.view.textStatic : panel.view.textTertiary) / 255
            font.family: panel.view.fontMedium
            font.weight: Font.Medium
            font.pixelSize: panel.splitHintPx + 4 * panel.view.large
        }
        Row {
            id: keyHints
            x: pane.x
            y: parent.height - panel.pad - height
            visible: panel.illustrated && !panel.side && !panel.problem && !panel.view.cc.hideHints
            spacing: 12
            Rectangle {
                height: panel.big ? 43 : 36
                radius: 11
                width: okLabel.implicitWidth + 20
                color: "transparent"
                border.width: 2
                border.color: panel.view.contrast ? "white" : "#aaffffff"
                Text {
                    id: okLabel
                    anchors.centerIn: parent
                    font.family: panel.view.fontSemi
                    font.weight: Font.DemiBold
                    font.pixelSize: panel.big ? 26 : 22
                    color: "white"
                    text: panel.view.tr("OK")
                }
            }
            Text {
                id: keyAction
                opacity: panel.view.solid ? 1 : panel.view.hintAlpha / 255
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, pane.width * 0.4)
                elide: Text.ElideRight
                font.family: panel.view.fontMedium
                font.weight: Font.Medium
                font.pixelSize: panel.big ? 30 : 25
                color: "white"
                text: panel.row.kind === "home" ? panel.view.tr("Open Home+") : panel.view.tr("Choose")
            }
            Item { width: 10; height: 1 }
            Image {
                anchors.verticalCenter: parent.verticalCenter
                width: panel.big ? 32 : 27; height: width
                source: "glyphs/back.png"
                smooth: true; mipmap: true
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, pane.width * 0.38)
                elide: Text.ElideRight
                font: keyAction.font
                opacity: keyAction.opacity
                color: "white"
                text: panel.view.tr("Back")
            }
        }
    }
}
