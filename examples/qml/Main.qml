// SPDX-License-Identifier: GPL-2.0-or-later
import QtQuick

Window {
    width: 640; height: 400
    visible: true
    color: "transparent"          // anything opaque here hides the blur
    // flags: Qt.Window | Qt.FramelessWindowHint

    KawaseBlur {
        id: blur
        radius: 90
        tint: "#40101418"         // #AARRGGBB; remove for plain blur
    }

    Text {
        anchors.centerIn: parent
        color: "white"; font.pixelSize: 28
        text: blur.active ? "Dual Kawase" : "dwmx is not running"
    }
}
