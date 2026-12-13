// Total GPU and CPU cost of ProcessOpenGL, the way a host pays it: frames
// submitted back to back with the GPU kept busy (one GL_TIME_ELAPSED query
// per frame, all read after the batch, so no frame waits for the previous
// one). Prints medians. Built by tools/bench.sh, which can also link it
// against an older copy of src/ and shaders/ for a before/after comparison.
//
// Usage: bench_lumalines [WxH ...]   (default 1920x1080 2048x768 1536x1024)
#include "LumaLinesPlugin.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
// Stevec napak: bench konca z nenicelno kodo, ce InitGL ali kateri koli
// ProcessOpenGL ne uspe ali ce privzeti izhod ni drugacen od vhoda, da
// cas neuspele poti nikoli ne izgleda kot cas efekta.
int failures = 0;

void Check( bool ok, const char* what, int w, int h )
{
	if( ok )
		return;
	std::printf( "FAIL %dx%d: %s\n", w, h, what );
	++failures;
}

double Median( std::vector< double > v )
{
	std::sort( v.begin(), v.end() );
	return v.empty() ? 0.0 : v[ v.size() / 2 ];
}

int NextPow2( int v )
{
	int p = 1;
	while( p < v )
		p *= 2;
	return p;
}

void Bench( int w, int h )
{
	const int hw = NextPow2( w + 1 ), hh = NextPow2( h + 1 );
	GLuint    inputTex = 0, outTex = 0, fbo = 0;
	glGenTextures( 1, &inputTex );
	glBindTexture( GL_TEXTURE_2D, inputTex );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	// A busy picture: diagonal gradient bands and a bright disc, so lifts and
	// skirts cover a realistic share of the frame.
	std::vector< std::uint8_t > px( hw * hh * 4, 0 );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float fx = static_cast< float >( x ) / w, fy = static_cast< float >( y ) / h;
			float       v  = 0.5f + 0.5f * std::sin( ( fx * 7.0f + fy * 3.0f ) * 3.14159f );
			const float dx = fx - 0.35f, dy = fy - 0.5f;
			if( dx * dx * 3.0f + dy * dy < 0.08f )
				v = 1.0f;
			const std::uint8_t b = static_cast< std::uint8_t >( v * 255.0f );
			std::uint8_t*      p = &px[ ( y * hw + x ) * 4 ];
			p[ 0 ] = b, p[ 1 ] = static_cast< std::uint8_t >( b * 0.8f ), p[ 2 ] = static_cast< std::uint8_t >( b * 0.6f ), p[ 3 ] = 255;
		}
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	glGenTextures( 1, &outTex );
	glBindTexture( GL_TEXTURE_2D, outTex );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
	glViewport( 0, 0, w, h );

	LumaLinesPlugin    plugin;
	FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ) };
	if( plugin.InitGL( &vp ) != FF_SUCCESS )
	{
		Check( false, "InitGL", w, h );
		glDeleteFramebuffers( 1, &fbo );
		glDeleteTextures( 1, &inputTex );
		glDeleteTextures( 1, &outTex );
		return;
	}

	FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ), static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), inputTex };
	FFGLTextureStruct*  list = &tex;
	ProcessOpenGLStruct gl   = { 1, &list, fbo };

	constexpr int       kFrames = 90;
	std::vector< GLuint > queries( kFrames );
	glGenQueries( kFrames, queries.data() );

	auto run = [ & ]( const char* label ) {
		bool ok = true;
		for( int i = 0; i < 10; ++i )
			ok = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
		glFinish();
		std::vector< double > cpu, gpu;
		for( int i = 0; i < kFrames; ++i )
		{
			glBeginQuery( GL_TIME_ELAPSED, queries[ i ] );
			const auto t0 = std::chrono::steady_clock::now();
			ok            = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
			const auto t1 = std::chrono::steady_clock::now();
			glEndQuery( GL_TIME_ELAPSED );
			cpu.push_back( std::chrono::duration< double, std::milli >( t1 - t0 ).count() );
		}
		for( int i = 0; i < kFrames; ++i )
		{
			GLuint64 ns = 0;
			glGetQueryObjectui64v( queries[ i ], GL_QUERY_RESULT, &ns );
			gpu.push_back( static_cast< double >( ns ) / 1e6 );
		}
		// CPU alone: the GPU drained before every call, so the call never
		// waits on a full command queue and only the driver work is timed.
		std::vector< double > cpuIdle;
		for( int i = 0; i < 40; ++i )
		{
			glFinish();
			const auto t0 = std::chrono::steady_clock::now();
			ok            = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS && ok;
			const auto t1 = std::chrono::steady_clock::now();
			cpuIdle.push_back( std::chrono::duration< double, std::milli >( t1 - t0 ).count() );
		}
		Check( ok, label, w, h );
		std::printf( "%dx%d\t%-30s\tGPU %6.3f ms\tCPU %6.3f ms\tCPU idle-GPU %6.3f ms\n", w, h, label, Median( gpu ), Median( cpu ), Median( cpuIdle ) );
	};

	run( "default" );
	{
		// Privzete nastavitve: izhod se mora razlikovati od vhoda (sicer je
		// bila izmerjena le kopija ali nic).
		std::vector< std::uint8_t > out( static_cast< size_t >( w ) * h * 4 );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out.data() );
		bool same = true;
		for( int y = 0; y < h && same; ++y )
			same = std::equal( out.begin() + static_cast< size_t >( y ) * w * 4, out.begin() + static_cast< size_t >( y + 1 ) * w * 4,
			                   px.begin() + static_cast< size_t >( y ) * hw * 4 );
		Check( !same, "default output equals the input", w, h );
		// Delez pikslov nad 32/255: le pobrisan crn FBO bi imel 0.
		size_t lit = 0;
		for( size_t i = 0; i < out.size(); i += 4 )
			if( std::max( out[ i ], std::max( out[ i + 1 ], out[ i + 2 ] ) ) > 32 )
				++lit;
		Check( lit > out.size() / 4 / 100, "default output has under 1 % lit pixels (only cleared?)", w, h );
	}
	plugin.SetFloatParameter( 0, 240.0f );
	run( "240 lines" );
	plugin.SetFloatParameter( 0, 480.0f );
	run( "480 lines" );
	plugin.SetFloatParameter( 8, 1.0f );
	run( "480 lines, show" );
	plugin.SetFloatParameter( 8, 0.0f );
	plugin.SetFloatParameter( 0, 100.0f );
	plugin.SetFloatParameter( 14, 0.0f );
	run( "default, glow 0" );
	plugin.SetFloatParameter( 14, 30.0f );
	plugin.SetFloatParameter( 17, 0.0f );
	run( "default, mix 0" );

	glDeleteQueries( kFrames, queries.data() );
	plugin.DeInitGL();
	glDeleteFramebuffers( 1, &fbo );
	glDeleteTextures( 1, &inputTex );
	glDeleteTextures( 1, &outTex );
}
}// namespace

int main( int argc, char** argv )
{
	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
		kCGLPFAAccelerated,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj pix;
	GLint             npix = 0;
	CGLContextObj     ctx  = nullptr;
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		return 1;
	CGLSetCurrentContext( ctx );

	if( argc > 1 )
		for( int i = 1; i < argc; ++i )
		{
			int w = 0, h = 0;
			if( std::sscanf( argv[ i ], "%dx%d", &w, &h ) == 2 )
				Bench( w, h );
		}
	else
	{
		Bench( 1920, 1080 );
		Bench( 2048, 768 );
		Bench( 1536, 1024 );
	}
	if( failures > 0 )
		std::printf( "%d failure(s)\n", failures );
	return failures == 0 ? 0 : 1;
}
