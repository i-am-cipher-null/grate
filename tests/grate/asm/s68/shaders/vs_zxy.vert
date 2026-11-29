attribute vec2 a_pos;
attribute vec3 a_dir;
varying vec3 vdir;
void main()
{
    gl_Position = vec4(a_pos, 0.0, 1.0);
    vdir = a_dir.zxy;
}
