// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.454 (§11.5.5 item 2): transparent black. PictureView.qml draws it with blending off over the Picture while the
// Android NATIVE target is active, so the Qt window's pixels there become alpha 0 and the HDR sibling below the Qt
// view shows through (proven on the Mac Mini's emulator, 12-27).
#version 440

layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
};

void main() {
    fragColor = vec4(0.0);
}
