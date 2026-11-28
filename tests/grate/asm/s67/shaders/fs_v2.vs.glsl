precision mediump float;
attribute vec4 a_pos;
varying vec2 vdir;
void main()
{
    vdir = a_pos.xy;
    gl_Position = a_pos;
}
