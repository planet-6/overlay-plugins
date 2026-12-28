#include "gl_context.h"

#include <OpenGL/OpenGL.h>

bool MakeGLContext()
{
	CGLPixelFormatAttribute attrs[] = { kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core, kCGLPFAAccelerated, (CGLPixelFormatAttribute)0 };
	CGLPixelFormatObj       pix;
	CGLContextObj           ctx;
	GLint                   n = 0;
	if( CGLChoosePixelFormat( attrs, &pix, &n ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		return false;
	return CGLSetCurrentContext( ctx ) == kCGLNoError;
}
