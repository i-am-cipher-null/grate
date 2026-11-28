precision mediump float;
varying vec3 vdir;
varying vec2 vcol;
uniform samplerCube tex;
void main()
{
    gl_FragColor = textureCube(tex, vec3(vcol, vdir.z));
}
