#include "gl_context.h"

#include <windows.h>

// glew.h vključi gl.h sam
#include <GL/glew.h>
#include <GL/wglew.h>

#include <initializer_list>

bool MakeGLContext()
{
	WNDCLASSW type     = {};
	type.style         = CS_OWNDC;
	type.lpfnWndProc   = DefWindowProcW;
	type.hInstance     = GetModuleHandleW( nullptr );
	type.lpszClassName = L"P6GlassTest";
	RegisterClassW( &type );
	const HWND window = CreateWindowW( type.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, type.hInstance, nullptr );
	const HDC  dc     = window != nullptr ? GetDC( window ) : nullptr;

	PIXELFORMATDESCRIPTOR format = {};
	format.nSize                 = sizeof( format );
	format.nVersion              = 1;
	format.dwFlags               = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
	format.cColorBits            = 32;
	if( dc == nullptr || !SetPixelFormat( dc, ChoosePixelFormat( dc, &format ), &format ) )
		return false;
	// Funkcija za kontekst core je dosegljiva šele iz navadnega konteksta
	const HGLRC plain = wglCreateContext( dc );
	if( plain == nullptr || !wglMakeCurrent( dc, plain ) )
		return false;
	const auto create  = reinterpret_cast< PFNWGLCREATECONTEXTATTRIBSARBPROC >( reinterpret_cast< void* >( wglGetProcAddress( "wglCreateContextAttribsARB" ) ) );
	HGLRC      core    = nullptr;
	// Wine na Macu da core samo z oznako forward compatible, zato drugi poskus
	for( int flags : { 0, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB } )
	{
		const int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, 4, WGL_CONTEXT_MINOR_VERSION_ARB, 1,
			                  WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, WGL_CONTEXT_FLAGS_ARB, flags, 0 };
		if( core == nullptr && create != nullptr )
			core = create( dc, nullptr, attrs );
	}
	if( core == nullptr || !wglMakeCurrent( dc, core ) )
		return false;
	wglDeleteContext( plain );
	if( glewInit() != GLEW_OK )
		return false;
	while( glGetError() != GL_NO_ERROR )
	{
	}
	return true;
}
