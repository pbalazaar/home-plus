import QtQuick 2.4

// Loads the Control Center over other apps (native/qml) with sample controls and drives it as the
// remote would, on Qt's own QML runtime with stand-ins for LG's modules (stubs/): an error in the QML
// fails here instead of on the TV, where nothing logs it. Run by tools/qml-check/run.sh.
Item {
    id: top
    width: 1920
    height: 1080

    property var failures: []
    function fail(what) { failures.push(what); console.error("qml-check: " + what); }
    function expect(ok, what) { if (!ok) fail(what); }

    // sample state, as the service sends it (control.c)
    readonly property var sample: ({
        controls: [
            { id: "power", size: "large", title: "Power Off", kind: "action", icon: "power", value: "", on: null, available: true },
            { id: "network", size: "wide", title: "Wi-Fi", kind: "opens", icon: "wifi", value: "Home Wi-Fi", on: true, available: true },
            { id: "screenOff", size: "wide", title: "Screen Off", kind: "action", icon: "screenOff", value: "", on: null, available: true },
            { id: "sound", size: "wide", title: "Sound", kind: "stepper", icon: "sound", value: "HDMI eARC", on: true, available: true },
            { id: "sleepTimer", size: "wide", title: "Sleep Timer", kind: "stepper", icon: "timer", value: "Off", on: false, available: true },
            { id: "pictureMode", size: "wide", title: "Picture", kind: "list", icon: "picture", value: "Filmmaker Mode", on: null, available: true },
            { id: "eyeComfort", size: "wide", title: "Eye Comfort", kind: "switch", icon: "eye", value: "Off", on: false, available: true },
            { id: "inputs", size: "small", title: "Inputs", kind: "list", icon: "input", value: "", on: null, available: true },
            { id: "toneMapping", size: "small", title: "Dynamic Tone Mapping", kind: "stepper", icon: "hdr", value: "Not Available", on: null, available: false },
            { id: "settings", size: "small", title: "Settings", kind: "opens", icon: "settings", value: "", on: null, available: true }
        ],
        catalog: [
            { id: "power", title: "Power Off", kind: "action", icon: "power", group: "TV", sizes: ["large", "small"], available: true, placed: true },
            { id: "soundMode", title: "Sound Mode", kind: "stepper", icon: "soundMode", group: "Picture & Sound", sizes: ["wide", "small"], available: true, placed: false },
            { id: "brightness", title: "OLED Brightness", kind: "stepper", icon: "brightness", group: "Picture & Sound", sizes: ["wide", "small"], available: true, placed: false },
            { id: "settings", title: "Settings", kind: "opens", icon: "settings", group: "Home+", sizes: ["small"], available: true, placed: true, pinned: true }
        ],
        picture: { mode: "filmMaker", label: "Filmmaker Mode", modes: [{ id: "vivid", label: "Vivid" }, { id: "filmMaker", label: "Filmmaker Mode" }] },
        inputs: [{ appId: "com.webos.app.hdmi1", label: "HDMI 1", device: "PS5", plugged: true }],
        sounds: false // QtMultimedia's sound needs a sound card: Sounds.qml is only compiled, below
    })

    Loader { id: win; anchors.fill: parent; source: Qt.resolvedUrl("../../native/qml/ControlCenter.qml") }

    property int step: 0
    property int movedTo: -1
    property int closeWait: 0
    property int logMark: 0
    property var marqueeProbe: null
    Timer {
        id: driver
        interval: 250
        repeat: true
        running: win.status === Loader.Ready || win.status === Loader.Error
        onTriggered: top.next()
    }

    function next() {
        var w = win.item, v = w ? w.view : null, s = v ? v.settings : null, r = v ? v.recents : null;
        switch (step++) {
        case 0:
            expect(win.status === Loader.Ready, "ControlCenter.qml loads: " + win.sourceComponent);
            if (!w) return finish();
            for (var f of ["ControlCenterView.qml", "SettingsPanel.qml", "RecentsStrip.qml", "Glass.qml", "FocusRing.qml", "Tint.qml", "Marquee.qml", "Sounds.qml"]) {
                var c = Qt.createComponent(Qt.resolvedUrl("../../native/qml/" + f));
                expect(c.status === Component.Ready, f + " compiles: " + c.errorString());
            }
            w.lifeCycleStatus.launch({ params: { state: JSON.parse(JSON.stringify(sample)), token: "t0ken", port: 47999, frame: "" } });
            break;
        case 1:
            expect(w.shown, "the window is shown");
            expect(!!v, "the panel is created");
            if (!v) return finish();
            expect(w.windowProperties["_WEBOS_ACCESS_POLICY_KEYS_BACK"] === "true", "Back is the panel's");
            expect(/^\d{1,2}:\d\d (AM|PM)$/.test(v.clockText()), "the clock, as Home+ writes it: " + v.clockText());
            expect(v.focusIndex === 1, "the focus starts on Wi-Fi: " + v.focusIndex);
            v.move(0, 1); expect(v.focusIndex === 2, "Down: Screen Off");
            v.move(1, 0); expect(v.focusIndex === 2, "Right at the edge: nothing that way");
            v.move(0, 1); v.move(0, 1); v.move(-1, 0);
            break;
        case 2:
            v.longPress(); expect(!!v.sheet && v.sheet.items[0].act === "edit", "holding OK: Edit Controls");
            v.back(); expect(!v.sheet, "Back closes the sheet");
            v.openList(1); expect(v.listKind === 1 && v.listItems.length === 2, "the Picture list");
            v.back(); expect(v.listKind === 0, "Back closes the list");
            break;
        case 3:
            v.longPress(); v.sheetOk(); expect(v.editing, "editing");
            v.focusIndex = 1; v.ok(); expect(v.picked === 1, "OK picks Wi-Fi up");
            v.move(0, 1); expect(v.picked === 2, "Down moves it");
            v.ok(); expect(v.picked === -1, "OK puts it down, and saves");
            // before that save is answered (the mock takes 600 ms), it's picked up and moved again
            v.focusIndex = 2; v.ok(); v.move(0, 1); movedTo = v.picked;
            expect(movedTo > 2 && order(v)[movedTo] === "network", "picked up again and moved: " + order(v).join());
            break;
        case 4:
        case 5:
        case 6:
            break; // the first save's answer comes, and must not undo the move
        case 7:
            expect(v.picked === movedTo && order(v)[movedTo] === "network", "an older answer doesn't undo a newer move: " + order(v).join());
            v.ok(); expect(v.picked === -1, "put down again");
            break;
        case 8:
        case 9:
        case 10:
            break;
        case 11:
            log(function (got) {
                var saves = got.filter(function (g) { return g.body.action === "layout"; });
                expect(saves.length === 2, "two saves: " + saves.length);
                expect(got.every(function (g) { return g.token === "t0ken"; }), "every request carries the token");
                var last = saves.length ? saves[saves.length - 1].body.controls.map(function (c) { return c.id; }) : [];
                expect(last[movedTo] === "network" && last.join() === order(v).join(), "the last save is the order on screen: " + last.join());
            });
            break;
        case 12:
            v.focusIndex = 0; v.longPress(); expect(!!v.sheet && v.sheet.cid === "power", "options for Power Off");
            v.focusIndex = 2; // the pointer moving behind the sheet
            v.sheetIndex = v.sheet.items.length - 2; expect(v.sheet.items[v.sheetIndex].act === "remove", "Remove");
            v.sheetOk();
            expect(v.find("power") < 0 && v.find("screenOff") >= 0, "Remove takes the control the sheet was for, not the one with the focus");
            v.focusIndex = v.focusCount() - 2; v.ok(); expect(v.listKind === 3 && v.gallery.length >= 2, "the + slot: the gallery, without what's placed");
            v.back(); v.focusIndex = v.focusCount() - 1; v.ok(); expect(!!v.sheet && v.sheet.items[0].act === "reset", "Reset asks first");
            v.back(); v.back(); expect(!v.editing, "Back: done editing");
            break;
        case 13: // one size: no choice of it. Wi-Fi's options are Remove and Cancel, on Cancel; Settings (one size,
            // and the only way in) has nothing to choose, and shakes
            v.longPress(); v.sheetOk();
            v.focusIndex = v.find("network"); v.longPress();
            expect(!!v.sheet && v.sheet.items.map(function (i) { return i.act; }).join() === "remove,cancel" && v.sheetIndex === 1,
                   "a control with one size: Remove and Cancel, with Cancel focused");
            v.back();
            v.focusIndex = v.find("settings"); v.longPress();
            expect(!v.sheet, "Settings: nothing to choose, no sheet");
            v.back();
            // no room: 28 units fill the seven rows, so nothing grows and nothing's added, and it says so
            v.load(filled(withValues({})));
            expect(v.placed() === 15 && v.rows === 7, "28 units: every control on the seven rows (" + v.placed() + " on " + v.rows + ")");
            v.longPress(); v.sheetOk();
            var at = v.find("inputs");
            v.focusIndex = at;
            v.openSheet("Inputs", "", [{ label: "Wide", act: "size", arg: "wide" }], 0, "inputs");
            v.sheetOk();
            expect(v.problem === "No room for it at that size" && v.rectOf(at).w === v.unit && v.placed() === 15,
                   "a size that would push one off the grid isn't taken: " + v.problem);
            v.move(1, 0); expect(v.problem === "", "what went wrong goes with the focus");
            v.add({ id: "x", title: "Extra", kind: "stepper", icon: "controls", sizes: ["wide", "small"] });
            expect(v.problem === "No room for Extra" && v.find("x") < 0, "no room to add one: it isn't added: " + v.problem);
            v.back(); expect(!v.editing, "done editing");
            break;
        case 14:
            w.lifeCycleStatus.launch({ params: {} }); // the Settings key again
            break;
        case 15:
        case 16:
            break; // it animates out
        case 17:
            expect(w.exited, "the Settings key again closes it");
            log(function (got) {
                expect(got.some(function (g) { return g.url === "/api/overlay" && g.body.event === "closed"; }), "the service hears it closed");
            });
            relaunch({ list: "inputs" }); // the Input key: a window of its own, as on the TV
            break;
        case 18:
            expect(v && v.listKind === 2 && v.listOnly, "the Input key: the inputs alone");
            if (!v) return finish();
            v.back(); expect(v.closing, "Back closes them, as they came alone");
            break;
        case 19:
        case 20:
            break; // it animates out
        case 21:
            expect(w.exited, "and it's gone");
            relaunch({});
            break;
        case 22:
            w.lifeCycleStatus.launch({ params: { again: "input" } });
            expect(v.listKind === 2 && !v.listOnly, "the Input key over the controls: their inputs");
            v.back(); expect(v.listKind === 0 && !v.closing, "Back: the controls again");
            w.lifeCycleStatus.launch({ params: { again: "input" } });
            w.lifeCycleStatus.launch({ params: { again: "input" } });
            expect(v.closing, "the Input key again, with the inputs on show: it closes");
            break;
        case 23:
        case 24:
            break;
        case 25:
            expect(w.exited, "closed");
            relaunch(null);
            win.item.lifeCycleStatus.launch({ params: { again: "input", port: 47999, token: "t0ken" } });
            expect(!win.item.view, "the Input key again, but the panel has gone: nothing opens");
            break;
        case 26:
            expect(w.exited, "and the window goes");
            relaunch({});
            win.item.lifeCycleStatus.close(undefined); // LG closes it, and gives no reason
            break;
        case 27:
        case 28:
            break; // it animates out
        case 29:
            expect(w.exited, "LG closing it without a reason closes it");
            relaunch({});
            break;
        case 30: // the TV going to sleep: no animation, hides immediately, and waits for the service to hear it closed
            w.lifeCycleStatus.close({ reason: "powerSuspend" });
            expect(!w.shown, "the window hides before telling the service it closed");
            expect(!w.exited, "the window doesn't go before the service has heard it closed");
            break;
        case 31:
            expect(w.exited, "then it goes");
            log(function (got) {
                var last = got[got.length - 1];
                expect(!!last && last.body.event === "closed", "the service heard it closed: " + JSON.stringify(last));
            });
            break;
        case 32:
            relaunch(null);
            win.item.lifeCycleStatus.launch(undefined); // a launch with nothing in it
            expect(!win.item.view, "a launch without a payload opens nothing");
            break;
        case 33:
            expect(win.item.exited, "and its window goes");
            relaunch({}); // Settings over the video
            break;
        case 34:
            v.activate(v.find("settings"));
            break;
        case 35:
            expect(!!s, "Settings' panel is made");
            if (!s) return finish();
            expect(v.listKind === 4 && v.menu() === s, "it takes the controls' place");
            expect(s.side && s.cat === 0 && s.pages.length === 7, "on its list of pages: " + s.pages.length);
            expect(s.hint.indexOf("Back closes Settings") >= 0, "the hint says what Back does: " + s.hint);
            s.move(0, 1); expect(s.cat === 1 && s.side, "Down shows the next page");
            s.move(0, -1); expect(s.cat === 0, "Up the one before");
            s.move(0, -1); expect(s.cat === 0, "Up at the top: nothing that way");
            s.move(-1, 0); expect(s.side, "Left on the list: nothing");
            s.move(1, 0); expect(!s.side && s.index === 0, "Right goes into the page");
            var first = s.rowItems.itemAt(0);
            expect(!!first && first.width > 900 && first.visible && first.opacity === 1, "its rows are drawn: " + (first ? first.width + " wide, opacity " + first.opacity : "none"));
            expect(s.hint.indexOf("change") >= 0, "the hint says Left and Right change it: " + s.hint);
            s.move(1, 0); // Right: a step on
            break;
        case 36:
            expect(s.row.value === "6 min", "Right changes the row: " + s.row.value);
            s.move(-1, 0); s.ok(); // Left, then OK: back and on again
            break;
        case 37:
            expect(!s.side, "changing a row stays on it");
            log(function (got) {
                var rows = got.filter(function (g) { return g.url === "/api/settings" && g.body.row; }).map(function (g) { return g.body.row + ":" + g.body.dir; });
                expect(rows.join() === "dimAfter:1,dimAfter:-1,dimAfter:1", "the panel asks for the row by its id: " + rows.join());
            });
            for (var i = 0; i < 7; i++) s.move(0, 1);
            expect(s.index === 7 && s.first > 0, "a long page scrolls: row " + s.index + ", first " + s.first);
            s.move(0, 1); expect(s.index === 7, "Down on the last row: nothing");
            break;
        case 38:
            s.move(-1, 0); // (it's a stepper: this changes it, and doesn't leave the page)
            expect(!s.side, "Left on a row that steps stays in the page");
            v.back(); expect(s.side, "Back: the list of pages");
            s.showPage(1); s.ok(); expect(!s.side && s.row.kind === "check", "App Tiles: into its looks");
            s.move(-1, 0); expect(s.side, "Left on a row that doesn't step: the list");
            s.ok(); s.move(0, 1); s.ok(); // Tinted
            break;
        case 39:
            expect(s.rows.length === 3 && s.row.id === "look-tinted" && s.row.on, "picking Tinted ticks it, and its colours come: " + s.rows.length);
            s.move(0, 1); expect(s.row.kind === "tint", "its colours are a row");
            s.showPage(0); s.change({ id: "refused", closes: true }, 1);
            break;
        case 40:
            expect(s.problem === "The TV didn’t do that", "what the TV refused says so: " + s.problem);
            expect(!v.closing, "and it stays open, though the row would have closed it");
            s.move(0, 1); expect(s.problem === "", "and that goes with the focus");
            v.keysTakeOver();
            expect(!v.pointerMoved(v, 100, 100), "a pointer lying still takes no focus");
            expect(!v.pointerMoved(v, 124, 118), "thirty pixels of hand movement leave keys in charge");
            expect(v.pointerMoved(v, 140, 100), "forty pixels enable pointing");
            expect(v.pointerMoved(v, 141, 100), "and keeps it");
            v.keysTakeOver(); expect(!v.pointerMoved(v, 141, 100), "until an arrow takes it back");
            expect(!v.pointerMoved(v, 165, 118), "thirty pixels after an arrow leave keys in charge");
            expect(v.pointerMoved(v, 181, 100), "forty pixels after an arrow restore pointing");
            v.back(); expect(v.listKind === 0 && !v.closing, "Back from the list: the controls");
            v.back(); expect(v.closing, "Back again closes it");
            break;
        case 41:
        case 42:
            break; // it animates out
        case 43:
            expect(w.exited, "closed");
            relaunch({}); // the Accessibility tile: that page, with what it changes following at once
            break;
        case 44:
            v.openSettings("accessibility");
            break;
        case 45:
            expect(v.listKind === 4 && !s.side && s.page.id === "accessibility", "Accessibility opens on its page: " + s.page.id);
            s.ok(); s.move(0, 1); s.ok();
            break;
        case 46:
            expect(v.still, "Reduce Motion applies at once");
            expect(v.solid, "and Reduce Transparency");
            expect(v.cc.reduceMotion === true, "and it's kept for the panel's next answers");
            s.ok(); s.move(0, -1); s.ok(); // and back
            s.showPage(s.pageOf("about")); s.ok(); // About, a short list (its lines take the room), for the step after: laid out by then
            break;
        case 47:
            expect(!v.still && !v.solid, "turned off again too");
            expect(v.cc.frame !== "", "and frames it opened without start: the glass shows the picture again");
            var edge = s.shown - 1; // the last row on show, with more below
            expect(s.page.id === "about" && s.shown < 5 && s.shown < s.rows.length, "About's rows don't all fit: " + s.shown + " of " + s.rows.length);
            expect(s.rowItems.itemAt(edge).opacity < 0.5, "the row at the list's edge dims while more lie beyond: " + s.rowItems.itemAt(edge).opacity);
            for (var d = 0; d < edge; d++) s.move(0, 1);
            expect(s.index === edge && s.first === 0, "the focus reaches it before the list moves: row " + s.index + ", first " + s.first);
            expect(s.rowItems.itemAt(edge).opacity === 1, "and the row in focus is drawn in full there too: " + s.rowItems.itemAt(edge).opacity);
            s.showPage(3); s.ok();
            expect(s.row.kind === "home" && s.hint.indexOf("OK opens Home+") >= 0, "a row that leaves the video says so: " + s.hint);
            expect(s.page.body.split("\n").length === 2, "the page's words");
            s.ok();
            expect(v.closing, "it closes");
            break;
        case 48:
            break;
        case 49:
            if (v && v.closing && !w.exited && ++closeWait < 3) step--; // software Mesa blur can add a frame while animating out
            break;
        case 50:
            expect(w.exited, "closed");
            log(function (got) {
                expect(got.some(function (g) { return g.body.event === "open" && g.body.target === "accounts"; }), "and Home+ opens on that page");
            });
            relaunch({}); // LG's settings apps
            break;
        case 51:
            v.openSettings("");
            break;
        case 52:
            s.showPage(4); s.ok(); s.ok();
            expect(v.closing, "OK on an app closes it");
            break;
        case 53:
        case 54:
            break;
        case 55:
            log(function (got) {
                expect(got.some(function (g) { return g.body.event === "open" && g.body.app === "com.palm.app.settings"; }), "and opens the app");
            });
            relaunch({}); // Recents
            break;
        case 56:
            v.openRecents();
            v.back(); v.openRecents(); // Back and open again, before the first answer
            break;
        case 57:
            expect(!!r, "Recents' strip is made");
            if (!r) return finish();
            expect(v.listKind === 5 && v.menu() === r, "it takes the controls' place");
            expect(r.count === 3, "an older opening's answer adds no cards of its own: " + r.count);
            expect(r.index === 1, "the focus starts on the app before the one in front: " + r.index);
            r.move(1, 0); expect(r.index === 2, "Right picks the next");
            r.move(1, 0); expect(r.index === 2, "Right on the last: nothing");
            r.move(0, -1); // Up closes it
            break;
        case 58:
            break; // it flies off
        case 59:
            expect(r.index === 1, "closed, the focus moves on: " + r.index);
            log(function (got) {
                expect(got.some(function (g) { return g.url === "/api/close" && g.body.id === "hdmi1"; }), "Up closes that app");
            });
            r.move(0, 1); expect(r.closeAll, "Down reaches Close All");
            r.move(1, 0); expect(r.closeAll, "and stays there");
            r.ok(); expect(!!v.sheet && v.sheet.items[0].act === "closeAll" && v.sheetIndex === 1, "Close All asks first, on Cancel");
            v.back(); expect(!v.sheet && v.listKind === 5, "Back: Recents again");
            r.ok(); v.sheetIndex = 0; v.ok();
            break;
        case 60:
            break; // they fly off
        case 61:
            log(function (got) {
                expect(got.some(function (g) { return g.url === "/api/close" && g.body.all === true; }), "Close All closes them all");
            });
            break;
        case 62:
            break; // nothing left to show
        case 63:
            expect(v.listKind === 0, "with none left, the controls again");
            v.openRecents();
            break;
        case 64:
            expect(r.index === 1, "open again: " + r.index);
            r.ok();
            expect(v.closing, "OK on an app closes it");
            break;
        case 65:
        case 66:
            break;
        case 67:
            log(function (got) {
                expect(got.some(function (g) { return g.body.event === "open" && g.body.app === "stremio"; }), "and opens the app");
            });
            relaunch({}); // the app in front: OK only closes the strip
            break;
        case 68:
            v.openRecents();
            break;
        case 69:
            r.move(-1, 0); r.ok();
            expect(v.closing, "OK on the app in front closes it");
            break;
        case 70:
        case 71:
            break;
        case 72:
            log(function (got) {
                expect(!got.some(function (g) { return g.body.event === "open" && g.body.app === "youtube"; }), "and asks nothing of the service");
            });
            relaunch({}); // Home Button, with Home Chooser: its question opens under the panel
            break;
        case 73:
            v.openSettings("remote");
            break;
        case 74:
            expect(s.page.id === "remote" && !s.side && s.row.id === "homeButton", "the Remote page, on Home Button: " + s.row.id);
            s.ok();
            expect(!v.closing, "OK on it waits for the service");
            break;
        case 75:
            expect(v.closing, "which has asked Home Chooser: the panel closes");
            log(function (got) {
                var asked = got.filter(function (g) { return g.url === "/api/settings" && g.body.row === "homeButton"; });
                expect(asked.length === 1 && asked[0].body.dir === 1 && !("closes" in asked[0].body), "the panel asks for the row as for any other: " + JSON.stringify(asked));
            });
            break;
        case 76:
        case 77:
            break;
        case 78:
            expect(w.exited, "closed");
            // another language: the service sends the panel its own words with the launch (overlay.c: overlay_words)
            relaunch({ words: { "Control Center": "Kontrollzentrum", "Edit Controls": "Steuerelemente bearbeiten", "Cancel": "Abbrechen",
                                "No room for %s": "Für %1$s ist kein Platz", "%s is off": "%1$s ist zu 100 %% aus, %1$s!", "AM": "vorm.", "PM": "nachm.",
                                "OK or → opens  ·  Back closes Settings": "OK oder → öffnet  ·  Zurück schließt die Einstellungen" } });
            break;
        case 79:
            expect(v.tr("Cancel") === "Abbrechen", "a text is said in the language: " + v.tr("Cancel"));
            expect(v.tr("Reset") === "Reset" && v.tr("toString") === "toString", "and one the language lacks, in English");
            expect(v.tr("No room for %s", "Sound $& Mode") === "Für Sound $& Mode ist kein Platz", "a name fills the placeholder, as it is: " + v.tr("No room for %s", "Sound $& Mode"));
            expect(v.tr("%s is off", "HDMI 1") === "HDMI 1 ist zu 100 % aus, HDMI 1!", "each time the translation has it, and a %% is a percent sign: " + v.tr("%s is off", "HDMI 1"));
            expect(/^\d{1,2}:\d\d (vorm\.|nachm\.)$/.test(v.clockText()), "the clock says AM and PM in the language: " + v.clockText());
            v.longPress();
            expect(!!v.sheet && v.sheet.title === "Kontrollzentrum" && v.sheet.items.map(function (i) { return i.label; }).join() === "Steuerelemente bearbeiten,Abbrechen",
                   "a sheet is in the language: " + (v.sheet ? v.sheet.title : "none"));
            v.back();
            v.openSettings("");
            break;
        case 80:
            expect(!!s && s.hint === "OK oder → öffnet  ·  Zurück schließt die Einstellungen", "Settings' hint too: " + (s ? s.hint : "no panel"));
            v.back(); v.back(); expect(v.closing, "Back closes it");
            break;
        case 81:
        case 82:
            break;
        case 83:
            expect(w.exited, "closed");
            // Edge-case scenarios: Input key during edit/sheet/closing, Picture Mode async back race,
            // dynamic component failure reporting, hold-OK / canLongPress, empty controls/lists,
            // Settings tint bounds / empty page / open race / c.closes queue clear, Recents Reduce Motion, Marquee.
            relaunch({});
            break;
        case 84:
            // Picture Mode list fade-out keeps title (lastListKind) and async listOk() after Back does not hijack listKind
            v.openList(1);
            expect(v.listKind === 1 && v.lastListKind === 1, "Picture Mode sets lastListKind=1");
            v.listOk(); // sends async pictureMode request
            v.back();
            expect(v.listKind === 0 && v.lastListKind === 1, "Back closes Picture Mode while keeping lastListKind=1 for fade-out");
            // canLongPress() only applies on tiles in normal/edit grid, not in sheets/lists/picked/+
            expect(v.canLongPress(), "canLongPress on normal tile");
            v.longPress();
            expect(!!v.sheet && !v.canLongPress(), "canLongPress false while sheet open");
            v.sheetOk(); // enters edit mode
            expect(v.editing && v.canLongPress(), "canLongPress true on tile in edit mode");
            v.focusIndex = v.focusCount() - 2; // + slot
            expect(!v.canLongPress(), "canLongPress false on + slot");
            v.focusIndex = 1; v.ok(); // pick Wi-Fi
            expect(v.picked === 1 && !v.canLongPress(), "canLongPress false while picked");
            // Input key while editing + picked + sheet open cleans up sheet, drops picked, exits editing
            v.openSheet("Temp", "", [{ label: "Cancel", act: "cancel" }], 0);
            w.lifeCycleStatus.launch({ params: { again: "input" } });
            expect(!v.sheet && v.picked === -1 && !v.editing && v.listKind === 2 && v.lastListKind === 2,
                   "Input key clears sheet/picked/editing and opens Inputs");
            // sheetOk() when sheet is already null is a safe no-op
            v.sheetOk();
            // Dynamic component load failure reports to service /api/log
            expect(v.make("MissingPanel.qml") === null, "missing dynamic component returns null");
            break;
        case 85:
            // Picture Mode async callback from case 84 has arrived by now: must NOT have yanked us out of Inputs (listKind=2)
            expect(v.listKind === 2, "stale Picture Mode answer didn't yank listKind back to 1: " + v.listKind);
            log(function (got) {
                expect(got.some(function (g) { return g.url === "/api/log" && g.body.message && g.body.message.indexOf("MissingPanel.qml") >= 0; }),
                       "dynamic component failure reported to /api/log");
            });
            // Input key while closing must not mutate listKind
            v.back();
            expect(v.listKind === 0, "Back from Inputs returns to grid");
            v.close();
            w.lifeCycleStatus.launch({ params: { again: "input" } });
            expect(v.closing && v.listKind === 0, "Input key while closing doesn't reopen Inputs");
            break;
        case 86:
        case 87:
            break;
        case 88:
            expect(w.exited, "closed");
            // Empty controls, empty picture modes, empty inputs
            relaunch({ state: { controls: [], catalog: sample.catalog, picture: { mode: "", modes: [] }, inputs: [], sounds: false } });
            break;
        case 89:
            expect(v.focusCount() === 0, "empty controls: focusCount is 0");
            v.openList(1); v.ok(); v.back();
            v.openList(2); v.ok(); v.back();
            v.longPress(); v.sheetOk();
            expect(v.editing && v.focusCount() === 2 && v.focusIndex === 0, "empty controls edit mode focuses + slot");
            v.move(0, 1); expect(v.focusIndex === 1, "Down from + reaches Reset");
            v.back(); expect(!v.editing, "Back exits edit mode on empty controls");
            // Open Settings -> test tint bounds, empty page, open() race, and c.closes queue clearing
            v.openSettings("display");
            v.openSettings("tiles"); // second open before first finishes: latest must win
            break;
        case 90:
            expect(!!s && s.page.id === "tiles" && !s.side, "Settings open() race: latest request wins (" + (s ? s.page.id : "none") + ")");
            // Switch to tint row (Tinted is already active from case 38)
            var tintRow = s.rowOf("tint");
            expect(tintRow >= 0, "tint row present on App Tiles");
            s.index = tintRow;
            log(function (got) { logMark = got.length; });
            break;
        case 91:
            // At colour 0, Left stays in pane and sends no redundant API call; Right steps to colour 1
            s.move(-1, 0);
            expect(!s.side && s.row.on === 0, "Left at first tint colour stays on tint row");
            s.move(1, 0);
            break;
        case 92:
            expect(s.row.on === 1, "Right stepped tint to colour 1: " + s.row.on);
            // At last colour (1), Right sends no redundant API call
            s.move(1, 0);
            // Empty page guard: enter() on a page with no rows keeps side=true
            s.pages = [{ id: "empty", name: "Empty", about: "", body: "", rows: [] }];
            s.showPage(0);
            s.enter();
            expect(s.side && s.rows.length === 0, "enter() on empty Settings page stays on sidebar");
            // c.closes clears any queued changes behind it
            s.change({ id: "homeButton", closes: true }, 1);
            s.change({ id: "dimAfter", closes: false }, 1);
            break;
        case 93:
            expect(v.closing && s.changes.length === 0, "c.closes clears queued Settings changes and closes panel");
            log(function (got) {
                var after = got.slice(logMark);
                var tints = after.filter(function (g) { return g.url === "/api/settings" && g.body.row === "tint"; });
                expect(tints.length === 1 && tints[0].body.dir === 1, "tint edge presses sent no redundant API calls: " + JSON.stringify(tints));
                expect(!after.some(function (g) { return g.url === "/api/settings" && g.body.row === "dimAfter"; }),
                       "queued change after c.closes was dropped");
            });
            break;
        case 94:
        case 95:
            break;
        case 96:
            expect(w.exited, "closed");
            // Recents with Reduce Motion (still === true): gone() index shift + closeEverything() removes every card + empty timer stopped on reopen
            var stillState = JSON.parse(JSON.stringify(sample));
            stillState.reduceMotion = true;
            relaunch({ state: stillState });
            break;
        case 97:
            expect(v.still, "Reduce Motion active");
            v.openRecents();
            break;
        case 98:
            expect(!!r && r.count === 3 && r.index === 1, "Recents opened under Reduce Motion: count=" + (r ? r.count : -1));
            // Removing card 0 while focus is on card 2 must shift focus to index 1 (same app)
            r.index = 2;
            r.gone("youtube");
            expect(r.count === 2 && r.index === 1, "removing card before focus preserves focused card (count=" + r.count + ", index=" + r.index + ")");
            // Close All under Reduce Motion (duration 0, synchronous gone()) must remove ALL remaining cards without skipping
            r.closeEverything();
            break;
        case 99:
            expect(r.count === 0, "closeEverything() under Reduce Motion removed all cards: " + r.count);
            // Reopen immediately (before 500 ms empty timer fires): empty timer must be cancelled
            r.open();
            break;
        case 100:
        case 101:
            break; // wait past 500 ms empty timer
        case 102:
            expect(v.listKind === 5 && r.count === 3, "reopening Recents cancelled stale empty timer: listKind=" + v.listKind + ", count=" + r.count);
            // Marquee: overflows, layer.enabled respects visibility, text change resets off
            var mc = Qt.createComponent(Qt.resolvedUrl("../../native/qml/Marquee.qml"));
            marqueeProbe = mc.createObject(top, { width: 80, text: "A very long control title that overflows", running: true });
            expect(!!marqueeProbe && marqueeProbe.overflows && marqueeProbe.layer.enabled, "Marquee overflows and enables layer when visible");
            marqueeProbe.visible = false;
            expect(!marqueeProbe.layer.enabled, "Marquee disables layer when hidden");
            marqueeProbe.visible = true;
            marqueeProbe.off = 25;
            marqueeProbe.text = "Short";
            expect(!marqueeProbe.overflows && marqueeProbe.off === 0, "Marquee resets off and overflows on short text");
            marqueeProbe.destroy();
            marqueeProbe = null;
            // Immediate powerSuspend before 16 ms shown timer: window hides immediately and never sends opened after closed
            log(function (got) { logMark = got.length; });
            break;
        case 103:
            relaunch({});
            win.item.lifeCycleStatus.close({ reason: "powerSuspend" });
            expect(!win.item.shown, "immediate powerSuspend hides window at once");
            break;
        case 104:
            expect(win.item.exited, "immediate powerSuspend exited");
            log(function (got) {
                var after = got.slice(logMark);
                var closedAt = -1, openedAt = -1;
                for (var k = 0; k < after.length; k++) {
                    if (after[k].url === "/api/overlay" && after[k].body.event === "closed") closedAt = k;
                    if (after[k].url === "/api/overlay" && after[k].body.event === "opened") openedAt = k;
                }
                expect(closedAt >= 0 && (openedAt < 0 || openedAt < closedAt), "shown timer did not send opened after closed");
            });
            relaunch({});
            break;
        case 105:
            // A half-width control immediately below must win over a more distant centred one.
            var boxes = [{ x: 0, y: 0, w: 200, h: 100 }, { x: 0, y: 110, w: 95, h: 90 }, { x: 0, y: 215, w: 200, h: 90 }];
            expect(v.nearest(3, function (i) { return boxes[i]; }, 0, 0, 1) === 1, "Down reaches the adjacent control");
            v.openSettings("remote");
            break;
        case 106:
            w.call("settings", { current: true }, function (state) { s.load(state); });
            break;
        case 107:
            expect(s.illustrated && s.shown === 6 && s.row.page === "homeButton", "Remote & Startup fits without scrolling");
            s.move(0, 1);
            expect(s.row.id === "startupHome" && s.row.kind === "step", "startup changes here");
            s.showPage(s.pageOf("accessibility")); s.enter();
            expect(s.illustrated && s.shown === 6 && s.rows.length === 8 && s.row.page === "presets", "six accessibility sections plus two quick toggles");
            v.follow({ sounds: false, highContrast: true, largeText: 1, strongFocus: true, reduceMotion: true,
                       spoken: true, slowRepeat: true, pointerOff: true, holdMs: 1000 });
            s.move(0, 1);
            v.run({ action: "refresh" }); // a fresh control state must retain the preferences
            break;
        case 108:
            expect(v.strong && v.solid && v.still && s.shown === 4 && s.catFit === 8, "large text reflows both panes");
            expect(v.pressMs === 1000 && !v.pointerEnabled && !v.pointerMoved(v, 800, 900), "hold and pointer options");
            expect(v.allowArrow(false, 0) && !v.allowArrow(true, 200) && v.allowArrow(true, 250) && v.allowArrow(false, 255),
                   "slow repeat leaves individual presses alone");
            expect(v.announcement.indexOf("Text & Display") === 0, "announces the new selection");
            break;
        case 109:
            log(function (got) {
                var spoken = got.filter(function (g) { return g.url === "/api/speak"; });
                expect(spoken.length === 1 && spoken[0].body.text.indexOf("Text & Display") === 0, "only the settled focus was spoken");
            });
            for (var n = 0; n < 4; n++) s.move(0, 1);
            expect(s.row.page === "audioHints" && s.first === 2 && s.rowItems.itemAt(5).visible, "sixth row reachable with large text");
            s.move(0, 1); s.move(0, 1);
            expect(s.row.id === "reduceTransparency" && s.row.kind === "step" && s.first === 4, "in-place quick toggles stay reachable at bottom");
            s.showPage(s.pageOf("about"));
            expect(s.catFirst === 1, "the last category scrolls into view");
            s.showPage(s.pageOf("remote")); s.enter();
            v.follow({ sounds: false, largeText: 2, pointerSpeed: -1, hideHints: true });
            expect(!v.announcement && v.pointerTravel === 80 && s.shown >= 3, "extra large type, speech off, less sensitive pointer");
            v.follow({ sounds: false, pointerSpeed: 1 });
            expect(v.pointerTravel === 20, "more sensitive pointer");
            for (var m = 0; m < 4; m++) s.move(0, 1);
            expect(s.row.page === "remoteGuide", "Learn Your Remote opens its own page");
            s.ok();
            expect(v.closing, "handoff closes the panel");
            break;
        case 110:
            log(function (got) {
                expect(got.some(function (g) { return g.url === "/api/overlay" && g.body.target === "remoteGuide"; }),
                       "sent the remote guide target to the launcher");
            });
            break;
        case 111: // Reduce Motion again: Up on a card closes that app. Its card is gone at once (the fly takes no time),
            // and the app asked to close was the next one's, or none for the last card
            var calm = JSON.parse(JSON.stringify(sample));
            calm.reduceMotion = true;
            relaunch({ state: calm });
            break;
        case 112:
            v.openRecents();
            break;
        case 113:
            expect(v.still && !!r && r.count === 3 && r.index === 1, "Recents under Reduce Motion, on Stremio: " + (r ? r.count + ", " + r.index : "none"));
            if (!r) return finish();
            r.move(0, -1); // Up closes Stremio, the one in the middle
            expect(r.count === 2 && r.index === 1, "its card is gone at once: " + r.count + ", " + r.index);
            break;
        case 114: // (a step later: two requests sent together may reach the mock in either order)
            r.move(0, -1); // and HDMI 1, now the last
            expect(r.count === 1 && r.index === 0, "and the last one's: " + r.count + ", " + r.index);
            break;
        case 115:
            log(function (got) {
                var closes = got.filter(function (g) { return g.url === "/api/close" && !g.body.all; }).slice(-2);
                expect(closes.length === 2 && closes[0].body.id === "stremio" && closes[1].body.id === "hdmi1",
                       "with Reduce Motion, Up closes the app it was on: " + JSON.stringify(closes.map(function (g) { return g.body; })));
            });
            break;
        case 116: // it opened with the last state the service knew; the TV's own is the answer to "opened"
            v.close();
            w.call("test", { opened: withValues({ network: "Another Wi-Fi", inputs: ["HDMI 1", "HDMI 2"] }) });
            break;
        case 117:
            relaunch({});
            expect(win.item.view.focusedText() === "Wi-Fi. Home Wi-Fi", "it opens with what it's given: " + win.item.view.focusedText());
            break;
        case 118:
            expect(v.focusIndex === 1 && v.focusedText() === "Wi-Fi. Another Wi-Fi", "and has the TV's own a moment later, in place: " + v.focusedText());
            expect(v.cc.frame === "" && v.cc.sounds === false, "with what only the opening said");
            // OK on a control: its new value as soon as the TV has taken it, then what else changed with it
            w.call("test", { control: [{ ms: 20, state: quick({ eyeComfort: "On" }) }, { ms: 300, state: withValues({ eyeComfort: "On", network: "A third Wi-Fi" }) }] });
            v.focusIndex = v.find("eyeComfort");
            break;
        case 119:
            v.ok();
            break;
        case 120:
            expect(v.focusedText() === "Eye Comfort. On", "a control's new value at once: " + v.focusedText());
            break;
        case 121:
        case 122:
            break;
        case 123:
            v.focusIndex = v.find("network");
            expect(v.focusedText() === "Wi-Fi. A third Wi-Fi", "then the state after it: " + v.focusedText());
            log(function (got) {
                var asked = got.filter(function (g) { return g.url === "/api/control"; }).slice(-2);
                expect(asked.length === 2 && asked[0].body.quick === true && asked[0].body.value === "eyeComfort" && asked[1].body.action === "state",
                       "asked for quick, then the state: " + JSON.stringify(asked.map(function (g) { return g.body; })));
            });
            // pressed twice, the first answered last: the second's value stays
            w.call("test", { control: [{ ms: 500, state: quick({ sleepTimer: "10 min" }) }, { ms: 20, state: quick({ sleepTimer: "20 min" }) },
                                       { ms: 20, state: withValues({ sleepTimer: "20 min" }) }, { ms: 20, state: withValues({ sleepTimer: "20 min" }) }] });
            v.focusIndex = v.find("sleepTimer");
            break;
        case 124:
            v.ok();
            break;
        case 125:
            v.ok();
            break;
        case 126:
        case 127:
            break;
        case 128:
            expect(v.focusedText() === "Sleep Timer. 20 min", "an older answer doesn't undo a newer one: " + v.focusedText());
            v.openList(2);
            expect(v.listItems.length === 1, "its inputs: " + v.listItems.length);
            v.take(withValues({ inputs: ["HDMI 4", "HDMI 1"] }), v.edits);
            expect(v.listItems.length === 2 && v.listItems[v.listIndex].label === "HDMI 1 · PS5", "a new state changes the list on show, the focus on the same input: " + v.listIndex);
            v.back();
            // the Settings key again closes it, and it's gone once it's out of sight, before the animation's end
            w.lifeCycleStatus.launch({ params: { again: "settings" } });
            expect(v.closing && w.shown, "the Settings key again closes it");
            v.shown = 0.5;
            expect(w.shown, "on show while any of it can be seen");
            v.shown = 0.01;
            expect(!w.shown, "out of sight, the window goes");
            break;
        case 129:
            expect(w.exited, "closed");
            log(function (got) {
                var last = got.filter(function (g) { return g.body.event === "closed"; });
                expect(!last[last.length - 1].body.gone, "and says so");
            });
            relaunch();
            win.item.lifeCycleStatus.launch({ params: { again: "settings", token: "t0ken", port: 47999 } });
            break;
        case 130:
            log(function (got) {
                var last = got.filter(function (g) { return g.body.event === "closed"; });
                expect(last[last.length - 1].body.gone === true, "a key again with no panel there: the service is told, and opens one");
            });
            // a control the TV takes long over, and another used meanwhile: the state read before the slow one was done
            // isn't the last word (the panel stayed on it until the next press)
            w.call("test", { control: [{ ms: 900, state: quick({ sound: "TV Speaker" }) }, { ms: 20, state: quick({ sleepTimer: "10 min" }) },
                                       { ms: 20, state: withValues({ sleepTimer: "10 min" }) },
                                       { ms: 20, state: withValues({ sleepTimer: "10 min", sound: "TV Speaker", network: "A fourth Wi-Fi" }) }] });
            break;
        case 131:
            relaunch({});
            break;
        case 132:
            v.focusIndex = v.find("sound");
            v.ok();
            break;
        case 133:
            v.focusIndex = v.find("sleepTimer");
            v.ok();
            break;
        case 134:
            expect(v.focusedText() === "Sleep Timer. 10 min" && says(v, "sound") === "HDMI eARC", "the quick one shows while the slow one is on its way: " + v.focusedText());
            break;
        case 135:
        case 136:
        case 137:
            break;
        case 138:
            expect(says(v, "sound") === "TV Speaker" && says(v, "network") === "A fourth Wi-Fi", "the slow one done, the TV's state is asked for again: " + says(v, "sound"));
            // the same with its answer in full, as when the service has no state to put the change in
            w.call("test", { control: [{ ms: 700, state: withValues({ sound: "HDMI ARC" }) }, { ms: 20, state: withValues({ sound: "TV Speaker", sleepTimer: "20 min" }) },
                                       { ms: 20, state: withValues({ sound: "HDMI ARC", sleepTimer: "20 min" }) }] });
            break;
        case 139:
            v.focusIndex = v.find("sound");
            v.ok();
            break;
        case 140:
            v.focusIndex = v.find("sleepTimer");
            v.ok();
            break;
        case 141:
            expect(v.focusedText() === "Sleep Timer. 20 min" && says(v, "sound") === "TV Speaker", "answered in full: " + v.focusedText());
            break;
        case 142:
        case 143:
            break;
        case 144:
            expect(says(v, "sound") === "HDMI ARC", "one in full that's late isn't shown, so it's asked for: " + says(v, "sound"));
            // OK before the TV's own state is in, and refused: that state still comes
            v.close();
            w.call("test", { opened: withValues({ network: "Another Wi-Fi" }), openedMs: 700,
                             control: [{ ms: 20, state: { returnValue: false } }, { ms: 20, state: withValues({ network: "Another Wi-Fi" }) }] });
            break;
        case 145:
            relaunch({});
            break;
        case 146:
            v.focusIndex = v.find("sleepTimer");
            v.ok();
            break;
        case 147:
            break;
        case 148:
            expect(v.problem !== "" && says(v, "network") === "Another Wi-Fi", "refused, it says so and shows how the TV is: " + says(v, "network"));
            break;
        case 149: // the orders below are too fine for the clock: the panel's requests are held here, each answered in its turn
            ownStateFromBefore(v);
            noRoomMeanwhile(v);
            anyOrder(v);
            break;
        case 150:
            finish();
            break;
        }
    }

    // What the panel asks of the TV from here on waits in the list this gives, until the check answers it (done)
    function hold(v) {
        var asked = [];
        v.host = { call: function (what, body, done) { if (what === "control") asked.push({ body: body, done: done }); } };
        return asked;
    }

    // The TV's own state isn't the last word when something else was done after it was read
    function ownStateFromBefore(v) {
        var asked = hold(v);
        v.take(withValues({}), v.edits);
        press(v, "sound"); // a slow one, and a later one answered in full: the slow one is done, and answered, in between
        press(v, "sleepTimer");
        asked[0].done(quick({ sound: "TV Speaker" }));
        expect(says(v, "sound") === "TV Speaker" && asked.length === 2, "the slow one is done, with one more on its way: " + says(v, "sound"));
        asked[1].done(withValues({ sleepTimer: "10 min" }));
        expect(asked.length === 3 && asked[2].body.action === "state", "that one's state was read before the slow one was done: it's asked for again");
        if (asked.length < 3) return;
        asked[2].done(withValues({ sound: "TV Speaker", sleepTimer: "10 min" }));
        expect(says(v, "sound") === "TV Speaker" && asked.length === 3, "and the slow one's value is on show: " + says(v, "sound"));
        press(v, "sleepTimer");
        asked[3].done(withValues({ sound: "TV Speaker", sleepTimer: "20 min" }));
        expect(says(v, "sleepTimer") === "20 min" && asked.length === 4, "that's settled: the next one answered in full is the last word again");
    }

    // No room for one more, or for one at another size: the list is as it was, so an answer on its way still has it
    function noRoomMeanwhile(v) {
        var asked = hold(v);
        v.take(filled(withValues({})), v.edits);
        press(v, "sound");
        v.add({ id: "x", title: "Extra", kind: "stepper", icon: "controls", sizes: ["wide", "small"] });
        v.openSheet("Inputs", "", [{ label: "Wide", act: "size", arg: "wide" }], 0, "inputs");
        v.sheetOk();
        expect(asked.length === 1 && v.problem === "No room for it at that size", "nothing to save: " + v.problem);
        asked[0].done(filled(withValues({ sound: "TV Speaker" })));
        expect(says(v, "sound") === "TV Speaker", "the control's answer is shown, though there was no room for something else meanwhile: " + says(v, "sound"));
    }

    // A TV with three controls, the second of which changes the third (as native/test/state_test.c's, for the launcher).
    // They're pressed and moved at random, and what's asked of it is done, read and answered in any order, now and then
    // refused, or answered in full. Whenever everything is answered, what's on show is how the TV is.
    function anyOrder(v) {
        var tv = { c0: 0, c1: 0, c2: 0 }, known = { c0: 0, c1: 0, c2: 0 }, list = ["c0", "c1", "c2"];
        var asked = hold(v), dice = 129, wrong = [], settled = 0; // (129: without `owed` in run() it goes wrong 14 times from there)
        function roll(sides) { dice = dice * 48271 % 2147483647; return dice % sides; }
        function state(values, isQuick) {
            return { quick: isQuick, controls: list.map(function (id) {
                return { id: id, size: "small", title: id, kind: "stepper", icon: "timer", value: String(values[id]), on: null, available: true };
            }) };
        }
        function next() { // one of those on their way, whichever, goes a step further
            var i = roll(asked.length), r = asked[i], b = r.body;
            if (r.refused === undefined) { r.refused = b.action !== "state" && !roll(12); r.full = b.action !== "run" || roll(3) > 0; }
            if (!r.refused && b.action !== "state" && !r.did) { // the TV does it
                r.did = true;
                if (b.action === "layout") list = b.controls.map(function (c) { return c.id; });
                else known[b.value] = ++tv[b.value];
                if (b.value === "c1") tv.c2 += 10;
                if (!r.full) r.says = state(known, true);
            } else if (!r.refused && !r.says) { // how it is, is read
                r.says = state(tv, false);
                for (var id in tv) known[id] = tv[id];
            } else if (!roll(3)) { // it's answered (an answer can be long on its way)
                asked.splice(i, 1);
                r.done(r.refused ? { returnValue: false } : r.says);
            }
        }
        v.take(state(tv, false), v.edits);
        for (var k = 0; k < 900; k++) {
            if (asked.length && roll(2)) next();
            if (v.picked >= 0 && roll(3)) {
                v.move(roll(2) ? 1 : -1, 0);
            } else {
                if (v.picked < 0) { v.editing = !roll(8); v.focusIndex = roll(3); }
                v.ok(); // pressed, picked up, or put down
            }
            if (v.picked >= 0 || roll(3)) continue;
            while (asked.length) next();
            settled++;
            var shows = order(v).map(function (id) { return id + " " + says(v, id); }).join(), is = list.map(function (id) { return id + " " + tv[id]; }).join();
            if (shows !== is) wrong.push(shows + " (it's " + is + ")");
        }
        expect(settled > 150 && !wrong.length, wrong.length + " of the " + settled + " times everything is answered, what's on show isn't how the TV is: " + wrong[0]);
    }

    function press(v, id) { v.focusIndex = v.find(id); v.ok(); }

    function withValues(values) { // the sample, with other values (inputs: the ports)
        var state = JSON.parse(JSON.stringify(sample));
        state.controls.forEach(function (c) { if (typeof values[c.id] === "string") c.value = values[c.id]; });
        if (values.inputs) state.inputs = values.inputs.map(function (name) {
            return { appId: "com.webos.app." + name.toLowerCase().replace(" ", ""), label: name, device: name === "HDMI 1" ? "PS5" : "", plugged: true };
        });
        return state;
    }
    function filled(state) { // ...with more controls, until the grid is full: 28 units, seven rows
        ["soundMode", "brightness", "energySaving", "gameOptimizer"].forEach(function (id) {
            state.controls.push({ id: id, size: "wide", title: id, kind: "stepper", icon: "controls", value: "", on: null, available: true });
        });
        state.controls.push({ id: "recents", size: "small", title: "Recents", kind: "opens", icon: "recents", value: "", on: null, available: true });
        return state;
    }
    function quick(values) { // the same, as the service answers an action at once
        var state = withValues(values);
        state.quick = true;
        return state;
    }

    function relaunch(extra) { // a new window (LG's compositor makes one each time), launched with the sample and `extra`
        win.source = "";
        win.source = Qt.resolvedUrl("../../native/qml/ControlCenter.qml");
        if (!extra) return;
        var params = { state: JSON.parse(JSON.stringify(sample)), token: "t0ken", port: 47999, frame: "" };
        for (var k in extra) params[k] = extra[k];
        win.item.lifeCycleStatus.launch({ params: params });
    }

    function says(v, id) { // what a control says
        var c = v.cc.controls.filter(function (o) { return o.id === id; })[0];
        return c ? c.value : "";
    }

    function order(v) { // the controls' ids, in order
        var ids = [];
        for (var k = 0; v.idAt(k); k++) ids.push(v.idAt(k));
        return ids;
    }

    function log(then) { // what the mock API got
        var x = new XMLHttpRequest();
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE) return;
            var got = [];
            try { got = JSON.parse(x.responseText); } catch (e) { fail("the mock API's log: " + x.responseText); }
            then(got);
        };
        x.open("GET", "http://127.0.0.1:47999/log");
        x.send();
    }

    function finish() {
        driver.stop();
        console.log(failures.length ? "qml-check: " + failures.length + " failed" : "qml-check: ok");
        Qt.exit(failures.length ? 1 : 0);
    }
}
