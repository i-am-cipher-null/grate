precision mediump float;
attribute vec4 a_pos;
varying vec3 vdir;
void main()
{
    vdir = vec3(a_pos.y, a_pos.x, a_pos.z);
    gl_Position = a_pos;
}
