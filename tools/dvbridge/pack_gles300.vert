#version 300 es
// SPDX-License-Identifier: GPL-2.0-or-later
// From CroqueMr's Dolby Vision fork of LibreELEC (kodi-9990-native-dv), whose author offers his
// original contributions under GPL-2.0-or-later (CB1/docs/GPL2-MIGRATION.md of
// github.com/CroqueMr/libreelec-x86-DV).
void main()
{
    vec2 position = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);
}
