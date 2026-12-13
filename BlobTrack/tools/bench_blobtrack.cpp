// What a host pays per frame for P6 Overlay Blobs, the way a host pays it:
// frames submitted back to back with the GPU kept busy, one GL_TIME_ELAPSED
// query per frame, all read after the batch (no frame waits for the previous
// one). The input cycles through 8 pre-made frames of a moving scene, so the
// tracker really tracks and the overlay really draws.
//
// The GPU here is shared with whatever else runs (Arena, the desktop), so
// every case is printed next to a plain one-pass copy of the input measured in
// the same run: that ratio is the stable number, the milliseconds are not.
//
// Built with Release flags (-O3, no test spy) by tools/bench.sh.
// Usage: bench_blobtrack [WxH ...]   (default 1920x1080 2048x768)
#include "BlobTrackPlugin.h"

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace
{
double Percentile( std::vector< double > v, double p )
{
	if( v.empty() )
		return 0.0;
	std::sort( v.begin(), v.end() );
	return v[ std::min( v.size() - 1, static_cast< size_t >( p * static_cast< double >( v.size() ) ) ) ];
}

int NextPow2( int v )
{
	int p = 1;
	while( p < v )
		p *= 2;
	return p;
}

constexpr int kFrames = 8;

// Bench ni le merilnik: če plugin ne teče zares (InitGL ali ProcessOpenGL
// spodleti, readback se nikoli ne vrne, izhod je enak vhodu), main vrne 1.
int benchFailures = 0;

#define BENCH_CHECK( cond )                                                    \
	do                                                                         \
	{                                                                          \
		if( !( cond ) )                                                        \
		{                                                                      \
			std::printf( "  BENCH FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond ); \
			++benchFailures;                                                   \
		}                                                                      \
	} while( 0 )

std::vector< std::uint8_t > ReadFbo( GLuint fbo, int w, int h )
{
	std::vector< std::uint8_t > px( static_cast< size_t >( w ) * h * 4 );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glPixelStorei( GL_PACK_ALIGNMENT, 1 );
	glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	return px;
}

// `blobs` bright discs drifting across a dim gradient.
std::vector< GLuint > MakeScene( int w, int h, int hw, int hh, int blobs )
{
	std::vector< GLuint >       textures( kFrames );
	std::vector< std::uint8_t > px( static_cast< size_t >( hw ) * hh * 4 );
	for( int f = 0; f < kFrames; ++f )
	{
		std::fill( px.begin(), px.end(), 0 );
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				std::uint8_t* p = &px[ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
				p[ 0 ] = static_cast< std::uint8_t >( 20 + 40 * x / w );
				p[ 1 ] = static_cast< std::uint8_t >( 20 + 20 * y / h );
				p[ 2 ] = 40;
				p[ 3 ] = 255;
			}
		const int cols = static_cast< int >( std::ceil( std::sqrt( blobs * 16.0 / 9.0 ) ) );
		const int rows = ( blobs + cols - 1 ) / cols;
		const float r  = 0.3f * std::min( static_cast< float >( w ) / cols, static_cast< float >( h ) / rows );
		for( int i = 0; i < blobs; ++i )
		{
			const float cx = ( ( i % cols ) + 0.5f ) * w / cols + 6.0f * f * ( ( i % 3 ) - 1 );
			const float cy = ( ( i / cols ) + 0.5f ) * h / rows + 4.0f * f * ( ( i % 2 ) * 2 - 1 );
			for( int y = static_cast< int >( cy - r ); y <= static_cast< int >( cy + r ); ++y )
				for( int x = static_cast< int >( cx - r ); x <= static_cast< int >( cx + r ); ++x )
				{
					if( x < 0 || y < 0 || x >= w || y >= h || ( x - cx ) * ( x - cx ) + ( y - cy ) * ( y - cy ) > r * r )
						continue;
					std::uint8_t* p = &px[ ( static_cast< size_t >( y ) * hw + x ) * 4 ];
					p[ 0 ] = p[ 1 ] = p[ 2 ] = 240;
				}
		}
		glGenTextures( 1, &textures[ f ] );
		glBindTexture( GL_TEXTURE_2D, textures[ f ] );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	}
	glBindTexture( GL_TEXTURE_2D, 0 );
	return textures;
}

struct Result
{
	double gpuP10, gpuMedian, cpuMedian, cpuP90, cpuIdle;
};

template< typename Draw >
Result Measure( Draw&& draw )
{
	constexpr int         kRuns = 240;
	std::vector< GLuint > queries( kRuns );
	glGenQueries( kRuns, queries.data() );
	for( int i = 0; i < 30; ++i )
		draw( i );
	glFinish();
	std::vector< double > cpu, gpu, idle;
	for( int i = 0; i < kRuns; ++i )
	{
		glBeginQuery( GL_TIME_ELAPSED, queries[ i ] );
		const auto t0 = std::chrono::steady_clock::now();
		draw( i );
		const auto t1 = std::chrono::steady_clock::now();
		glEndQuery( GL_TIME_ELAPSED );
		cpu.push_back( std::chrono::duration< double, std::milli >( t1 - t0 ).count() );
	}
	for( int i = 0; i < kRuns; ++i )
	{
		GLuint64 ns = 0;
		glGetQueryObjectui64v( queries[ i ], GL_QUERY_RESULT, &ns );
		gpu.push_back( static_cast< double >( ns ) / 1e6 );
	}
	// CPU alone: the GPU drained before every call, so the call never waits
	// on a full command queue and only our own work and the driver's is timed.
	for( int i = 0; i < 60; ++i )
	{
		glFinish();
		const auto t0 = std::chrono::steady_clock::now();
		draw( i );
		const auto t1 = std::chrono::steady_clock::now();
		idle.push_back( std::chrono::duration< double, std::milli >( t1 - t0 ).count() );
	}
	glDeleteQueries( kRuns, queries.data() );
	return { Percentile( gpu, 0.1 ), Percentile( gpu, 0.5 ), Percentile( cpu, 0.5 ), Percentile( cpu, 0.9 ), Percentile( idle, 0.5 ) };
}

void Print( int w, int h, const char* label, const Result& r, double baseline )
{
	std::printf( "  %4dx%-4d %-34s GPU p10 %6.3f  med %6.3f ms (%4.1fx copy)   CPU med %6.3f  p90 %6.3f  idle-GPU %6.3f ms\n",
	             w, h, label, r.gpuP10, r.gpuMedian, baseline > 0.0 ? r.gpuMedian / baseline : 0.0, r.cpuMedian, r.cpuP90, r.cpuIdle );
}

void Bench( int w, int h )
{
	const int hw = NextPow2( w + 1 ), hh = NextPow2( h + 1 );
	GLuint    outTex = 0, fbo = 0;
	glGenTextures( 1, &outTex );
	glBindTexture( GL_TEXTURE_2D, outTex );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
	glViewport( 0, 0, w, h );

	const std::vector< GLuint > scene12 = MakeScene( w, h, hw, hh, 12 );
	const std::vector< GLuint > scene64 = MakeScene( w, h, hw, hh, 64 );

	// The baseline: one full-frame pass that copies the input, nothing else.
	ffglex::FFGLShader     copy;
	ffglex::FFGLScreenQuad quad;
	copy.Compile( "#version 410 core\nlayout( location = 0 ) in vec4 vPosition; layout( location = 1 ) in vec2 vUV; out vec2 uv;"
	              "void main(){ gl_Position = vPosition; uv = vUV; }",
	              "#version 410 core\nuniform sampler2D InputTexture; uniform vec2 MaxUV; in vec2 uv; out vec4 c;"
	              "void main(){ c = texture( InputTexture, uv * MaxUV ); }" );
	quad.Initialise();
	const GLint maxUVLoc = glGetUniformLocation( copy.GetGLID(), "MaxUV" );
	const Result base = Measure( [ & ]( int i ) {
		glUseProgram( copy.GetGLID() );
		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, scene12[ i % kFrames ] );
		glUniform2f( maxUVLoc, static_cast< float >( w ) / hw, static_cast< float >( h ) / hh );
		quad.Draw();
	} );
	Print( w, h, "baseline: plain copy pass", base, base.gpuMedian );

	BlobTrackPlugin    plugin;
	double             now = 0.0;
	plugin.SetClockForTests( [ & ] { return now; } );
	FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ) };
	if( plugin.InitGL( &vp ) != FF_SUCCESS )
	{
		std::printf( "  InitGL failed\n" );
		++benchFailures;
		return;
	}
	int  processFailures = 0;
	auto run = [ & ]( const std::vector< GLuint >& scene ) {
		return [ &, scene ]( int i ) {
			now += 1.0 / 60.0;
			FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( w ), static_cast< FFUInt32 >( h ), static_cast< FFUInt32 >( hw ), static_cast< FFUInt32 >( hh ), scene[ i % kFrames ] };
			FFGLTextureStruct*  list = &tex;
			ProcessOpenGLStruct gl   = { 1, &list, fbo };
			glBindFramebuffer( GL_FRAMEBUFFER, fbo );
			glViewport( 0, 0, w, h );
			if( plugin.ProcessOpenGL( &gl ) != FF_SUCCESS )
				++processFailures;
		};
	};

	Print( w, h, "defaults, 12 blobs", Measure( run( scene12 ) ), base.gpuMedian );
	const int tracked12 = static_cast< int >( plugin.TrackerForTests().Tracks().size() );
	plugin.SetFloatParameter( 7, 64.0f ); // Max Blobs
	plugin.SetFloatParameter( 14, 2.0f ); // Lines All
	plugin.SetFloatParameter( 15, 4.0f ); // Labels All
	plugin.SetFloatParameter( 5, 0.5f );  // Min Size: let the small discs through
	Print( w, h, "64 blobs, All lines, All labels", Measure( run( scene64 ) ), base.gpuMedian );
	const int tracked64 = static_cast< int >( plugin.TrackerForTests().Tracks().size() );
	plugin.SetFloatParameter( 13, 2.0f ); // Fill Invert
	plugin.SetFloatParameter( 12, 3.0f ); // Crosshair
	Print( w, h, "  + Crosshair, Fill Invert", Measure( run( scene64 ) ), base.gpuMedian );
	plugin.SetFloatParameter( 23, 0.0f ); // Mix 0
	Print( w, h, "Mix 0 (bypass)", Measure( run( scene12 ) ), base.gpuMedian );
	std::printf( "  %4dx%-4d tracked: %d blobs (12-disc scene), %d (64-disc scene); readback latency %d frame(s), %d skipped\n",
	             w, h, tracked12, tracked64, plugin.ReadbackStatsForTests().lastLatency, plugin.ReadbackStatsForTests().skipped );

	// Taktno, ~60 fps kot v Areni: GPU ima med sličicami čas, zato se mora
	// asinhroni readback res vračati. Zgornje meritve pošiljajo sličice brez
	// premora in tega ne dokažejo. Vrata so ohlapna (vsaj pol sličic pobranih,
	// zamik največ toliko kot obroč), da obremenjen GPU ne obarva testov rdeče;
	// porazdelitev zamikov se izpiše.
	{
		plugin.SetFloatParameter( 5, 2.0f );   // back to the defaults: Min Size
		plugin.SetFloatParameter( 7, 16.0f );  // Max Blobs
		plugin.SetFloatParameter( 12, 0.0f );  // Box
		plugin.SetFloatParameter( 13, 0.0f );  // Fill None
		plugin.SetFloatParameter( 14, 1.0f );  // Lines Nearest
		plugin.SetFloatParameter( 15, 1.0f );  // Labels ID
		plugin.SetFloatParameter( 23, 100.0f );// Mix
		const BlobTrackPlugin::ReadbackStats before = plugin.ReadbackStatsForTests();
		auto                                 paced  = run( scene12 );
		constexpr int                        kPaced = 90;
		const int                            ring   = BlobTrackPlugin::ReadbackRingSizeForTests();
		// latencies[ k ]: pobrani readbacki z zamikom k sličic; zadnji predal = več.
		std::vector< int > latencies( static_cast< size_t >( ring ) + 2, 0 );
		int                consumedSoFar = before.consumed;
		for( int i = 0; i < kPaced; ++i )
		{
			const auto t0 = std::chrono::steady_clock::now();
			paced( i );
			glFlush();
			const BlobTrackPlugin::ReadbackStats& now = plugin.ReadbackStatsForTests();
			if( now.consumed != consumedSoFar )
			{
				consumedSoFar = now.consumed;
				const int k   = std::min( std::max( now.lastLatency, 0 ), ring + 1 );
				++latencies[ static_cast< size_t >( k ) ];
			}
			std::this_thread::sleep_until( t0 + std::chrono::microseconds( 16667 ) );
		}
		const BlobTrackPlugin::ReadbackStats& after = plugin.ReadbackStatsForTests();
		const int consumed = after.consumed - before.consumed;
		std::printf( "  %4dx%-4d paced 60 fps, %d frames: %d consumed, %d not ready, %d skipped, %d tracked; latency",
		             w, h, kPaced, consumed, after.notReady - before.notReady, after.skipped - before.skipped,
		             static_cast< int >( plugin.TrackerForTests().Tracks().size() ) );
		for( int k = 0; k <= ring + 1; ++k )
			if( latencies[ static_cast< size_t >( k ) ] > 0 )
				std::printf( " %s%d:%d", k == ring + 1 ? ">" : "", k == ring + 1 ? ring : k, latencies[ static_cast< size_t >( k ) ] );
		std::printf( "\n" );
		BENCH_CHECK( consumed >= kPaced / 2 );
		BENCH_CHECK( latencies[ 0 ] == 0 && latencies[ static_cast< size_t >( ring ) + 1 ] == 0 );// 1..ring frames only
		BENCH_CHECK( after.mapFailures == 0 && after.fenceFailures == 0 );
		BENCH_CHECK( !plugin.TrackerForTests().Tracks().empty() );

		// The output at defaults is not the input: the boxes are really drawn.
		paced( 0 );
		const std::vector< std::uint8_t > out = ReadFbo( fbo, w, h );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glViewport( 0, 0, w, h );
		glUseProgram( copy.GetGLID() );
		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, scene12[ 0 ] );
		glUniform2f( maxUVLoc, static_cast< float >( w ) / hw, static_cast< float >( h ) / hh );
		quad.Draw();
		const std::vector< std::uint8_t > in = ReadFbo( fbo, w, h );
		size_t differing = 0;
		for( size_t i = 0; i < out.size(); i += 4 )
			if( out[ i ] != in[ i ] || out[ i + 1 ] != in[ i + 1 ] || out[ i + 2 ] != in[ i + 2 ] )
				++differing;
		std::printf( "  %4dx%-4d defaults: %zu of %d pixels differ from the input\n", w, h, differing, w * h );
		BENCH_CHECK( differing > 0 );
	}
	BENCH_CHECK( processFailures == 0 );

	plugin.DeInitGL();
	copy.FreeGLResources();
	quad.Release();
	glDeleteTextures( kFrames, scene12.data() );
	glDeleteTextures( kFrames, scene64.data() );
	glDeleteFramebuffers( 1, &fbo );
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

	std::printf( "P6 Overlay Blobs bench (Release flags, GPU shared: compare against the copy baseline)\n" );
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
	}
	if( benchFailures > 0 )
		std::printf( "BlobTrack bench: %d failed check(s)\n", benchFailures );
	return benchFailures == 0 ? 0 : 1;
}
