precision mediump float;
varying vec2 vcol;
varying vec3 vdir;
uniform samplerCube tex;
void main()
{
    gl_FragColor = textureCube(tex, vdir);
}
