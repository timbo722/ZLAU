#version 450
// A triangle over the whole target, without vertex data. uv: 0,0 at the target's first row.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
layout(location = 0) in vec4 corner;    // xy: position, zw: place in the texture
layout(location = 0) out vec2 uv;
void main() { gl_Position = vec4(corner.xy, 0.0, 1.0); uv = corner.zw; }
