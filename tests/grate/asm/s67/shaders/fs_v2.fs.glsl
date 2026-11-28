precision mediump float;
varying vec2 vdir;
uniform samplerCube tex;
void main()
{
    gl_FragColor = textureCube(tex, vec3(vdir, 1.0));
}
