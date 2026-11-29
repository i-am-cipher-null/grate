precision highp float;
varying vec3 vdir;
uniform samplerCube u_cube;
void main()
{
    gl_FragColor = textureCube(u_cube, vdir.zyx);
}
