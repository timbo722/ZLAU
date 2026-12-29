#version 450
// A movie's picture: brightness in one texture, the two color values in another of half the size (BT.709, 16 to 235), to RGB.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
layout(binding = 0) uniform sampler2D light;
layout(binding = 1) uniform sampler2D tint;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
void main() {
    float y = (texture(light, uv).x * 255.0 - 16.0) / 219.0;
    vec2 c = (texture(tint, uv).xy * 255.0 - 128.0) / 224.0;
    color = vec4(clamp(vec3(y + 1.5748 * c.y, y - 0.187324 * c.x - 0.468124 * c.y, y + 1.8556 * c.x), 0.0, 1.0), 1.0);
}
