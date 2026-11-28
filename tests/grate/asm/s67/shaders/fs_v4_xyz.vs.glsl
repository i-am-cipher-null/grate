precision mediump float;
attribute vec4 a_pos;
varying vec4 vdir;
void main()
{
    vdir = vec4(a_pos.xy, 1.0, 1.0);
    gl_Position = a_pos;
}
