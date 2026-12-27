import QtQuick 2.4
import QtGraphicalEffects 1.0

// The Control Center over other apps (opened by ControlCenter.qml): the controls the owner placed,
// on Home+'s four-unit grid under its clock, drawn as Home+ draws them (cc.c: draw_control_center;
// draw.c: draw_clock; the same sizes), with tvOS 26's states: what's on has a cyan glyph, a switch that's
// off sits on a pale disc. The glass is the video behind it, blurred (Glass.qml). It slides in from the
// screen's right edge, and back out.
// Editing works as Home+'s: hold OK for Edit Controls; then OK picks one up and puts it down,
// holding OK gives its sizes and Remove, the + slot adds one, Reset starts over.
// Settings and Recents open here too, over what's playing, in panels of their own (SettingsPanel.qml,
// RecentsStrip.qml), each made the first time it's wanted.
FocusScope {
    id: view
    anchors.fill: parent

    property var cc: ({})   // the service's Control Center state (service/src/control.c: control_state())
    property var host       // ControlCenter.qml: call()

    // Home+'s texts are looked up by their English, as the launcher's are (lang.c): tr("Settings") is that
    // text in the language in use. This panel can't read a language's file, so the service sends its own
    // texts' translations when it opens it (words; none in English). A name fills a text's "%s", wherever a
    // translation has it: one may say "%1$s" twice, as the launcher's and the service's may.
    property var words: ({})
    function tr(english, name) {
        var text = words[english];
        if (typeof text !== "string") text = english;
        return name === undefined ? text : text.replace(/%%|%(?:1\$)?s/g, function (m) { return m === "%%" ? "%" : name; });
    }
    // The time as Home+ writes it (draw.c: update_clock), with its own AM and PM: Qt's are the TV's language's
    function clockText() {
        var d = new Date(), h = d.getHours(), m = d.getMinutes(), mm = (m < 10 ? "0" : "") + m;
        if (cc.clock24) return (h < 10 ? "0" : "") + h + ":" + mm;
        return (h % 12 || 12) + ":" + mm + " " + tr(h < 12 ? "AM" : "PM");
    }
    signal closed()

    // Home+'s grid and clock (home.h: CC_U, CC_G, RIGHT, TOP_Y, BAR; cc.c: cc_grid_x/y)
    readonly property int unit: 91
    readonly property int gap: 20
    readonly property int rightEdge: 1872
    readonly property int gridX: rightEdge - 4 * unit - 3 * gap
    readonly property int gridY: (large ? 34 + 68 : 52 + 56) + 26
    readonly property int gridW: 4 * unit + 3 * gap
    readonly property int gridRows: 7         // home.h: CC_ROWS
    readonly property color cyan: "#10e8f4"   // tvOS 26's colour for what's on
    readonly property color teal: "#0089ad"   // the same, on a focused (white) control
    readonly property color ink: "#1c1c1e"    // a focused control's glyph and text
    readonly property color white: "#f5f5f7"  // a focused control
    readonly property color red: "#ff5a50"    // what can't be undone: its label on glass (home.h: RED_ON_GLASS),
    readonly property color redOnWhite: "#d72828" // and on a focused (white) button (RED_ON_WHITE)

    // Home+'s lists, sheets and hints (home.h: CC_LIST_*, CC_DETAIL_PX; SHEET_*, PAD; HINT_PX)
    readonly property int listRowH: 56
    readonly property int listGap: 6
    readonly property int listHead: 66
    readonly property int listPx: 24
    readonly property int detailPx: 18
    readonly property int sheetW: 720
    readonly property int sheetPad: 40
    readonly property color sheetVeil: Qt.rgba(16 / 255, 16 / 255, 20 / 255, 0.35) // sheets are darker
    // a button's or a row's place on the glass, out of focus: dark (12, 12, 16 at 95 / 255), so its label reads over
    // anything bright, under white at 18 / 255: the two as one colour
    readonly property color plate: Qt.rgba(0.2084, 0.2084, 0.2215, 0.4168)
    readonly property int sheetBtn: 80
    readonly property int sheetGap: 16
    readonly property int sheetTitlePx: 30
    readonly property int sheetBodyPx: 26
    readonly property int sheetButtonPx: 31
    readonly property int hintPx: 26
    // text not on white, of 255 (home.h: TEXT_STATIC, TEXT_SECONDARY, TEXT_TERTIARY): what stays on
    // screen; values, details, sheets' words, hints; group names
    readonly property int textStatic: 218
    readonly property int textSecondary: 179
    readonly property int textTertiary: 140
    readonly property int hintAlpha: 214
    // how long things take (Home+ moves on springs; these are their nearest steps): a press, a frame
    // crossfading; focus, fades, moves, lists, sheets; the panel going out; the panel coming in
    readonly property int quick: 90
    readonly property int standard: 220
    readonly property int slow: 320
    readonly property int settle: 450

    readonly property bool still: !!cc.reduceMotion      // Settings -> Accessibility: Reduce Motion
    readonly property bool contrast: !!cc.highContrast
    readonly property bool strong: !!cc.strongFocus
    readonly property bool solid: !!cc.reduceTransparency || contrast
    readonly property int large: cc.largeText === 1 || cc.largeText === 2 ? cc.largeText : 0
    readonly property int pressMs: cc.holdMs === 450 || cc.holdMs === 1000 ? cc.holdMs : 650
    readonly property bool pointerEnabled: !cc.pointerOff

    property int focusIndex: 0     // a control (0..n-1); while editing, the + slot (n) and Reset (n + 1)
    property int listKind: 0       // in the Control Center's place: 1 picture modes, 2 inputs, 3 the gallery, 4 Settings, 5 Recents
    property int lastListKind: 1   // 1 or 2, kept while the list fades out (cc_list.c: list_kind)
    property bool listOnly: false  // opened by the Input key on the inputs alone: Back closes it (cc.c: list_only)
    property int listIndex: 0
    property var listItems: []
    property bool closing: false
    property bool opening: true    // its first second: controls are put in place, not moved there; ones placed later pop in
    property string problem: ""    // a control that didn't work, or one with no room, says why under the grid

    // Opening, the panel comes in from past the screen's right edge, each row a moment after the one above;
    // closing, it goes back out there, the bottom row first; with Reduce Motion it fades in and out where it
    // is (cc.c: cc_in, cc_slide, cc_fade). shown: how far in it is; rowIn(r): row r (the clock is the top
    // one's, the hints and Reset under the grid the one after the last), which sets off a little after the
    // one above and gets there with it
    property real shown: 0
    function rowIn(r) {
        var lag = 0.03 * Math.max(0, r);
        return Math.max(0, Math.min(1, (shown - lag) / (1 - lag)));
    }
    function slideX(p, left) { return still ? 0 : (1 - p) * (width + 40 - left); } // right of its place
    function fadeIn(p) { // coming in from off the screen, it's all there by half way
        if (still) return p;
        var t = Math.max(0, Math.min(1, p * 2));
        return t * t * (3 - 2 * t);
    }
    NumberAnimation { id: showIn; target: view; property: "shown"; to: 1; duration: view.still ? view.standard : view.settle; easing.type: Easing.OutCubic }
    NumberAnimation { id: showOut; target: view; property: "shown"; to: 0; duration: view.still ? view.standard : view.slow; easing.type: Easing.OutCubic }

    // editing (cc.c: cc_edit_ok, cc_move_picked, cc_long_press)
    property bool editing: false
    property int picked: -1        // the control being moved
    property int plusCol: -1       // the + slot: the first free unit after the last control
    property int plusRow: -1
    property int rows: 0           // the rows in use (with the + slot while editing)
    property real wobble: 0        // seconds, while editing
    property int edits: 0          // local changes to the layout: an answer to an older request doesn't undo them

    // a sheet over it, as Home+'s: {title, body, items: [{label, act, arg, destructive, check}]}
    property var sheet: null
    property int sheetIndex: 0
    onSheetChanged: if (sheet) sheetBox.lastSheet = sheet

    FontLoader { id: medium; source: "../assets/fonts/Inter-Medium.ttf" }
    FontLoader { id: semi; source: "../assets/fonts/Inter-SemiBold.ttf" }
    readonly property string fontMedium: medium.name // (for the panels of their own)
    readonly property string fontSemi: semi.name

    // ---- the picture behind, for the glass: the service's frames of the video while this is open
    // (see the service: up to ten a second, and only a picture that changed), loaded in
    // turn into two small images (96x54, exact 1/20th of 1080p), blurred hard so the glass carries
    // the video's colours rather than its detail, the newer faded in over the older. The service
    // answers an ask for the next frame when it's taken, so each shows at once, and only new ones
    // load. No frame (none yet, or the video can't be captured): the glass is clear over what's there.
    readonly property int frameW: 96
    readonly property int frameH: 54
    property real fade: 0          // 0: frame A on show, 1: frame B
    property int frameN: 0         // the service's number for the picture on show (or none)
    property bool hasFrame: false
    property bool frameDue: false  // a new one came while the last had just started fading in
    property var asking: ({ on: true }) // off once it closes: an answer that comes later is let be
    Component.onDestruction: asking.on = false
    function askFrame() {
        if (closing || solid || !cc.frame || asking.waiting) return;
        var a = asking;
        a.waiting = true;
        host.call("overlay", { event: "frame", after: frameN }, function (r) {
            a.waiting = false;
            if (!a.on || closing || solid) return;
            if (r.n === undefined) { askAgain.start(); return; } // (no answer: in a moment)
            if (r.n !== frameN) {
                frameN = r.n;
                if (r.picture) loadFrame(); else hasFrame = false;
            }
            askFrame();
        });
    }
    Timer { id: askAgain; interval: 500; onTriggered: view.askFrame() }
    onSolidChanged: askFrame() // (Reduce Transparency turned off in Settings)
    function loadFrame() {
        if (closing || solid || !cc.frame) return;
        if (fadeTo.running) {
            if (Math.abs(fade - fadeTo.to) >= 0.35) { frameDue = true; return; }
            frameDue = false;
            fadeTo.stop();
            fade = fadeTo.to;
        } else {
            frameDue = false;
        }
        (fade < 0.5 ? frameB : frameA).source = cc.frame + "?n=" + frameN;
    }
    Image {
        id: frameA
        visible: false; width: view.frameW; height: view.frameH; sourceSize: Qt.size(view.frameW, view.frameH); cache: false; asynchronous: false
        onStatusChanged: if (status === Image.Ready) view.show(0); else if (status === Image.Error && frameB.status !== Image.Ready) view.hasFrame = false
    }
    Image {
        id: frameB
        visible: false; width: view.frameW; height: view.frameH; sourceSize: Qt.size(view.frameW, view.frameH); cache: false; asynchronous: false
        onStatusChanged: if (status === Image.Ready) view.show(1); else if (status === Image.Error && frameA.status !== Image.Ready) view.hasFrame = false
    }
    NumberAnimation { id: fadeTo; target: view; property: "fade"; duration: view.still ? 0 : 65; easing.type: Easing.OutQuad
        onStopped: if (view.frameDue && !view.closing && !view.solid) view.loadFrame() }
    function show(which) { // the first frame at once; then each fades in
        if (closing || solid) return;
        if (!hasFrame || still) fade = which;
        else { fadeTo.to = which; fadeTo.restart(); }
        hasFrame = true;
    }
    FastBlur { id: blurA; width: view.frameW; height: view.frameH; source: frameA; radius: 20; visible: false }
    FastBlur { id: blurB; width: view.frameW; height: view.frameH; source: frameB; radius: 20; visible: false }
    ShaderEffectSource { id: glassA; sourceItem: blurA; width: view.frameW; height: view.frameH; visible: false; smooth: true }
    ShaderEffectSource { id: glassB; sourceItem: blurB; width: view.frameW; height: view.frameH; visible: false; smooth: true }
    readonly property Item pictureA: glassA // (for the panels of their own)
    readonly property Item pictureB: glassB

    // frames a second, for tuning (cc.debugFps): a running animation changes its value once a frame
    property int fps: 0
    property int frames: 0
    property real phase: 0
    onPhaseChanged: frames++
    NumberAnimation on phase { running: !!view.cc.debugFps; from: 0; to: 1; duration: 1000; loops: Animation.Infinite }
    Timer { interval: 1000; running: !!view.cc.debugFps; repeat: true; onTriggered: { view.fps = view.frames; view.frames = 0; } }
    property int lastKey: 0
    Text { visible: !!view.cc.debugFps; x: 60; y: 60; color: "#7CFC00"; font.pixelSize: 40; text: view.fps + " fps  ·  key " + view.lastKey.toString(16) + "  ·  sounds " + (view.sounds ? (view.sounds.ready ? "ready" : "loading") : "none"); z: 100 }

    ListModel { id: tiles }

    // ---- the state

    // what a tile shows: a control that's on (`on` true) has a cyan glyph; a switch that's off, a disc
    function tileOf(c) {
        return {
            cid: c.id, size: c.size || "small", kind: c.kind || "", icon: c.icon || "controls", title: c.title || "",
            name: c.name || c.title || "", // the whole name (the tile's may be short): its options' title
            value: c.value || "", active: c.on === true, disc: c.kind === "switch" && c.on === false && c.available !== false,
            available: c.available !== false
        };
    }

    // the service's answer: in place when it's the same controls (only their values change)
    function load(state) {
        var list = state.controls || [], same = list.length === tiles.count, i;
        for (i = 0; same && i < list.length; i++) same = tiles.get(i).cid === list[i].id && tiles.get(i).size === list[i].size;
        if (same) {
            for (i = 0; i < list.length; i++) tiles.set(i, tileOf(list[i]));
        } else {
            tiles.clear();
            for (i = 0; i < list.length; i++) {
                var o = tileOf(list[i]);
                o.col = -1; o.row = -1; o.w = 1; o.h = 1;
                tiles.append(o);
            }
        }
        relayout();
        if (focusIndex >= focusCount() || (tiles.count && !rectOf(focusIndex))) focusIndex = 0;
    }

    // Places the controls in order on the four-unit grid, each in the first space it fits; the +
    // slot takes the first free unit after the last of them (cc.c: cc_pack). Row -1: no room.
    function relayout() {
        var used = [], last = -1, i, y, x, yy, xx;
        for (y = 0; y < gridRows; y++) used.push([0, 0, 0, 0]);
        for (i = 0; i < tiles.count; i++) {
            var t = tiles.get(i), w = t.size === "small" ? 1 : 2, h = t.size === "large" ? 2 : 1, row = -1, col = -1;
            for (y = 0; y + h <= gridRows && row < 0; y++) {
                for (x = 0; x + w <= 4 && row < 0; x++) {
                    var fits = true;
                    for (yy = y; yy < y + h; yy++)
                        for (xx = x; xx < x + w; xx++) if (used[yy][xx]) fits = false;
                    if (!fits) continue;
                    for (yy = y; yy < y + h; yy++)
                        for (xx = x; xx < x + w; xx++) used[yy][xx] = 1;
                    row = y;
                    col = x;
                    if (y * 4 + x > last) last = y * 4 + x;
                }
            }
            tiles.set(i, { col: col, row: row, w: w, h: h });
        }
        plusRow = plusCol = -1;
        for (var u = last + 1; u < gridRows * 4; u++) {
            if (!used[Math.floor(u / 4)][u % 4]) {
                plusRow = Math.floor(u / 4);
                plusCol = u % 4;
                break;
            }
        }
        var n = 0;
        for (i = 0; i < tiles.count; i++) if (tiles.get(i).row >= 0 && tiles.get(i).row + tiles.get(i).h > n) n = tiles.get(i).row + tiles.get(i).h;
        if (editing && plusRow + 1 > n) n = plusRow + 1;
        rows = n;
    }

    function focusCount() { return tiles.count + (editing ? 2 : 0); }

    // where focusable thing i is (cc.c: cc_rect): a control, the + slot, Reset
    function rectOf(i) {
        var n = tiles.count;
        if (i >= 0 && i < n) {
            var t = tiles.get(i);
            if (t.row < 0) return null;
            return { x: gridX + t.col * (unit + gap), y: gridY + t.row * (unit + gap),
                     w: t.w * unit + (t.w - 1) * gap, h: t.h * unit + (t.h - 1) * gap };
        }
        if (i === n && editing && plusRow >= 0) return { x: gridX + plusCol * (unit + gap), y: gridY + plusRow * (unit + gap), w: unit, h: unit };
        if (i === n + 1 && editing) return { x: gridX, y: gridY + rows * (unit + gap) + 44, w: gridW, h: 64 };
        return null;
    }

    function catalogEntry(id) {
        var cat = cc.catalog || [];
        for (var i = 0; i < cat.length; i++) if (cat[i].id === id) return cat[i];
        return null;
    }

    // Home+'s focus sounds, unless they're off in its Settings (Sounds.qml)
    property var sounds: null
    onFocusIndexChanged: { if (sounds) sounds.tick(); problem = ""; } // what went wrong goes with the focus
    onListIndexChanged: if (sounds) sounds.tick()
    onSheetIndexChanged: if (sounds) sounds.tick()

    function tick(large) { if (sounds) sounds.tick(large); }
    function soundsOn(on) {
        if (on && !sounds) {
            var sc = Qt.createComponent("Sounds.qml");
            if (sc.status === Component.Ready) sounds = sc.createObject(view);
            else if (sc.status === Component.Error && host && host.reportError) host.reportError("Sounds.qml: " + sc.errorString().trim());
        } else if (!on && sounds) {
            sounds.destroy();
            sounds = null;
        }
    }

    // what changing a setting in Settings changes here too; p: the service's prefs, frame: where its
    // frames are, which it may have only now (Reduce Transparency turned off)
    function copyPrefs(dest, p) {
        var keys = ["clock24", "sounds", "reduceMotion", "reduceTransparency", "largeText", "highContrast", "strongFocus",
                    "showNames", "columns", "shelfTurns", "accessibilityPreset",
                    "holdMs", "slowRepeat", "pointerOff", "pointerSpeed", "hideHints", "spoken"];
        for (var i = 0; i < keys.length; i++) dest[keys[i]] = p[keys[i]];
    }
    function follow(p, frame) {
        var c = {};
        for (var k in cc) c[k] = cc[k];
        copyPrefs(c, p);
        if (frame) c.frame = frame;
        cc = c;
        time.text = clockText();
        soundsOn(p.sounds !== false);
    }

    // Announce only the item the user settles on. In particular this skips intermediate
    // mentions when focus moves through a list, or when one panel replaces another.
    readonly property string announcement: cc.spoken === true && !closing ? focusedText() : ""
    function focusedText() {
        if (sheet) return sheet.title + ". " + ((sheet.items[sheetIndex] || {}).label || "");
        if (listKind === 4 && settings) return settings.focusedText;
        if (listKind === 5 && recents) return recents.focusedText;
        if (listKind === 3) return gallery[listIndex] ? gallery[listIndex].entry.title : "";
        if (listKind) {
            var item = listItems[listIndex];
            return item ? item.label + (item.detail ? ". " + item.detail : "") : "";
        }
        if (problem) return problem;
        if (focusIndex >= tiles.count) return !editing ? "" : focusIndex === tiles.count ? tr("Add a Control") : tr("Reset");
        var tile = tiles.get(focusIndex);
        return tile.name + (tile.value ? ". " + tile.value : "");
    }
    onAnnouncementChanged: if (announcement) announce.restart()
    Timer {
        id: announce
        interval: 150
        onTriggered: if (view.announcement) view.host.call("speak", { text: view.announcement.slice(0, 512) })
    }

    Component.onCompleted: {
        load(cc);
        var net = find("network"); // nearest the clock, and harmless (unlike Power Off)
        if (net >= 0 && rectOf(net)) focusIndex = net;
        if (listOnly) openList(2);
        idle.restart();
        settled.start();
        showIn.start();
        askFrame();
    }
    Timer { id: settled; interval: 1200; onTriggered: view.opening = false }
    Timer { interval: 60; running: true; onTriggered: if (!view.closing) view.soundsOn(view.cc.sounds !== false) } // (after its first frames)

    function find(id) {
        for (var i = 0; i < tiles.count; i++) if (tiles.get(i).cid === id) return i;
        return -1;
    }
    function idAt(i) { return i >= 0 && i < tiles.count ? tiles.get(i).cid : ""; }

    // ---- what OK does (cc.c: cc_activate)

    property int runs: 0      // how many were asked of the TV
    property int answered: 0  // the newest of them answered
    property int looks: 0     // how many times its state was asked for after one

    // A new state, with what only the opening said; asked: `edits` as it was asked for (moved on since, it isn't shown)
    function take(state, asked) {
        if (!state.controls || asked !== edits || picked >= 0) return;
        state.frame = cc.frame;
        state.debugFps = cc.debugFps;
        copyPrefs(state, cc);
        cc = state;
        load(state);
        if (listKind === 1 || listKind === 2) relist();
    }

    // The TV's own state, a moment after it opened with the last one known: not once something was done
    function fresh(state) {
        if (!closing && !edits && !runs) take(state, 0);
    }

    // The change shows as soon as the TV has taken it (`quick`); what else changed with it comes in the state asked for
    // next (look()). Pressed again meanwhile, an older answer doesn't undo a newer one.
    function run(body, then) {
        problem = "";
        var asked = edits, turn = ++runs;
        body.quick = true;
        host.call("control", body, function (r) {
            if (closing) return;
            var refused = r.returnValue === false, late = turn < answered;
            if (refused) {
                problem = tr("The TV didn’t do that"); // as Home+ says it (the service's log has why)
                var t = grid.itemAt(focusIndex);
                if (t) t.shake();
            } else if (!late) {
                take(r, asked);
            }
            if (!late) answered = turn;
            if (then && !refused) then(r);
            if ((refused || late || r.quick) && answered === runs) look();
        });
    }

    // The TV's own state, once the last run is answered, and again if one before it is answered after that: a state read
    // in between may be from before its change, so of two asked for the later one counts (cc.c: cc_answered)
    function look() {
        var asked = edits, turn = runs, n = ++looks;
        host.call("control", { action: "state" }, function (s) {
            if (!closing && turn === runs && n === looks && s.returnValue !== false) take(s, asked);
        });
    }

    function overlay(params) {
        host.call("overlay", params);
    }

    function ok() {
        if (sounds) sounds.select();
        if (sheet) sheetOk();
        else if (menu()) menu().ok();
        else if (listKind === 3) galleryOk();
        else if (listKind) listOk();
        else if (editing) editOk();
        else activate(focusIndex);
    }

    function activate(i) {
        if (i < 0 || i >= tiles.count || closing) return;
        var t = tiles.get(i), item = grid.itemAt(i);
        if (!t.available) {
            if (item) item.shake();
            return;
        }
        switch (t.cid) {
        case "power": run({ action: "powerOff" }); close(); return;
        case "screenOff": run({ action: "screenOff" }); close(); return;
        case "pictureMode": openList(1); return;
        case "inputs": openList(2); return;
        case "network":
            overlay({ event: "open", target: t.cid });
            close();
            return;
        case "recents": openRecents(); return;
        case "accessibility": openSettings("accessibility"); return;
        case "settings": openSettings(""); return;
        }
        if (t.kind === "stepper" || t.kind === "switch") {
            var cid = t.cid, kind = t.kind;
            run({ action: "run", value: cid }, function () {
                var idx = find(cid), again = idx >= 0 ? grid.itemAt(idx) : null;
                if (again && kind === "stepper" && again.small) again.flash();
            });
        }
    }

    // ---- editing

    function editOk() {
        var n = tiles.count;
        if (picked >= 0) {
            picked = -1;
            save();
        } else if (focusIndex < n) {
            picked = focusIndex;
            edits++;
        } else if (focusIndex === n) {
            if (plusRow >= 0) openGallery();
        } else {
            openSheet(tr("Reset Control Center?"), tr("The controls go back to how they were at first."),
                      [{ label: tr("Reset"), act: "reset", destructive: true }, { label: tr("Cancel"), act: "cancel" }], 1);
        }
    }

    // holding OK: Edit Controls; while editing, the control's sizes and Remove
    function longPress() {
        if (sheet || listKind || picked >= 0 || closing) return;
        if (!editing) {
            openSheet(tr("Control Center"), "", [{ label: tr("Edit Controls"), act: "edit" }, { label: tr("Cancel"), act: "cancel" }], 0);
            return;
        }
        if (focusIndex >= tiles.count) return;
        var t = tiles.get(focusIndex), e = catalogEntry(t.cid), items = [];
        var names = { small: tr("Small"), wide: tr("Wide"), large: tr("Large") }, sizes = e ? e.sizes : [t.size];
        if (sizes.length > 1) // a choice of size only when there are two or more
            for (var k = 0; k < sizes.length; k++)
                items.push({ label: names[sizes[k]] || sizes[k], act: "size", arg: sizes[k], check: sizes[k] === t.size });
        if (!e || !e.pinned) items.push({ label: tr("Remove"), act: "remove", destructive: true }); // not Settings: the only way in
        if (!items.length) { // nothing to change about it (cc.c: cc_long_press)
            var item = grid.itemAt(focusIndex);
            if (item) item.shake();
            return;
        }
        items.push({ label: tr("Cancel"), act: "cancel" });
        openSheet(t.name, "", items, sizes.length > 1 ? 0 : items.length - 1, t.cid); // only Remove: Cancel has the focus
    }

    // the picked control moves through the order; up and down, to the control in that row nearest
    // its middle (cc.c: cc_move_picked)
    function movePicked(dx, dy) {
        var i = picked, to = i + dx;
        if (dy) {
            var c = tiles.get(i), row = dy > 0 ? c.row + c.h : c.row - 1, best = -1, bd = 1e9, cx = c.col + c.w / 2;
            for (var k = 0; k < tiles.count; k++) {
                var o = tiles.get(k);
                if (k === i || o.row < 0 || row < o.row || row >= o.row + o.h) continue;
                var d = Math.abs(o.col + o.w / 2 - cx);
                if (d < bd) { bd = d; best = k; }
            }
            if (best < 0 && dy > 0) best = tiles.count - 1; // below the last row: the end
            if (best < 0) return;
            to = best;
        }
        if (to < 0 || to >= tiles.count || to === i) return;
        tiles.move(i, to, 1);
        picked = focusIndex = to;
        edits++;
        relayout();
    }

    // saves the list as it is on screen (the service answers with the whole state)
    function save() {
        var list = [];
        for (var i = 0; i < tiles.count; i++) list.push({ id: tiles.get(i).cid, size: tiles.get(i).size });
        run({ action: "layout", controls: list });
    }

    // a control from the gallery, at the end in the first of its sizes that fits (cc.c: cc_add)
    function add(e) {
        if (!e || !e.sizes || !e.sizes.length) return;
        var had = placed();
        var o = tileOf({ id: e.id, size: e.sizes[0], kind: e.kind, icon: e.icon, title: e.title, name: e.name || e.title, available: true });
        o.col = -1; o.row = -1; o.w = 1; o.h = 1;
        tiles.append(o);
        listKind = 0;
        edits++;
        if (!fit(tiles.count - 1, e.sizes, had + 1)) {
            tiles.remove(tiles.count - 1, 1);
            relayout();
            problem = tr("No room for %s", e.title);
            return;
        }
        focusIndex = tiles.count - 1;
        save();
    }

    // the controls with a place on the grid
    function placed() {
        var k = 0;
        for (var i = 0; i < tiles.count; i++) if (tiles.get(i).row >= 0) k++;
        return k;
    }

    // gives control i the first of `sizes` that leaves `need` controls on the grid, it among them;
    // false (and as it was) if none does (cc.c: cc_fit)
    function fit(i, sizes, need) {
        var was = tiles.get(i).size;
        for (var k = 0; k < sizes.length; k++) {
            tiles.setProperty(i, "size", sizes[k]);
            relayout();
            if (tiles.get(i).row >= 0 && placed() >= need) return true;
        }
        tiles.setProperty(i, "size", was);
        relayout();
        return false;
    }

    // ---- sheets

    function openSheet(title, body, items, index, cid) {
        sheet = { title: title, body: body, items: items, cid: cid || "" }; // cid: the control it's about
        sheetIndex = index;
    }

    function sheetOk() {
        if (!sheet) return;
        var it = sheet.items[sheetIndex], at = sheet.cid ? find(sheet.cid) : focusIndex;
        sheet = null;
        if (!it) return;
        if (it.act === "edit") {
            editing = true;
            picked = -1;
            relayout();
        } else if (it.act === "size") {
            if (at < 0 || at >= tiles.count) return;
            edits++;
            if (!fit(at, [it.arg], placed())) { // it, or one after it, would leave the grid
                problem = tr("No room for it at that size");
                return;
            }
            save();
        } else if (it.act === "remove") {
            if (at < 0 || at >= tiles.count) return;
            edits++;
            tiles.remove(at, 1);
            relayout();
            if (focusIndex >= tiles.count) focusIndex = Math.max(0, tiles.count - 1);
            save();
        } else if (it.act === "reset") {
            run({ action: "reset" });
        } else if (it.act === "closeAll") {
            if (recents) recents.closeEverything();
        }
    }

    // ---- the lists (cc_list.c: cc_list_open, cc_list_ok)

    function openList(kind, keepIndex) {
        sheet = null;
        if (picked >= 0) { picked = -1; save(); }
        if (editing && (kind === 1 || kind === 2)) {
            editing = false;
            relayout();
            if (focusIndex >= tiles.count) focusIndex = Math.max(0, tiles.count - 1);
        }
        var items = [], i;
        if (kind === 1) {
            var p = cc.picture || {}, modes = p.modes || [];
            for (i = 0; i < modes.length; i++)
                items.push({ id: modes[i].id, label: modes[i].label, detail: "", ticked: modes[i].id === p.mode });
        } else {
            var inputs = cc.inputs || [];
            for (i = 0; i < inputs.length; i++) // named as Home+ names them: "Soundbar · PS5"
                items.push({ id: inputs[i].appId, label: inputs[i].device ? inputs[i].label + " · " + inputs[i].device : inputs[i].label,
                             detail: inputs[i].plugged ? "" : tr("Nothing Connected"), ticked: false });
        }
        if (JSON.stringify(items) !== JSON.stringify(listItems)) listItems = items; // (its rows are made anew)
        if (keepIndex) {
            listIndex = items.length ? Math.max(0, Math.min(listIndex, items.length - 1)) : 0;
        } else {
            listIndex = 0;
            for (i = 0; i < items.length; i++) if (items[i].ticked) listIndex = i;
        }
        lastListKind = kind;
        listKind = kind;
    }

    // the list on show as a new state has it, the focus on the same one
    function relist() {
        var was = (listItems[listIndex] || {}).id;
        openList(listKind, true);
        for (var i = 0; i < listItems.length; i++) if (listItems[i].id === was) listIndex = i;
    }

    function listOk() {
        var it = listItems[listIndex];
        if (!it) return;
        if (listKind === 1) {
            run({ action: "pictureMode", value: it.id }); // (its tick moves with the answer: take())
        } else {
            overlay({ event: "open", app: it.id });
            close();
        }
    }

    // ---- the gallery: what can be added, by group, as round buttons with their names under them;
    // wider than the grid, its right edge the grid's (cc_list.c: cc_gallery_build; GAL_W, GAL_PAD,
    // GAL_HEAD, GAL_GROUP, GAL_GROUP_TOP, GAL_BTN, GAL_ROW, GAL_NAME_PX, GAL_NAME_GAP)

    readonly property int galW: 680
    readonly property int galPad: 24
    readonly property int galHead: 66
    readonly property int galGroup: 52 // a group's name, near the top: room between it and its controls
    readonly property int galGroupTop: 6
    readonly property int galBtn: 72
    readonly property int galRow: 144
    readonly property int galNamePx: 20
    readonly property int galNameGap: 16 // between neighbours' names: a longer one takes two lines
    property var gallery: []        // [{entry, x, y}]
    property var galleryHeads: []   // [{text, y}]
    property int galleryH: 0

    function openGallery() {
        var cat = cc.catalog || [], placed = {}, groups = [], byGroup = {}, i;
        for (i = 0; i < tiles.count; i++) placed[tiles.get(i).cid] = true;
        for (i = 0; i < cat.length; i++) {
            var e = cat[i];
            if (!e.available || placed[e.id]) continue;
            if (!byGroup[e.group]) { byGroup[e.group] = []; groups.push(e.group); }
            byGroup[e.group].push(e);
        }
        var cw = (galW - 2 * galPad) / 4, y = galHead, items = [], heads = [];
        for (var g = 0; g < groups.length; g++) {
            heads.push({ text: groups[g], y: y });
            y += galGroup;
            var list = byGroup[groups[g]];
            for (i = 0; i < list.length; i++) {
                if (i && i % 4 === 0) y += galRow;
                items.push({ entry: list[i], x: galPad + (i % 4) * cw + (cw - galBtn) / 2, y: y });
            }
            y += galRow;
        }
        gallery = items;
        galleryHeads = heads;
        galleryH = (items.length ? y : galHead + 60) + 4;
        listIndex = 0;
        listKind = 3;
    }

    function galleryOk() {
        var it = gallery[listIndex];
        if (it) add(it.entry);
    }

    // ---- Settings and Recents: each in a panel of its own, made the first time it's wanted. If one can't
    // be, its tile does what it did before they opened here: Home+ comes to the front and opens it.

    property var settings: null    // SettingsPanel.qml
    property var recents: null     // RecentsStrip.qml
    function make(file) {
        var c = Qt.createComponent(file), o = c.status === Component.Ready ? c.createObject(panels, { "view": view }) : null;
        if (!o) {
            var err = (c.errorString() || "couldn't create " + file).trim();
            if (host && host.reportError) host.reportError(file + ": " + err);
            else console.warn("[Home+] Control Center: " + err);
        }
        return o;
    }
    function menu() { return listKind === 4 ? settings : listKind === 5 ? recents : null; }

    function openSettings(page) {
        if (!settings) settings = make("SettingsPanel.qml");
        if (settings) {
            settings.open(page);
            return;
        }
        overlay({ event: "open", target: page || "settings" });
        close();
    }

    function openRecents() {
        if (!recents) recents = make("RecentsStrip.qml");
        if (recents) {
            recents.open();
            return;
        }
        overlay({ event: "open", target: "recents" });
        close();
    }

    // The Magic Remote's pointer, as in Home+ (input.c: pointer_moved): an arrow hands control to the keys, and
    // the pointer takes it back after real travel, so one left lying where a panel opens takes no focus from them
    readonly property int ptrTakePx: 40
    readonly property int pointerTravel: cc.pointerSpeed < 0 ? ptrTakePx * 2 : cc.pointerSpeed > 0 ? ptrTakePx / 2 : ptrTakePx
    property bool pointing: false
    property real pointerX: -1     // where it was when the keys took over
    property real pointerY: -1
    function keysTakeOver() { pointing = false; pointerX = pointerY = -1; }
    function pointerMoved(item, x, y) {
        if (!pointerEnabled) return false;
        var p = item.mapToItem(view, x, y), dx = p.x - pointerX, dy = p.y - pointerY;
        if (!pointing && pointerX < 0) { // first sighting: only remembered
            pointerX = p.x;
            pointerY = p.y;
        } else if (dx * dx + dy * dy >= pointerTravel * pointerTravel) {
            pointing = true;
        }
        return pointing;
    }

    // ---- moving: the nearest thing that way, as tvOS's focus moves: something beside it, or within
    // 45 degrees of the way (cc.c: cc_move); -1: nothing that way. A directly adjacent
    // control wins over a farther one aligned to the centre of this control.

    function nearest(count, rect, from, dx, dy) {
        var a = rect(from) || { x: gridX, y: gridY, w: 0, h: 0 }; // (on nothing on screen: from the grid's corner)
        var ax = a.x + a.w / 2, ay = a.y + a.h / 2, best = -1, bestScore = 1e9;
        for (var i = 0; i < count; i++) {
            if (i === from) continue;
            var b = rect(i);
            if (!b) continue;
            var bx = b.x + b.w / 2, by = b.y + b.h / 2;
            var along = dx ? (bx - ax) * dx : (by - ay) * dy, across = dx ? Math.abs(by - ay) : Math.abs(bx - ax);
            var beside = dx ? b.y < a.y + a.h && b.y + b.h > a.y : b.x < a.x + a.w && b.x + b.w > a.x;
            if (along <= 1 || (!beside && across > along)) continue;
            var score = beside ? along - (dx ? b.w : b.h) / 2 + across / 4096 : 1920 + along + 2.5 * across;
            if (score < bestScore) { bestScore = score; best = i; }
        }
        return best;
    }

    function move(dx, dy) {
        if (picked >= 0) {
            movePicked(dx, dy);
            return;
        }
        var to = nearest(focusCount(), rectOf, focusIndex, dx, dy);
        if (to >= 0) focusIndex = to;
        else if (dy < 0 && !editing) close(); // up past the top: it goes
    }

    function galleryRect(i) {
        var it = gallery[i];
        return it ? { x: it.x, y: it.y, w: galBtn, h: galBtn } : null;
    }

    // ---- opening and closing

    function close() {
        if (closing) return;
        closing = true;
        hold.stop();
        asking.on = false;
        sheet = null;
        if (picked >= 0) { picked = -1; save(); } // one being moved stays where it is now
        showIn.stop();
        if (shown < 0.02) return leave(); // (closed before any of it was in sight)
        showOut.start(); // (a list on show goes with it, the controls still behind it)
        bye.start();
    }
    // Gone once it's out of sight, which is well before the animation's end (it eases out): the window has the
    // remote until then
    property bool gone: false
    function leave() {
        if (gone) return;
        gone = true;
        bye.stop();
        closed();
    }
    onShownChanged: if (closing && shown < 0.02) leave()
    Timer { id: bye; interval: showOut.duration + 40; onTriggered: view.leave() } // (should no frame be drawn meanwhile)
    Timer { id: idle; interval: 60000; onTriggered: view.close() } // left open, untouched

    function back() {
        hold.stop();
        if (sheet) sheet = null;
        else if (menu()) menu().back();
        else if (listKind && listOnly) close();
        else if (listKind) listKind = 0;
        else if (picked >= 0) { picked = -1; save(); }
        else if (editing) { // done (every change is already saved)
            editing = false;
            relayout();
            if (focusIndex >= tiles.count) focusIndex = Math.max(0, tiles.count - 1);
        } else close();
    }

    function isOk(k) { return k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select; }
    function canLongPress() { return !sheet && !listKind && picked < 0 && !closing && (!editing || focusIndex < tiles.count); }
    property double lastArrow: 0
    function allowArrow(repeat, now) {
        if (cc.slowRepeat && repeat && now - lastArrow < 250) return false;
        lastArrow = now;
        return true;
    }
    Timer { id: hold; interval: view.pressMs; onTriggered: view.longPress() } // holding OK
    // QtQuick 2.4 has no configurable MouseArea hold time. Use the same delay as OK.
    Timer {
        id: pointerHold
        property int at: -1
        property bool fired: false
        interval: view.pressMs
        onTriggered: if (view.pointerEnabled && view.canLongPress() && at === view.focusIndex) {
            fired = true;
            view.longPress();
        }
    }

    Keys.onPressed: {
        idle.restart();
        lastKey = event.key;
        event.accepted = true;
        if (closing) return;
        var k = event.key, dx = k === Qt.Key_Left ? -1 : k === Qt.Key_Right ? 1 : 0, dy = k === Qt.Key_Up ? -1 : k === Qt.Key_Down ? 1 : 0;
        if (isOk(k)) {
            if (!event.isAutoRepeat) {
                if (canLongPress()) hold.restart(); // OK acts when it's let go, unless it's held
                else ok();                          // nowhere long-press applies: a slow press still acts
            }
        } else if (k === 0x1200003 || k === Qt.Key_Escape || k === Qt.Key_Back) { // LG's Back (0x1200003)
            back();
        } else if (dx || dy) {
            if (!allowArrow(event.isAutoRepeat, Date.now())) return;
            hold.stop();
            keysTakeOver();
            if (sheet) {
                if (dy) sheetIndex = Math.max(0, Math.min(sheet.items.length - 1, sheetIndex + dy));
            } else if (menu()) {
                menu().move(dx, dy);
            } else if (listKind === 3) {
                var g = nearest(gallery.length, galleryRect, listIndex, dx, dy);
                if (g >= 0) listIndex = g;
            } else if (listKind) {
                if (dy) listIndex = Math.max(0, Math.min(listItems.length - 1, listIndex + dy));
            } else {
                move(dx, dy);
            }
        } else {
            event.accepted = false;
        }
    }
    Keys.onReleased: {
        if (!isOk(event.key) || event.isAutoRepeat) return;
        event.accepted = true;
        if (hold.running) {
            hold.stop();
            ok();
        }
    }

    // ---- editing: the video steps back, the controls wobble

    Rectangle {
        anchors.fill: parent
        color: "black"
        opacity: view.editDim
    }
    NumberAnimation on wobble { running: view.editing && !view.still; from: 0; to: 100000; duration: 100000000; loops: Animation.Infinite }
    // how much the picture steps back while editing: under the glass too, which shows the picture
    // (so the glass over something bright, Reset say, dims with it)
    property real editDim: editing && !closing ? 0.4 : 0
    Behavior on editDim { NumberAnimation { duration: view.standard } }

    // ---- the clock, as Home+'s header while its Control Center is open (draw.c: draw_clock): the
    // time on its own, and the Control Center's circle, grown and white. Over another app it's over
    // the picture itself, white over white or a channel's logo as often as not: both cast a soft
    // shadow (unseen over dark pictures), and the corner they're in dims where the picture is bright,
    // as tvOS dims behind its clear glass (a dark layer of up to 35%, none over a dark picture). With
    // no picture to go by, the corner dims a little, always.

    property real live: hasFrame && !solid ? 1 : 0 // the picture, for the corner as for the glass
    Behavior on live { NumberAnimation { duration: view.still ? 0 : 120; easing.type: Easing.OutQuad } }
    ShaderEffect {
        x: view.rightEdge - 80 - 760; y: 0; width: view.width - x; height: 80 + 560
        visible: view.live > 0
        opacity: clock.opacity * view.live
        layer.enabled: true // worked out for each 8 x 8 pixels, as smooth as it is, and drawn over them
        layer.smooth: true
        layer.textureSize: Qt.size(Math.ceil(width / 8), Math.ceil(height / 8))
        property variant srcA: frameA // the frames themselves (not blurred: a logo would melt away)
        property variant srcB: frameB
        property real fade: view.fade
        property rect area: Qt.rect(x / 1920, y / 1080, width / 1920, height / 1080)
        property point centre: Qt.point(760 / width, 80 / height) // the clock's corner, in it
        property size reach: Qt.size(760 / width, 560 / height)
        fragmentShader: "
            varying highp vec2 qt_TexCoord0;
            uniform sampler2D srcA;
            uniform sampler2D srcB;
            uniform lowp float fade;
            uniform highp vec4 area;
            uniform highp vec2 centre;
            uniform highp vec2 reach;
            uniform lowp float qt_Opacity;
            lowp float lum(highp vec2 uv) {
                lowp vec3 c = mix(texture2D(srcA, uv).rgb, texture2D(srcB, uv).rgb, fade);
                return dot(c, vec3(0.299, 0.587, 0.114));
            }
            void main() {
                highp vec2 uv = area.xy + qt_TexCoord0 * area.zw;
                highp vec2 px = vec2(1.0 / 96.0, 1.0 / 54.0); // a pixel of a frame: four around, softened
                lowp float l = 0.25 * (lum(uv + px * vec2(-0.75, -0.75)) + lum(uv + px * vec2(0.75, -0.75))
                                     + lum(uv + px * vec2(-0.75, 0.75)) + lum(uv + px * vec2(0.75, 0.75)));
                highp float r = length((qt_TexCoord0 - centre) / reach); // 0 at the clock, 1 at the edge
                lowp float near = 1.0 - smoothstep(0.0, 1.0, r);
                gl_FragColor = vec4(0.0, 0.0, 0.0, 0.35 * smoothstep(0.3, 0.7, l) * near) * qt_Opacity;
            }"
    }
    RadialGradient {
        x: view.rightEdge - 80 - 760; y: 80 - 560; width: 2 * 760; height: 2 * 560
        horizontalRadius: width / 2; verticalRadius: height / 2
        visible: view.live < 1
        opacity: clock.opacity * (1 - view.live)
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0.38) }
            GradientStop { position: 0.45; color: Qt.rgba(0, 0, 0, 0.16) }
            GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0) }
        }
    }
    Item {
        id: clock
        x: 0; y: 0; width: view.width; height: 160
        opacity: view.fadeIn(view.shown)
        transform: Translate { x: view.slideX(view.shown, view.gridX) } // with the panel, as its top row

        Text {
            id: time
            x: view.rightEdge - 65 - width
            y: 80 - height / 2
            visible: false // drawn by its shadow, below
            color: "white"
            font.family: semi.name
            font.weight: Font.DemiBold
            font.pixelSize: 27 + 4 * view.large
            text: view.clockText()
            Timer { interval: 5000; running: !view.closing; repeat: true
                onTriggered: time.text = view.clockText() }
        }
        DropShadow {
            anchors.fill: time
            source: time
            radius: 14; samples: 29; spread: 0.3
            verticalOffset: 1
            color: Qt.rgba(0, 0, 0, 0.6)
            transparentBorder: true
            cached: true
        }
        RectangularGlow {
            x: view.rightEdge - 28 - 29; y: 80 - 29 + 2
            width: 58; height: 58
            glowRadius: 12; spread: 0.1; cornerRadius: 29 + glowRadius
            color: "black"
            opacity: 0.4
        }
        Rectangle {
            x: view.rightEdge - 28 - 29; y: 80 - 29
            width: 58; height: 58; radius: 29
            color: view.white
            Image { id: ccGlyph; anchors.centerIn: parent; width: 34; height: 34; source: "glyphs/controls.png"; smooth: true; mipmap: true; visible: false }
            Tint { anchors.fill: ccGlyph; src: ccGlyph; color: view.ink }
        }
    }

    // ---- the controls

    Repeater {
        id: grid
        model: tiles
        delegate: Item {
            id: tile
            property bool small: model.w === 1
            property bool large: model.h === 2
            property bool focused: index === view.focusIndex && !view.listKind && !view.sheet && !view.closing
            property bool isPicked: index === view.picked
            property real lit: focused ? 1 : 0 // focused: white
            property real lift: focused ? 1 : 0
            property real pop: 1                              // one placed once it's open pops in (popIn)
            property real p: view.rowIn(model.row)            // how far in, opening and closing, with its row
            property real slide: view.slideX(p, view.gridX)   // ...so this far right of its place
            property real shakeX: 0
            property real rad: large ? 40 : height / 2
            property real ink: model.available ? 1 : 0.45    // Not Available: its glyph and words dim

            visible: model.row >= 0 // no room for it
            x: view.gridX + Math.max(0, model.col) * (view.unit + view.gap)
            y: view.gridY + Math.max(0, model.row) * (view.unit + view.gap)
            Behavior on x { enabled: !view.opening && !view.still; NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
            Behavior on y { enabled: !view.opening && !view.still; NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
            width: model.w * view.unit + (model.w - 1) * view.gap
            height: model.h * view.unit + (model.h - 1) * view.gap
            z: isPicked ? 3 : focused ? 2 : 1
            opacity: Math.min(1, pop * 2.5) * view.fadeIn(p) * (view.listKind ? 0 : 1)
            Behavior on opacity { enabled: view.shown >= 1 && tile.pop >= 1; NumberAnimation { duration: view.standard } } // (a list)
            Behavior on lit { NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
            Behavior on lift { NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }

            transform: [
                Scale {
                    origin.x: tile.width / 2; origin.y: tile.height / 2
                    xScale: (view.still ? 1 : 0.94 + 0.06 * Math.min(1, tile.pop)) * (1 + 0.06 * tile.lift) * (tile.isPicked ? 1.08 : 1)
                    yScale: xScale
                },
                Translate { // in and out with the panel, a shake, and while editing a wobble (none with Reduce Motion)
                    x: tile.slide + tile.shakeX + (view.editing && !view.still && !tile.isPicked ? Math.sin(view.wobble * 7 + index * 1.7) * 1.4 : 0)
                    y: view.editing && !view.still && !tile.isPicked ? Math.cos(view.wobble * 9.1 + index * 1.7) * 1.1 : 0
                }
            ]

            NumberAnimation { id: popIn; target: tile; property: "pop"; from: 0.4; to: 1; duration: view.standard; easing.type: Easing.OutBack }
            Component.onCompleted: if (!view.opening && !view.still) popIn.start()

            SequentialAnimation {
                id: shaking // the TV said no (a shake has its own steps, as the marquee does)
                NumberAnimation { target: tile; property: "shakeX"; to: 9; duration: 50 }
                NumberAnimation { target: tile; property: "shakeX"; to: -8; duration: 80 }
                NumberAnimation { target: tile; property: "shakeX"; to: 5; duration: 70 }
                NumberAnimation { target: tile; property: "shakeX"; to: 0; duration: 60 }
            }
            function shake() { if (!view.still) shaking.start(); }

            RectangularGlow { // a focused control lifts
                x: 0; y: 10; width: parent.width; height: parent.height
                glowRadius: 20; spread: 0.1; cornerRadius: tile.rad + glowRadius
                color: "#000000"
                opacity: 0.45 * Math.max(tile.lift, tile.isPicked ? 1 : 0)
                visible: opacity > 0.01
            }
            Glass {
                anchors.fill: parent
                radius: tile.rad
                sourceA: glassA; sourceB: glassB; fade: view.fade
                live: view.hasFrame
                solid: view.solid; dim: view.editDim
                screenX: tile.x + tile.slide // (the picture where it is, coming in too)
                screenY: tile.y
                visible: tile.lit < 0.99 // under white, nothing to see
            }
            FocusRing { visible: view.strong && tile.focused; corner: tile.rad }
            Rectangle { // focused: white, as tvOS's
                anchors.fill: parent
                radius: tile.rad
                color: view.white
                opacity: tile.lit
            }
            Rectangle { // editing: the one picked up, outlined; with Reduce Motion (no wobble), all of them
                anchors.fill: parent
                radius: tile.rad
                color: "transparent"
                border.width: 2
                border.color: tile.lit > 0.5 ? Qt.rgba(0, 0, 0, 0.35) : Qt.rgba(1, 1, 1, 0.6)
                visible: tile.isPicked || (view.editing && view.still)
            }

            // the glyph: Home+'s sizes and places (a pill's on its left, a large one's above its name)
            Item {
                id: glyphBox
                property real size: tile.large ? 76 : tile.small ? 40 : 30
                width: size; height: size
                x: tile.small || tile.large ? (tile.width - size) / 2 : 18
                y: (tile.large ? tile.height * 0.42 : tile.height / 2) - size / 2
                opacity: tile.ink

                Rectangle { // a switch that's off: its glyph on a pale disc
                    anchors.centerIn: parent
                    width: glyphBox.size * (tile.large ? 1.35 : 1.4); height: width; radius: width / 2
                    color: tile.lit > 0.5 ? Qt.rgba(0, 0, 0, 0.08) : Qt.rgba(1, 1, 1, 0.24)
                    opacity: model.disc ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: view.standard } }
                }
                Image {
                    id: glyph
                    anchors.centerIn: parent
                    width: glyphBox.size
                    height: width
                    source: "glyphs/" + model.icon + ".png"
                    sourceSize: Qt.size(128, 128)
                    smooth: true
                    mipmap: true
                    visible: false
                }
                Tint {
                    anchors.fill: glyph
                    src: glyph
                    color: !model.available ? "white" : tile.lit > 0.5 ? (model.active ? view.teal : view.ink) : (model.active ? view.cyan : "white")
                    Behavior on color { ColorAnimation { duration: view.standard } }
                }
            }

            // a pill's name over its value, after its glyph; a large one's name under its glyph
            Column {
                visible: !tile.small
                opacity: tile.ink
                x: tile.large ? 16 : 60
                width: tile.large ? tile.width - 32 : tile.width - 22 - 60
                anchors.verticalCenter: tile.large ? undefined : parent.verticalCenter
                y: tile.large ? tile.height - 26 - height : 0
                Text {
                    visible: tile.large
                    width: parent.width
                    text: model.title
                    color: tile.lit > 0.5 ? view.ink : "white"
                    font.family: semi.name
                    font.weight: Font.DemiBold
                    font.pixelSize: 24 + 2 * view.large
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                }
                Marquee { // a name too long for its pill scrolls while it has the focus
                    visible: !tile.large
                    width: parent.width
                    text: model.title
                    color: tile.lit > 0.5 ? view.ink : "white"
                    font.family: semi.name
                    font.weight: Font.DemiBold
                    font.pixelSize: 19 + 2 * view.large
                    running: tile.focused && !view.editing && !view.still
                }
                Marquee {
                    visible: model.value !== "" && !tile.large
                    width: parent.width
                    text: model.value
                    color: tile.lit > 0.5 ? view.ink : "white"
                    opacity: (view.contrast ? 1 : view.textSecondary / 255)
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: 18 + 2 * view.large
                    running: tile.focused && !view.editing && !view.still
                }
            }

            // a round stepper's new value shows under it for a moment
            Text {
                id: flashText
                visible: tile.small
                x: Math.min((parent.width - width) / 2, view.width - 16 - tile.x - width)
                y: parent.height + 8
                width: Math.min(implicitWidth, 260)
                elide: Text.ElideRight
                text: model.value
                color: "white"
                font.family: medium.name
                font.weight: Font.Medium
                font.pixelSize: 18 + 2 * view.large
                opacity: 0
                style: Text.Raised
                styleColor: "#80000000"
            }
            SequentialAnimation {
                id: flashing
                NumberAnimation { target: flashText; property: "opacity"; to: (view.contrast ? 1 : view.textStatic / 255); duration: view.quick }
                PauseAnimation { duration: 1200 - view.quick }
                NumberAnimation { target: flashText; property: "opacity"; to: 0; duration: 600 } // (cc.c: gone by 1.8 s)
            }
            function flash() { flashing.restart(); }

            MouseArea { // the Magic Remote's pointer (not behind a sheet or a list)
                anchors.fill: parent
                hoverEnabled: true
                enabled: view.pointerEnabled && !view.listKind && !view.sheet && !view.closing
                onPositionChanged: if (view.picked < 0 && view.pointerMoved(parent, mouse.x, mouse.y)) view.focusIndex = index
                onClicked: {
                    if (pointerHold.fired) { pointerHold.fired = false; return; }
                    if (view.picked < 0) view.focusIndex = index;
                    view.ok();
                }
                onPressed: if (view.picked < 0) {
                    pointerHold.fired = false;
                    view.focusIndex = pointerHold.at = index;
                    pointerHold.restart();
                }
                onReleased: pointerHold.stop()
                onCanceled: { pointerHold.stop(); pointerHold.fired = false; }
                onExited: if (pointerHold.at === index) pointerHold.stop()
            }
        }
    }

    // ---- editing: the + slot, what OK does, and Reset (cc.c: draw_control_center)

    Item {
        id: plus
        property bool focused: view.focusIndex === tiles.count && !view.sheet && !view.listKind
        visible: view.editing && view.plusRow >= 0 && !view.listKind
        x: view.gridX + Math.max(0, view.plusCol) * (view.unit + view.gap)
        y: view.gridY + Math.max(0, view.plusRow) * (view.unit + view.gap)
        Behavior on x { enabled: view.editing && !view.opening && !view.still; NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
        Behavior on y { enabled: view.editing && !view.opening && !view.still; NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
        opacity: view.fadeIn(view.rowIn(view.plusRow))
        transform: Translate { x: view.slideX(view.rowIn(view.plusRow), view.gridX) } // in and out with its row
        width: view.unit; height: view.unit
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: plus.focused ? view.white : "transparent"
            border.width: plus.focused ? 0 : 2
            border.color: Qt.rgba(1, 1, 1, 0.43)
        }
        FocusRing { visible: view.strong && plus.focused; corner: parent.height / 2 }
        Image { id: plusGlyph; anchors.centerIn: parent; width: 34; height: 34; source: "glyphs/plus.png"; smooth: true; mipmap: true; visible: false }
        Tint { anchors.fill: plusGlyph; src: plusGlyph; color: plus.focused ? view.ink : "white" }
        MouseArea {
            anchors.fill: parent; hoverEnabled: true
            enabled: view.pointerEnabled && view.editing && !view.sheet && !view.listKind && !view.closing
            onPositionChanged: if (view.picked < 0 && view.pointerMoved(parent, mouse.x, mouse.y)) view.focusIndex = tiles.count
            onClicked: { if (view.picked < 0) view.focusIndex = tiles.count; view.ok(); }
        }
    }
    // under the grid, the row after the last (rowIn): what OK does, Reset, and what went wrong
    readonly property real underIn: rowIn(rows)
    Text {
        visible: !view.cc.hideHints && view.editing && !view.listKind && view.problem === ""
        x: view.rightEdge - width + view.slideX(view.underIn, view.gridX)
        y: view.gridY + view.rows * (view.unit + view.gap) + 4
        width: Math.min(implicitWidth, view.rightEdge - view.width / 2)
        elide: Text.ElideRight
        text: view.tr(view.picked >= 0 ? "Arrows move it  ·  OK puts it down"
            : view.plusRow < 0 ? "No room  ·  Hold OK on one for options" : "OK picks it up  ·  Hold for options")
        color: "white"
        opacity: (view.contrast ? 1 : view.textSecondary / 255) * view.fadeIn(view.underIn)
        font.family: medium.name
        font.weight: Font.Medium
        font.pixelSize: view.hintPx + 3 * view.large
        style: Text.Raised
        styleColor: "#60000000"
    }
    Item { // Reset: red, like sheets' buttons that can't be undone
        id: reset
        property bool focused: view.focusIndex === tiles.count + 1 && !view.sheet && !view.listKind
        visible: view.editing && !view.listKind
        x: view.gridX + view.slideX(view.underIn, view.gridX)
        y: view.gridY + view.rows * (view.unit + view.gap) + 44
        opacity: view.fadeIn(view.underIn)
        width: view.gridW; height: 64
        Glass {
            anchors.fill: parent
            sourceA: glassA; sourceB: glassB; fade: view.fade
            live: view.hasFrame
            solid: view.solid; dim: view.editDim
            screenX: reset.x; screenY: reset.y
            visible: !reset.focused
        }
        FocusRing { visible: view.strong && reset.focused; corner: parent.height / 2 }
        Rectangle { anchors.fill: parent; radius: height / 2; color: view.white; visible: reset.focused }
        Text {
            anchors.centerIn: parent
            width: Math.min(implicitWidth, parent.width - 72)
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            text: view.tr("Reset")
            color: reset.focused ? view.redOnWhite : view.red
            font.family: semi.name
            font.weight: Font.DemiBold
            font.pixelSize: 24 + 2 * view.large
        }
        MouseArea {
            anchors.fill: parent; hoverEnabled: true
            enabled: view.pointerEnabled && view.editing && !view.sheet && !view.listKind && !view.closing
            onPositionChanged: if (view.picked < 0 && view.pointerMoved(parent, mouse.x, mouse.y)) view.focusIndex = tiles.count + 1
            onClicked: { if (view.picked < 0) view.focusIndex = tiles.count + 1; view.ok(); }
        }
    }

    // what went wrong, in the hint's place under the grid, as Home+ says it
    Text {
        property real p: view.rowIn(Math.max(view.rows, 1))
        x: view.gridX + view.slideX(p, view.gridX)
        width: view.gridW
        y: view.gridY + Math.max(view.rows, 1) * (view.unit + view.gap) + 4
        horizontalAlignment: Text.AlignRight
        visible: view.problem !== "" && !view.listKind
        text: view.problem
        color: "white"
        opacity: (view.contrast ? 1 : view.textStatic / 255) * view.fadeIn(p)
        font.family: medium.name
        font.weight: Font.Medium
        font.pixelSize: view.hintPx + 3 * view.large
        wrapMode: Text.WordWrap
        style: Text.Raised
        styleColor: "#80000000"
    }

    // ---- a list, in the Control Center's place (cc_list.c: draw_cc_list)

    Item {
        id: list
        property real t: view.listKind === 1 || view.listKind === 2 ? 1 : 0 // (closing, it goes with the panel)
        Behavior on t { NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
        readonly property int rowH: view.listRowH
        readonly property int rowGap: view.listGap
        readonly property int head: view.listHead
        readonly property int shown: Math.min(view.listItems.length, 8)
        readonly property int first: Math.max(0, Math.min(view.listIndex - 4, view.listItems.length - shown))
        x: view.gridX + view.slideX(view.shown, view.gridX)
        y: view.gridY - (view.still ? 0 : 12 * (1 - t))
        width: view.gridW
        height: head + (shown ? shown * (rowH + rowGap) - rowGap : 40) + 14
        opacity: t * view.fadeIn(view.shown)
        visible: t > 0.01

        Glass {
            anchors.fill: parent
            radius: 34
            sourceA: glassA; sourceB: glassB; fade: view.fade
            live: view.hasFrame
            solid: view.solid; dim: view.editDim
            screenX: list.x
            screenY: view.gridY
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            y: (list.head - height) / 2 + 3
            width: Math.min(implicitWidth, parent.width - 76)
            elide: Text.ElideRight
            text: view.tr(view.lastListKind === 1 ? "Picture Mode" : "Inputs")
            color: "white"
            font.family: semi.name
            font.weight: Font.DemiBold
            font.pixelSize: 24 + 2 * view.large
        }
        Repeater {
            model: list.shown
            delegate: Item {
                property int i: list.first + index
                property var it: view.listItems[i] || ({})
                property bool f: i === view.listIndex
                x: 14
                y: list.head + index * (list.rowH + list.rowGap)
                width: list.width - 28
                height: list.rowH
                FocusRing { visible: view.strong && parent.f; corner: parent.height / 2; spread: 5 }
                Rectangle { anchors.fill: parent; radius: height / 2; color: view.white; visible: parent.f }
                Text {
                    x: 24
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, Math.min(300, parent.width - 48 - (detail.text ? detail.width + 16 : 0)))
                    text: parent.it.label || ""
                    color: parent.f ? view.ink : "white"
                    opacity: parent.f ? 1 : (view.contrast ? 1 : view.textStatic / 255)
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: view.listPx + 4 * view.large
                    elide: Text.ElideRight
                }
                Text { // on the right: the tick, as its name; a detail, dimmer
                    id: detail
                    anchors.right: parent.right
                    anchors.rightMargin: 24
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, 200)
                    elide: Text.ElideRight
                    text: parent.it.ticked ? "✓" : parent.it.detail || ""
                    color: parent.f ? view.ink : "white"
                    opacity: parent.it.ticked ? (parent.f ? 1 : (view.contrast ? 1 : view.textStatic / 255)) : (view.contrast ? 1 : view.textSecondary / 255)
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: (parent.it.ticked ? view.listPx : view.detailPx) + 4 * view.large
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: view.pointerEnabled && (view.listKind === 1 || view.listKind === 2) && !view.sheet && !view.closing
                    onPositionChanged: if (view.pointerMoved(parent, mouse.x, mouse.y)) view.listIndex = parent.i
                    onClicked: { view.listIndex = parent.i; view.ok(); }
                }
            }
        }
    }

    // ---- the gallery, in the Control Center's place (cc_list.c: draw_cc_gallery)

    Item {
        id: gal
        property real t: view.listKind === 3 ? 1 : 0 // (closing, it goes with the panel)
        Behavior on t { NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
        x: view.rightEdge - view.galW + view.slideX(view.shown, view.rightEdge - view.galW)
        y: view.gridY - (view.still ? 0 : 12 * (1 - t))
        width: view.galW
        height: view.galleryH
        opacity: t * view.fadeIn(view.shown)
        visible: t > 0.01

        Glass {
            anchors.fill: parent
            radius: 34
            sourceA: glassA; sourceB: glassB; fade: view.fade
            live: view.hasFrame
            solid: view.solid; dim: view.editDim
            screenX: gal.x
            screenY: view.gridY
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            y: (view.galHead - height) / 2 + 3
            width: Math.min(implicitWidth, view.galW - 2 * view.galPad)
            elide: Text.ElideRight
            text: view.tr("Add a Control")
            color: "white"
            font.family: semi.name
            font.weight: Font.DemiBold
            font.pixelSize: 24 + 2 * view.large
        }
        Text {
            visible: !view.gallery.length
            anchors.horizontalCenter: parent.horizontalCenter
            y: view.galHead + 14
            width: view.galW - 2 * view.galPad
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: view.tr("Every control this TV has is placed.")
            color: "white"
            opacity: (view.contrast ? 1 : view.textSecondary / 255)
            font.family: medium.name
            font.weight: Font.Medium
            font.pixelSize: 20
        }
        Repeater { // each group's name, small, on the left like iOS's
            model: view.galleryHeads.length
            delegate: Text {
                property var head: view.galleryHeads[index] || ({ y: 0, text: "" })
                x: view.galPad + 8
                y: head.y + view.galGroupTop
                width: view.galW - 2 * view.galPad - 8
                elide: Text.ElideRight
                text: head.text
                color: "white"
                opacity: (view.contrast ? 1 : view.textTertiary / 255)
                font.family: semi.name
                font.weight: Font.DemiBold
                font.pixelSize: 22
            }
        }
        Repeater {
            model: view.gallery.length
            delegate: Item {
                property var it: view.gallery[index] || ({ x: 0, y: 0, entry: { icon: "controls", title: "" } })
                property bool f: index === view.listIndex
                x: it.x; y: it.y
                width: view.galBtn; height: view.galBtn
                Rectangle {
                    anchors.centerIn: parent
                    width: parent.width * (parent.f ? 1.08 : 1); height: width; radius: width / 2
                    color: parent.f ? view.white : Qt.rgba(1, 1, 1, 0.14)
                    border.width: parent.f ? 0 : 1.5
                    border.color: Qt.rgba(1, 1, 1, 0.24)
                }
                FocusRing { visible: view.strong && parent.f; corner: parent.height / 2 }
                Image { id: galGlyph; anchors.centerIn: parent; width: 32; height: 32; source: "glyphs/" + (parent.it.entry.icon || "controls") + ".png"; smooth: true; mipmap: true; visible: false }
                Tint { anchors.fill: galGlyph; src: galGlyph; color: parent.f ? view.ink : "white" }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: view.galBtn + 8
                    width: (view.galW - 2 * view.galPad) / 4 - view.galNameGap
                    horizontalAlignment: Text.AlignHCenter
                    text: parent.it.entry.title
                    color: "white"
                    opacity: parent.f ? 1 : (view.contrast ? 1 : view.textStatic / 255)
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: view.galNamePx
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    lineHeight: 0.9
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: view.pointerEnabled && view.listKind === 3 && !view.sheet && !view.closing
                    onPositionChanged: if (view.pointerMoved(parent, mouse.x, mouse.y)) view.listIndex = index
                    onClicked: { view.listIndex = index; view.ok(); }
                }
            }
        }
    }

    // where Settings and Recents go: over the controls, and under a sheet
    Item { id: panels; anchors.fill: parent }

    // ---- a sheet, as Home+'s (sheet.c: draw_sheet, draw_sheet_button): in the middle, over the rest
    // stepped back; its title, its words a line at a time, then its buttons, each label in the middle

    Rectangle {
        anchors.fill: parent
        color: "black"
        opacity: view.sheet ? 80 / 255 : 0
        visible: opacity > 0.01
        Behavior on opacity { NumberAnimation { duration: view.standard } }
        MouseArea { anchors.fill: parent; enabled: !!view.sheet; hoverEnabled: true } // clicks behind a sheet do nothing
    }
    Item {
        id: sheetBox
        property var lastSheet: ({ title: "", body: "", items: [] }) // kept while fading out so buttons don't vanish on frame 1
        property var s: view.sheet || lastSheet
        property real t: view.sheet ? 1 : 0
        Behavior on t { NumberAnimation { duration: view.standard; easing.type: Easing.OutCubic } }
        readonly property real buttonsY: (sheetBody.visible ? sheetBody.y + sheetBody.height : sheetTitle.y + sheetTitle.height) + 24 // its buttons
        readonly property real rad: view.sheetBtn / 2 + view.sheetPad // corners concentric with the buttons
        width: Math.max(view.sheetW, sheetTitle.width + 2 * view.sheetPad, sheetBody.width + 2 * view.sheetPad)
        height: buttonsY + Math.max(0, s.items.length * (view.sheetBtn + view.sheetGap) - view.sheetGap) + view.sheetPad
        x: (view.width - width) / 2
        y: (view.height - height) / 2
        opacity: t
        scale: view.still ? 1 : 0.96 + 0.04 * t
        visible: t > 0.01

        Glass {
            anchors.fill: parent
            radius: sheetBox.rad
            sourceA: glassA; sourceB: glassB; fade: view.fade
            live: view.hasFrame
            solid: view.solid; dim: view.editDim
            veil: view.sheetVeil
            screenX: sheetBox.x
            screenY: sheetBox.y
        }
        Text {
            id: sheetTitle
            y: view.sheetPad
            width: Math.min(implicitWidth, 900)
            anchors.horizontalCenter: parent.horizontalCenter
            text: sheetBox.s.title
            color: "white"
            opacity: (view.contrast ? 1 : view.textStatic / 255)
            font.family: semi.name
            font.weight: Font.DemiBold
            font.pixelSize: view.sheetTitlePx + 3 * view.large
            elide: Text.ElideRight
        }
        Column {
            id: sheetBody
            visible: !!sheetBox.s.body
            y: sheetTitle.y + sheetTitle.height + 24
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 6
            Repeater { // (a paragraph a line of Home+'s, wrapped at 900 as Home+ wraps it: sheet_body())
                model: sheetBox.s.body ? sheetBox.s.body.split("\n") : []
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(implicitWidth, 900)
                    text: modelData
                    color: "white"
                    opacity: (view.contrast ? 1 : view.textSecondary / 255)
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: view.sheetBodyPx + 3 * view.large
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    maximumLineCount: 8
                    elide: Text.ElideRight
                }
            }
        }
        Repeater {
            model: sheetBox.s.items.length
            delegate: Item {
                property var it: sheetBox.s.items[index] || ({ label: "" })
                property bool f: index === view.sheetIndex
                property color labelColor: it.destructive ? (f ? view.redOnWhite : view.red) : f ? view.ink : "white"
                property real labelOpacity: f ? 1 : (view.contrast ? 1 : view.textStatic / 255)
                x: view.sheetPad
                y: sheetBox.buttonsY + index * (view.sheetBtn + view.sheetGap)
                width: sheetBox.width - 2 * view.sheetPad
                height: view.sheetBtn
                RectangularGlow { // focused, it lifts
                    visible: parent.f
                    x: 0; y: 8; width: parent.width; height: parent.height
                    glowRadius: 18; spread: 0.1; cornerRadius: height / 2 + glowRadius
                    color: "black"
                    opacity: 0.4
                }
                FocusRing { visible: view.strong && parent.f; corner: parent.height / 2; spread: 5 }
                Rectangle { anchors.fill: parent; radius: height / 2; color: view.white; visible: parent.f }
                Rectangle { anchors.fill: parent; radius: height / 2; color: view.plate; visible: !parent.f }
                Text {
                    anchors.centerIn: parent
                    // 600 at most, as Home+'s; in a list of choices, clear of the tick on both sides (sheet.c: sheet_add_choice)
                    width: Math.min(implicitWidth, 600, parent.it.check === undefined ? 600 : parent.width - 2 * (36 + checkMark.implicitWidth + 12))
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                    text: parent.it.label
                    color: parent.labelColor
                    opacity: parent.labelOpacity
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: view.sheetButtonPx + 3 * view.large
                }
                Text { // the choice that's on
                    id: checkMark
                    visible: !!parent.it.check
                    anchors.right: parent.right
                    anchors.rightMargin: 36
                    anchors.verticalCenter: parent.verticalCenter
                    text: "✓"
                    color: parent.labelColor
                    opacity: parent.labelOpacity
                    font.family: medium.name
                    font.weight: Font.Medium
                    font.pixelSize: view.sheetButtonPx + 3 * view.large
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: view.pointerEnabled && !!view.sheet && !view.closing
                    onPositionChanged: if (view.pointerMoved(parent, mouse.x, mouse.y)) view.sheetIndex = index
                    onClicked: { view.sheetIndex = index; view.ok(); }
                }
            }
        }
    }
}
