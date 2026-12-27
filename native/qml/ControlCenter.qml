import QtQuick 2.4
import SystemUIComponent 1.0

// Home+'s Control Center over other apps. LG's compositor runs this file as a system UI, an
// overlay like LG's own Quick Settings, when the remote's Settings key is pressed and Home+ isn't
// in front: the service opens it (systemUIManager/launch) with the controls' state in its params,
// and the video underneath keeps playing. A second launch (the Settings key again: {again: "settings"})
// closes it. The remote's Input key opens it on its inputs alone ({list: "inputs"}); again ({again:
// "input"}), it turns an open panel to its inputs, or closes it if they're on show.
// The panel itself is ControlCenterView.qml, loaded here so that a mistake in it can't take
// anything else down: it's reported, and the service opens LG's Quick Settings instead. Settings and
// Recents open in it, over what's playing too.
StarfishSystemUIWindow {
    id: root

    property Item view: null

    // Home+'s service, over its local API (POST /api/<what>, with its token): the compositor may only
    // call LG's services over luna, not ours. `control` runs a control and answers with the new state;
    // `overlay` does what this can't (open an app, say that it closed or failed).
    property int port: 47823
    property string token: ""
    property var alive: ({ on: true }) // off once destroyed: an in-flight answer never touches a gone window
    Component.onDestruction: alive.on = false
    function call(what, body, done) {
        var a = alive, x = new XMLHttpRequest();
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE || !done || !a.on) return;
            var r = null;
            try { r = JSON.parse(x.responseText); } catch (e) { r = null; }
            if (x.status !== 200 || !r) r = { returnValue: false, errorText: (r && r.errorText) || "Home+ didn't answer" };
            done(r);
        };
        x.open("POST", "http://127.0.0.1:" + port + "/api/" + what);
        x.setRequestHeader("Content-Type", "application/json");
        x.setRequestHeader("X-Homeplus-Token", token);
        x.send(JSON.stringify(body || {}));
    }

    function reportError(why) {
        var msg = String(why || "unknown error");
        console.warn("[Home+] Control Center: " + msg);
        if (token) call("log", { "message": "overlay: " + msg });
    }

    function open(params) {
        if (!params) {
            quit();
            return;
        }
        if (params.preload) { // compiled now, so the first time it opens is as quick as the rest
            if (view) return; // (it's open: leave it be)
            ["ControlCenterView.qml", "Sounds.qml", "SettingsPanel.qml", "RecentsStrip.qml"].forEach(function (file) {
                var p = Qt.createComponent(file);
                if (p.status !== Component.Ready) console.warn("[Home+] Control Center: " + p.errorString());
            });
            root.exit();
            return;
        }
        port = params.port || port;
        token = params.token || token;
        if (view) { // the Settings key again; the Input key again
            if (view.closing) return;
            if (params.again === "input" && view.listKind !== 2) view.openList(2);
            else view.close();
            return;
        }
        if (params.again) { // either key again, but the panel has gone: the service opens it anew
            leave({ "event": "closed", "gone": true });
            return;
        }
        try {
            webOSShell.setWindowProperty("_WEBOS_ACCESS_POLICY_KEYS_BACK", "true"); // Back is ours: out of a sheet, editing, then closed
            webOSShell.setWindowProperty("delayCloseWindowTimeout", 1000);          // time to animate out when LG closes it
            var c = Qt.createComponent("ControlCenterView.qml");
            if (c.status !== Component.Ready) {
                failed(c.errorString());
                return;
            }
            var state = params.state || {};
            state.frame = params.frame || ""; // where the service puts frames of the video, for the glass
            // words: the panel's own texts in the language in use (none in English), which stay as the state changes
            view = c.createObject(root, { "cc": state, "host": root, "listOnly": params.list === "inputs", "words": params.words || ({}) });
            if (!view) {
                failed(c.errorString() || "couldn't create the panel");
                return;
            }
            view.closed.connect(root.quit);
            root.show();
            view.forceActiveFocus();
            shown.start();
        } catch (e) {
            failed(e);
        }
    }
    // After its first frame. It opened with the last state the service knew: the TV's own is the answer, once it's in
    Timer {
        id: shown
        interval: 16
        onTriggered: if (root.view && !root.view.closing && !leaving.running) root.call("overlay", { "event": "opened" }, function (r) {
            if (r.state && root.view) root.view.fresh(r.state);
        })
    }

    // gone: the service stops taking frames of the video
    function quit() {
        if (view) leave({ "event": "closed" });
        else {
            shown.stop();
            root.hide();
            root.exit();
        }
    }

    function failed(why) {
        console.warn("[Home+] Control Center: " + why);
        leave({ "event": "failed", "error": String(why) });
    }

    // Tells the service, and goes once that has gone out (300 ms at most): the compositor may drop a
    // request still on its way when the window goes, and the service would think it's still open.
    // Hides first so another overlay (Home Chooser) isn't covered while the request completes.
    function leave(body) {
        if (leaving.running) return; // (on its way out already)
        shown.stop();
        root.hide();
        leaving.start();
        call("overlay", body, function () { if (leaving && leaving.running) { leaving.stop(); root.exit(); } });
    }
    Timer { id: leaving; interval: 300; onTriggered: root.exit() }

    Connections {
        target: root.lifeCycleStatus
        onLaunch: { // its params, from the service (or LG relaunching it with none: then there's nothing to show)
            if (payload) root.open(payload.params || payload);
            else root.quit();
        }
        onClose: { // LG closes it (another app, the TV going to sleep): animated, unless it's going to sleep
            var reason = (payload && payload.reason) || ""; // (it may give none)
            if (view && reason !== "powerSuspend") view.close();
            else root.quit();
        }
    }
}
