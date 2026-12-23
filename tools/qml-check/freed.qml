import QtQuick 2.4

// Closes the cards in Recents over other apps (native/qml/RecentsStrip.qml) with Reduce Motion on, when each goes at
// once: with Up, one by one, then all with Close All. run.sh has freed memory overwritten for this one, so if Qt is made
// to read a card that has just gone, it crashes here every time (in check.qml it did once in forty runs). That's slower,
// so this goes by what's on show, where check.qml's steps are timed.
Item {
    id: top
    width: 1920
    height: 1080

    property int round: 0
    readonly property var sample: ({ controls: [], catalog: [], picture: { mode: "", modes: [] }, inputs: [], sounds: false, reduceMotion: true })

    Loader { id: win; anchors.fill: parent; source: Qt.resolvedUrl("../../native/qml/ControlCenter.qml") }
    Component.onCompleted: {
        win.item.lifeCycleStatus.launch({ params: { state: sample, token: "t0ken", port: 47999, frame: "" } });
        win.item.view.openRecents();
    }

    Timer {
        interval: 20
        repeat: true
        running: true
        onTriggered: {
            var r = win.item.view.recents;
            if (!r || r.loading || !r.count) return; // (its cards are on their way from the mock API)
            var had = r.count;
            if (top.round === 0) r.move(0, -1); // Up
            else r.closeEverything();
            if (r.count !== (top.round === 0 ? had - 1 : 0)) return top.finish("with Reduce Motion a card goes at once: " + had + ", then " + r.count);
            if (r.count) return;
            if (++top.round < 2) r.open();
            else top.finish("");
        }
    }
    Timer { interval: 30000; running: true; onTriggered: top.finish("no cards from the mock API, in round " + top.round) }

    function finish(problem) {
        console.log(problem ? "qml-check: 1 failed: " + problem : "qml-check: ok");
        Qt.exit(problem ? 1 : 0);
    }
}
