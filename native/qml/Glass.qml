import QtQuick 2.4

// Home+'s glass over other apps: Home+'s own Liquid Glass (render.c: FS_GLASS, as its Control Center
// draws it) over the picture behind, blurred (ControlCenterView.qml's frames of the video, the newer
// fading in over the older). No tint: the blurred picture, its bright parts dimmed (up to 60%: white
// at 85% keeps about 4.5:1 over a white picture) so the words on it stay readable; the rounded bevel bends it (the edge magnifies); a thin rim that flares
// where it faces the light (the top left), with a faint glint opposite and the far side of the bevel
// in shade: like tvOS's, it has no tint of its own, and takes its look from what's behind it. With
// no picture (none yet, or video the TV can't capture) it's clear, a light tint with the rim, the
// picture fading in over it when it comes; with Reduce Transparency, a solid panel, as Home+'s. Past the
// bevel the edge changes nothing, so the inside of a big panel takes a short way through the shader.
Item {
    id: glass
    property variant sourceA      // the blurred pictures: textures standing for the whole 1920 x 1080 screen
    property variant sourceB
    property real fade: 0          // 0: A, 1: B
    property bool live: false      // there's a picture
    property bool solid: false     // Reduce Transparency
    property real dim: 0           // the picture behind stepped back (editing): this much black over it
    property color veil: "transparent" // over all of it: a sheet is darker (here, as a layer of its own costs as much again)
    property real radius: height / 2
    property real screenX: 0       // where it is on the screen, before any movement
    property real screenY: 0
    property real screenScale: 1
    property real pic: live && !solid ? 1 : 0 // the picture, over the tint
    Behavior on pic { NumberAnimation { duration: glass.solid ? 0 : 120; easing.type: Easing.OutQuad } }

    ShaderEffect {
        anchors.fill: parent
        visible: glass.pic > 0 && width > 0 && height > 0
        opacity: glass.pic
        property variant srcA: glass.sourceA
        property variant srcB: glass.sourceB
        property real fade: glass.fade
        property real dim: glass.dim
        property color veil: glass.veil // (as any colour in a shader: its red, green and blue times its alpha)
        property rect area: Qt.rect(glass.screenX / 1920, glass.screenY / 1080, glass.width * glass.screenScale / 1920, glass.height * glass.screenScale / 1080)
        property real radius: Math.min(glass.radius, Math.min(width, height) / 2)
        property size box: Qt.size(width, height)
        fragmentShader: "
            varying highp vec2 qt_TexCoord0;
            uniform sampler2D srcA;
            uniform sampler2D srcB;
            uniform lowp float fade;
            uniform lowp float dim;
            uniform lowp vec4 veil;
            uniform highp vec4 area;
            uniform highp float radius;
            uniform highp vec2 box;
            uniform lowp float qt_Opacity;
            highp float sdRound(highp vec2 p, highp vec2 h, highp float r) {
                highp vec2 q = abs(p) - (h - vec2(r));
                return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
            }
            lowp vec3 picture(highp vec2 sp) {
                highp vec2 uv = clamp(area.xy + (sp / box + 0.5) * area.zw, vec2(0.0), vec2(1.0));
                return mix(texture2D(srcA, uv).rgb, texture2D(srcB, uv).rgb, fade) * (1.0 - dim);
            }
            lowp vec3 dimmed(lowp vec3 col) {
                return col * (1.0 - 0.60 * smoothstep(0.35, 0.75, dot(col, vec3(0.299, 0.587, 0.114))));
            }
            void main() {
                highp vec2 h = box * 0.5;
                highp vec2 p = qt_TexCoord0 * box - h;
                highp float d = sdRound(p, h, radius);
                highp float depth = -d;
                highp float band = clamp(min(h.x, h.y) * 0.9, 6.0, 24.0);
                if (depth >= band) {
                    gl_FragColor = vec4(dimmed(picture(p)) * (1.0 - veil.a) + veil.rgb, 1.0) * qt_Opacity;
                    return;
                }
                lowp float mask = clamp(0.5 - d, 0.0, 1.0);
                highp vec2 n = vec2(sdRound(p + vec2(1.0, 0.0), h, radius) - sdRound(p - vec2(1.0, 0.0), h, radius),
                                    sdRound(p + vec2(0.0, 1.0), h, radius) - sdRound(p - vec2(0.0, 1.0), h, radius));
                n /= max(length(n), 0.0001);
                highp float t = clamp(1.0 - depth / band, 0.0, 1.0);
                highp float bevel = t * t;
                lowp vec3 col = dimmed(picture(p - n * (bevel * band * 0.9)) * (1.0 - 0.10 * bevel));
                lowp float facing = dot(n, vec2(-0.6, -0.8));
                lowp float rim = 1.0 - smoothstep(0.0, 2.5, depth);
                lowp float lit = max(facing, 0.0), back = max(-facing, 0.0);
                lit = lit * lit * lit; lit *= lit; back = back * back * back; back *= back;
                col += rim * (0.10 + 0.40 * lit + 0.15 * back) * 0.85;
                col *= 1.0 - 0.16 * bevel * max(-facing, 0.0);
                gl_FragColor = vec4(min(col, vec3(1.0)) * (1.0 - veil.a) + veil.rgb, 1.0) * mask * qt_Opacity;
            }"
    }

    // no picture to bend: a clear tint (or, with Reduce Transparency, a solid panel), and the same rim
    ShaderEffect {
        anchors.fill: parent
        visible: glass.pic < 1 && width > 0 && height > 0
        property color tint: glass.solid ? Qt.rgba(38 / 255, 38 / 255, 44 / 255, 0.96) : Qt.rgba(0.11, 0.11, 0.13, 0.3)
        property color veil: glass.veil
        property real radius: Math.min(glass.radius, Math.min(width, height) / 2)
        property size box: Qt.size(width, height)
        fragmentShader: "
            varying highp vec2 qt_TexCoord0;
            uniform highp float radius;
            uniform highp vec2 box;
            uniform lowp vec4 tint;
            uniform lowp vec4 veil;
            uniform lowp float qt_Opacity;
            void main() {
                highp vec2 p = qt_TexCoord0 * box - box * 0.5;
                highp vec2 q = abs(p) - (box * 0.5 - vec2(radius));
                highp float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - radius;
                if (d <= -2.5) {
                    gl_FragColor = (tint * (1.0 - veil.a) + veil) * qt_Opacity;
                    return;
                }
                lowp float mask = clamp(0.5 - d, 0.0, 1.0);
                lowp float facing = dot(normalize(p + vec2(0.001)), vec2(-0.6, -0.8));
                lowp float lit = max(facing, 0.0), back = max(-facing, 0.0);
                lit = lit * lit * lit; lit *= lit; back = back * back * back; back *= back;
                lowp float rim = mask * (1.0 - smoothstep(0.0, 2.5, -d)) * (0.10 + 0.40 * lit + 0.15 * back) * 0.85;
                lowp vec4 col = tint * mask * (1.0 - rim) + vec4(rim);
                gl_FragColor = (col * (1.0 - veil.a * mask) + veil * mask) * qt_Opacity;
            }"
    }
}
