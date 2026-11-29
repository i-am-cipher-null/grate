precision highp float;
uniform vec3 u_dir;
uniform samplerCube u_cube;
void main()
{
    gl_FragColor = textureCube(u_cube, u_dir);
}
