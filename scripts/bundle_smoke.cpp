// Preizkus izdanega bundla, kot ga vidi gostitelj: naloži .bundle prek
// CFBundle (tako kot Arena), poišče plugMain, ustvari instanco v CGL kontekstu
// brez okna in obdela nekaj sličic premikajočega se vzorca. Ne uporablja
// izvorne kode efekta, zato preveri prav tisto, kar uporabnik dobi v zipu:
// arhitekturo, podpis, shaderje v Contents/Resources in GL brez napak.
//
// Na Windowsu enako za .dll (dll_smoke, gradi ga Glass/windows.cmake).
//
// Uporaba: bundle_smoke <pot/do/X.bundle> [sličic] [širina višina]
// Izhodna koda 0 = vse v redu. Gradi in poganja ga scripts/make_release.sh.
#include <ffgl/FFGLPlatform.h>
#include <ffgl/FFGL.h>

#ifdef _WIN32
#include "gl_context.h"
#else
#include <CoreFoundation/CoreFoundation.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
std::vector< std::string > g_log;

// Vse, kar plugin pošlje v log gostitelja, se izpiše in shrani za preverbo.
void
#ifdef _WIN32
	__stdcall
#endif
	CaptureLog( char* line )
{
	g_log.emplace_back( line ? line : "" );
	std::printf( "    log: %s\n", line ? line : "" );
}

int g_failures = 0;

void Fail( const char* what )
{
	std::printf( "  FAIL %s\n", what );
	++g_failures;
}

bool CheckGL( const char* where )
{
	const GLenum error = glGetError();
	if( error == GL_NO_ERROR )
		return true;
	char buf[ 160 ];
	std::snprintf( buf, sizeof( buf ), "GL error 0x%04x after %s", error, where );
	Fail( buf );
	while( glGetError() != GL_NO_ERROR )
	{
	}
	return false;
}

FFMixed Call( FF_Main_FuncPtr main, FFUInt32 code, void* input, FFInstanceID instance = nullptr )
{
	FFMixed value;
	value.PointerValue = input;
	return main( code, value, instance );
}

FFMixed CallUInt( FF_Main_FuncPtr main, FFUInt32 code, FFUInt32 input, FFInstanceID instance = nullptr )
{
	FFMixed value;
	value.PointerValue = nullptr;
	value.UIntValue    = input;
	return main( code, value, instance );
}

// Vhodni vzorec: diagonalni preliv, bel kvadrat, ki potuje, in temen trak.
// Premultipliciran RGBA8 z alfa 1, v levem spodnjem kotu večje (oblazinjene)
// teksture, kot ga da Arena.
void FillPattern( std::vector< uint8_t >& pixels, int width, int height, int frame )
{
	pixels.assign( static_cast< size_t >( width ) * height * 4, 0 );
	const int squareX = ( frame * 17 ) % ( width - width / 6 );
	const int squareY = height / 3;
	const int squareS = width / 6;
	const int barY    = ( frame * 7 ) % height;
	for( int y = 0; y < height; ++y )
	{
		for( int x = 0; x < width; ++x )
		{
			uint8_t* p = &pixels[ ( static_cast< size_t >( y ) * width + x ) * 4 ];
			p[ 0 ]     = static_cast< uint8_t >( 255 * x / width );
			p[ 1 ]     = static_cast< uint8_t >( 255 * y / height );
			p[ 2 ]     = static_cast< uint8_t >( 128 );
			p[ 3 ]     = 255;
			if( x >= squareX && x < squareX + squareS && y >= squareY && y < squareY + squareS )
				p[ 0 ] = p[ 1 ] = p[ 2 ] = 255;
			if( y >= barY && y < barY + height / 20 )
				p[ 0 ] = p[ 1 ] = p[ 2 ] = 10;
		}
	}
}
}// namespace

int main( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "usage: %s <path/to/X.bundle> [frames] [width height]\n", argv[ 0 ] );
		return 2;
	}
	const char* bundlePath = argv[ 1 ];
	const int   frames     = argc > 2 ? std::atoi( argv[ 2 ] ) : 90;
	const int   width      = argc > 4 ? std::atoi( argv[ 3 ] ) : 1280;
	const int   height     = argc > 4 ? std::atoi( argv[ 4 ] ) : 720;
	if( frames < 1 || width < 16 || height < 16 )
	{
		std::fprintf( stderr, "bad frames or size\n" );
		return 2;
	}
	// Oblazinjena tekstura: Arena da sliko v večji teksturi, efekt mora brati
	// le do MaxUV.
	const int hwWidth  = width + 64;
	const int hwHeight = height + 32;

	std::printf( "%s\n", bundlePath );

	// 1. Nalaganje kot v Arena: CFBundle ali LoadLibrary, nato plugMain in SetLogCallback.
#ifdef _WIN32
	// Tu kontekst potrebuje že FF_INITIALISE_V2 (glewInit v SDK)
	if( !MakeGLContext() )
	{
		Fail( "could not create a GL 4.1 core context" );
		return 1;
	}
	const HMODULE library = LoadLibraryA( bundlePath );
	if( library == nullptr )
	{
		std::printf( "  Windows error %lu\n", GetLastError() );
		Fail( "LoadLibrary (architecture or a missing library)" );
		return 1;
	}
	auto main      = reinterpret_cast< FF_Main_FuncPtr >( reinterpret_cast< void* >( GetProcAddress( library, "plugMain" ) ) );
	auto setLogger = reinterpret_cast< FF_SetLogCallback_FuncPtr >( reinterpret_cast< void* >( GetProcAddress( library, "SetLogCallback" ) ) );
#else
	CFURLRef url = CFURLCreateFromFileSystemRepresentation( kCFAllocatorDefault,
	                                                        reinterpret_cast< const UInt8* >( bundlePath ),
	                                                        static_cast< CFIndex >( std::strlen( bundlePath ) ), true );
	CFBundleRef bundle = url ? CFBundleCreate( kCFAllocatorDefault, url ) : nullptr;
	if( url )
		CFRelease( url );
	if( !bundle )
	{
		Fail( "CFBundleCreate (not a bundle?)" );
		return 1;
	}
	CFErrorRef loadError = nullptr;
	if( !CFBundleLoadExecutableAndReturnError( bundle, &loadError ) )
	{
		if( loadError )
		{
			CFStringRef desc = CFErrorCopyDescription( loadError );
			char        buf[ 512 ] = {};
			CFStringGetCString( desc, buf, sizeof( buf ), kCFStringEncodingUTF8 );
			std::printf( "  %s\n", buf );
			CFRelease( desc );
			CFRelease( loadError );
		}
		Fail( "load executable (architecture or signature)" );
		return 1;
	}
	auto main      = reinterpret_cast< FF_Main_FuncPtr >( CFBundleGetFunctionPointerForName( bundle, CFSTR( "plugMain" ) ) );
	auto setLogger = reinterpret_cast< FF_SetLogCallback_FuncPtr >( CFBundleGetFunctionPointerForName( bundle, CFSTR( "SetLogCallback" ) ) );
#endif
	if( !main )
	{
		Fail( "plugMain not exported" );
		return 1;
	}
	if( setLogger )
		setLogger( CaptureLog );

	const PluginInfoStruct* info = static_cast< const PluginInfoStruct* >( Call( main, FF_GET_INFO, nullptr ).PointerValue );
	if( !info )
	{
		Fail( "FF_GET_INFO returned null" );
		return 1;
	}
	char id[ 5 ]    = {};
	char name[ 17 ] = {};
	std::memcpy( id, info->PluginUniqueID, 4 );
	std::memcpy( name, info->PluginName, 16 );
	std::printf( "  plugin '%s' id %s, FFGL %u.%u, type %u\n", name, id, info->APIMajorVersion, info->APIMinorVersion, info->PluginType );
	if( info->PluginType != FF_EFFECT )
		Fail( "not an effect" );
	if( CallUInt( main, FF_INITIALISE_V2, 0 ).UIntValue != FF_SUCCESS )
	{
		Fail( "FF_INITIALISE_V2" );
		return 1;
	}
	const FFUInt32 numParams = CallUInt( main, FF_GET_NUM_PARAMETERS, 0 ).UIntValue;
	std::printf( "  %u parameters\n", numParams );

	// 2. GL 4.1 core kontekst brez okna, gostiteljev FBO in oblazinjen vhod.
#ifndef _WIN32
	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_GL4_Core ),
		kCGLPFAAccelerated,
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		static_cast< CGLPixelFormatAttribute >( 0 )
	};
	CGLPixelFormatObj pixelFormat = nullptr;
	GLint             numFormats  = 0;
	CGLContextObj     context     = nullptr;
	if( CGLChoosePixelFormat( attrs, &pixelFormat, &numFormats ) != kCGLNoError || !pixelFormat ||
	    CGLCreateContext( pixelFormat, nullptr, &context ) != kCGLNoError )
	{
		Fail( "could not create a GL 4.1 core context" );
		return 1;
	}
	CGLDestroyPixelFormat( pixelFormat );
	CGLSetCurrentContext( context );
#endif
	std::printf( "  GL %s, %s\n", glGetString( GL_VERSION ), glGetString( GL_RENDERER ) );

	GLuint inputTex = 0, outputTex = 0, hostFbo = 0;
	glGenTextures( 1, &inputTex );
	glBindTexture( GL_TEXTURE_2D, inputTex );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hwWidth, hwHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glGenTextures( 1, &outputTex );
	glBindTexture( GL_TEXTURE_2D, outputTex );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &hostFbo );
	glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outputTex, 0 );
	if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
		Fail( "host FBO incomplete" );
	glViewport( 0, 0, width, height );
	CheckGL( "host setup" );

	// 3. Instanca: InitGL prebere shaderje. Če jih v bundlu ni, vrne FF_FAIL.
	FFGLViewportStruct viewport = { 0, 0, static_cast< GLuint >( width ), static_cast< GLuint >( height ) };
	FFInstanceID       instance = Call( main, FF_INSTANTIATE_GL, &viewport ).PointerValue;
	if( instance == nullptr || instance == reinterpret_cast< FFInstanceID >( static_cast< uintptr_t >( FF_FAIL ) ) )
	{
		Fail( "FF_INSTANTIATE_GL failed (shaders missing or not compiling?)" );
		CallUInt( main, FF_DEINITIALISE, 0 );
		return 1;
	}
	CheckGL( "FF_INSTANTIATE_GL" );
	SetBeatinfoStruct beat = { 120.0f, 0.0f };
	Call( main, FF_SET_BEATINFO, &beat, instance );

	// 4. Sličice: vsakič nov vzorec, čas 1/60 s naprej, gostiteljev FBO
	//    pobarvan magenta, da se vidi, ali je efekt res narisal cel izhod.
	std::vector< uint8_t > pixels;
	std::vector< uint8_t > readback( static_cast< size_t >( width ) * height * 4 );
	FFGLTextureStruct      texture  = { static_cast< FFUInt32 >( width ), static_cast< FFUInt32 >( height ),
                                  static_cast< FFUInt32 >( hwWidth ), static_cast< FFUInt32 >( hwHeight ), inputTex };
	FFGLTextureStruct*     inputs[] = { &texture };
	ProcessOpenGLStruct    process  = { 1, inputs, hostFbo };
	int                    processFailures = 0;
	double                 lastMean        = 0.0;
	double                 lastUntouched   = 0.0;
	for( int frame = 0; frame < frames; ++frame )
	{
		FillPattern( pixels, width, height, frame );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		double time = frame / 60.0;
		Call( main, FF_SET_TIME, &time, instance );

		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, width, height );
		glClearColor( 1.0f, 0.0f, 1.0f, 1.0f );
		glClear( GL_COLOR_BUFFER_BIT );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		if( Call( main, FF_PROCESS_OPENGL, &process, instance ).UIntValue != FF_SUCCESS )
			++processFailures;
		CheckGL( "FF_PROCESS_OPENGL" );
		GLint bound = 0;
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &bound );
		if( static_cast< GLuint >( bound ) != hostFbo )
		{
			Fail( "plugin did not restore the host FBO" );
			glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		}
		if( frame == frames - 1 )
		{
			glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, readback.data() );
			CheckGL( "glReadPixels" );
			size_t untouched = 0;
			double sum       = 0.0;
			for( size_t i = 0; i < readback.size(); i += 4 )
			{
				if( readback[ i ] == 255 && readback[ i + 1 ] == 0 && readback[ i + 2 ] == 255 && readback[ i + 3 ] == 255 )
					++untouched;
				sum += 0.2126 * readback[ i ] + 0.7152 * readback[ i + 1 ] + 0.0722 * readback[ i + 2 ];
			}
			const double count = static_cast< double >( readback.size() / 4 );
			lastMean           = sum / count;
			lastUntouched      = untouched / count;
		}
	}
	glFinish();
	std::printf( "  %d frames at %dx%d (texture %dx%d): last frame mean luma %.1f, %.2f %% pixels left at the clear colour\n",
	             frames, width, height, hwWidth, hwHeight, lastMean, 100.0 * lastUntouched );
	if( processFailures )
		Fail( "FF_PROCESS_OPENGL returned FF_FAIL" );
	if( lastUntouched > 0.01 )
		Fail( "the output does not cover the frame" );

	// 5. Pospravljanje, kot ga naredi Arena ob odstranitvi efekta.
	if( CallUInt( main, FF_DEINSTANTIATE_GL, 0, instance ).UIntValue != FF_SUCCESS )
		Fail( "FF_DEINSTANTIATE_GL" );
	CheckGL( "FF_DEINSTANTIATE_GL" );
	CallUInt( main, FF_DEINITIALISE, 0 );

	for( const std::string& line : g_log )
		if( line.find( "FAILED" ) != std::string::npos || line.find( "WARNING" ) != std::string::npos )
			Fail( ( "plugin log: " + line ).c_str() );

	glDeleteFramebuffers( 1, &hostFbo );
	glDeleteTextures( 1, &outputTex );
	glDeleteTextures( 1, &inputTex );
#ifdef _WIN32
	// Arena ob ponovnem pregledu pluginov .dll odstrani: tudi to ne sme pasti
	if( !FreeLibrary( library ) )
		Fail( "FreeLibrary" );
#else
	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( context );
#endif

	std::printf( "  %s\n", g_failures == 0 ? "OK" : "FAILED" );
	return g_failures == 0 ? 0 : 1;
}
