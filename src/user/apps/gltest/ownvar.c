/*
 * A variable named as a GL function, as programs have for the pointer they ask
 * lglGetProcAddress (or SDL_GL_GetProcAddress) for. It must not be what they
 * get, nor what libGL.so calls itself. In a file without <GL/gl.h>, which
 * declares the function.
 */
void *glPointParameterfEXT;

void *own_variable(void)
{
    return &glPointParameterfEXT;
}
