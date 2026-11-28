precision mediump float;
attribute vec4 a_pos;
varying vec3 vdir;
varying vec2 vcol;
void main()
{
    vdir = vec3(a_pos.x, a_pos.y, 1.0);
    vcol = a_pos.zw;
    gl_Position = a_pos;
}
