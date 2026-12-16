import QtQuick 2.4
import QtMultimedia 5.0

// Home+'s focus sounds (tools/make-sounds.py, from native/src/sound.c's numbers): a tick when the focus
// moves, deeper on a big item (the App Switcher's cards), softer when moves come quickly and at most one
// every 60 ms while an arrow is held, and a fuller one for OK. They play in the middle: SoundEffect can't
// pan. Loaded on its own (ControlCenterView.qml), so a TV whose compositor can't play sound still gets
// the Control Center, silent.
Item {
    readonly property bool ready: tickSound.status === SoundEffect.Ready
    property double last: 0
    property double moved: 0
    // as sound.c: 7 dB down when moves come 90 ms or less apart, nothing from 350 ms, a line in dB between
    function softer(dt) { return dt >= 350 ? 1 : Math.pow(10, -7 * Math.min(1, (350 - dt) / 260) / 20); }
    function tick(large) {
        var now = Date.now(), dt = Math.max(0, now - moved);
        moved = now;
        if (now >= last && now - last < 60) return;
        last = now;
        var s = large ? largeTick : tickSound;
        s.volume = softer(dt);
        s.play();
    }
    function select() { selectSound.play(); }
    SoundEffect { id: tickSound; source: "sounds/tick.wav" }
    SoundEffect { id: largeTick; source: "sounds/tick-large.wav" }
    SoundEffect { id: selectSound; source: "sounds/select.wav" }
}
