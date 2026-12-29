#version 450
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
layout(binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
void main() { gl_FragDepth = texture(picture, uv).x; color = vec4(0.0); }
