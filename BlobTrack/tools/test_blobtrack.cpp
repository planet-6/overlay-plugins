// Tests for P6 Overlay Blobs, no Resolume and no window:
//
//   1. BlobMath and BlobFont, the CPU code: time units, connected components
//      (against a flood-fill reference on random masks), the size filter, the
//      tracker (ID persistence, revival, release, smoothing), label text and
//      the overlay instances.
//   2. The REAL BlobTrackPlugin with its real shaders, offscreen in a CGL
//      context the way Arena runs it: a host FBO bound, the picture in a
//      padded texture with yellow padding (anything read past MaxUV would
//      show up as a blob), non-default host GL state that must come back,
//      ProcessOpenGL once per frame, time driven by hand. The plugin's
//      translation unit is compiled with tools/gl_spy.h force-included, so
//      every GL call that could stall the CPU is counted.
//
// Readback latency: a frame's mask is read back asynchronously and used on
// the NEXT frame at the earliest. The harness reads the output with a
// synchronous glReadPixels after every frame (that is the test's, not the
// plugin's), which completes all GPU work, so here the latency is exactly one
// frame: the boxes drawn in frame N describe the picture of frame N-1. In
// Arena it is one frame, occasionally two.
//
// PNG snapshots of a moving scene go to build/tests/. Run via tools/run_tests.sh.
#include "BlobFont.h"
#include "BlobMath.h"
#include "BlobTrackPlugin.h"

#include "gl_spy.h"
#undef glReadPixels
#undef glClientWaitSync
#undef glWaitSync
#undef glFinish
#undef glGetQueryObjectui64v
#undef glGetQueryObjectuiv
#undef glGetTexImage
#undef glMapBufferRange
#undef glFenceSync

#include <OpenGL/OpenGL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// The GL spy: what the plugin's translation unit calls instead.
// ---------------------------------------------------------------------------
GlSpyCounters& GlSpy()
{
	static GlSpyCounters counters;
	return counters;
}
void SpyReadPixels( GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* data )
{
	GLint pbo = 0, readFbo = 0;
	glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &pbo );
	glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &readFbo );
	++GlSpy().readPixels;
	if( pbo == 0 )
		++GlSpy().readPixelsNoPbo;
	if( readFbo == 0 )
		++GlSpy().readPixelsDefaultFb;
	glReadPixels( x, y, w, h, format, type, data );
}
// Kdaj je bila katera ograja ustvarjena (sličica harnessa), za
// fenceLatencyFrames. Kazalec se lahko ponovi, zato novejši vnos zamenja
// starejšega; seznam ostane kratek.
static std::vector< std::pair< GLsync, long > >& FenceFrames()
{
	static std::vector< std::pair< GLsync, long > > list;
	return list;
}
GLenum SpyClientWaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout )
{
	GlSpyCounters& spy = GlSpy();
	++spy.clientWaits;
	if( timeout != 0 )
		++spy.clientWaitsBlocking;
	if( ( flags & GL_SYNC_FLUSH_COMMANDS_BIT ) != 0 )
	{
		++spy.pollFrames;
		spy.pollFrameNotReady = spy.notReadyEveryN > 0 && spy.pollFrames % spy.notReadyEveryN == 0;
	}
	if( spy.pollFrameNotReady && spy.notReadyEveryN > 0 )
		return GL_TIMEOUT_EXPIRED;
	if( spy.fenceLatencyFrames > 0 )
		for( const auto& entry : FenceFrames() )
			if( entry.first == sync && spy.frame - entry.second < spy.fenceLatencyFrames )
				return GL_TIMEOUT_EXPIRED;
	return glClientWaitSync( sync, flags, timeout );
}
void SpyWaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout )
{
	++GlSpy().waitSyncs;
	glWaitSync( sync, flags, timeout );
}
void SpyFinish()
{
	++GlSpy().finishes;
	glFinish();
}
void SpyGetQueryObjectui64v( GLuint id, GLenum pname, GLuint64* params )
{
	++GlSpy().queryReads;
	glGetQueryObjectui64v( id, pname, params );
}
void SpyGetQueryObjectuiv( GLuint id, GLenum pname, GLuint* params )
{
	++GlSpy().queryReads;
	glGetQueryObjectuiv( id, pname, params );
}
void SpyGetTexImage( GLenum target, GLint level, GLenum format, GLenum type, void* pixels )
{
	++GlSpy().getTexImages;
	glGetTexImage( target, level, format, type, pixels );
}
void* SpyMapBufferRange( GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access )
{
	++GlSpy().maps;
	if( GlSpy().failNextMaps > 0 )
	{
		--GlSpy().failNextMaps;
		return nullptr;
	}
	return glMapBufferRange( target, offset, length, access );
}
GLsync SpyFenceSync( GLenum condition, GLbitfield flags )
{
	if( GlSpy().failNextFences > 0 )
	{
		--GlSpy().failNextFences;
		return nullptr;
	}
	GLsync sync = glFenceSync( condition, flags );
	auto&  list = FenceFrames();
	list.erase( std::remove_if( list.begin(), list.end(), [ sync ]( const std::pair< GLsync, long >& e ) { return e.first == sync; } ), list.end() );
	if( list.size() >= 32 )
		list.erase( list.begin() );
	list.emplace_back( sync, GlSpy().frame );
	return sync;
}

// Kar plugin pošlje v log gostitelja: test preveri, da so enkratna opozorila
// (BPM, napake readbacka) res zapisana.
std::vector< std::string >& Logs()
{
	static std::vector< std::string > lines;
	return lines;
}
void CaptureLog( char* line )
{
	Logs().push_back( line );
}
bool Logged( const char* needle )
{
	for( const std::string& line : Logs() )
		if( line.find( needle ) != std::string::npos )
			return true;
	return false;
}

static int failures = 0;
static int checks   = 0;

#define CHECK( cond )                                                     \
	do                                                                    \
	{                                                                     \
		++checks;                                                         \
		if( !( cond ) )                                                   \
		{                                                                 \
			std::printf( "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond ); \
			++failures;                                                   \
		}                                                                 \
	} while( 0 )

#define CHECK_NEAR( a, b, eps )                                                                        \
	do                                                                                                 \
	{                                                                                                  \
		++checks;                                                                                      \
		const double va_ = ( a ), vb_ = ( b );                                                         \
		if( !( std::fabs( va_ - vb_ ) <= ( eps ) ) )                                                   \
		{                                                                                              \
			std::printf( "FAIL %s:%d  %s = %.5f, expected %.5f\n", __FILE__, __LINE__, #a, va_, vb_ ); \
			++failures;                                                                                \
		}                                                                                              \
	} while( 0 )

using namespace blobmath;

// ---------------------------------------------------------------------------
// 1a. Time
// ---------------------------------------------------------------------------
static void TestTime()
{
	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 9 ) == Unit::Seconds );
	CHECK( std::string( UnitLabel( Unit::Beats ) ) == "beats" );

	CHECK( SanitizeBpm( 128.0f ) == 128.0f );
	CHECK( SanitizeBpm( 0.0f ) == kDefaultBpm );
	CHECK( SanitizeBpm( NAN ) == kDefaultBpm );
	CHECK( SanitizeBpm( 1e6f ) == kMaxBpm );

	CHECK( ElapsedUnits( Unit::Frames, 0.123, 120.0f ) == 1.0 );
	CHECK_NEAR( ElapsedUnits( Unit::Seconds, 0.02, 120.0f ), 0.02, 1e-12 );
	CHECK_NEAR( ElapsedUnits( Unit::Beats, 0.5, 120.0f ), 1.0, 1e-12 );// 120 BPM: half a second is a beat
	CHECK_NEAR( ElapsedUnits( Unit::Beats, 0.5, NAN ), 1.0, 1e-12 );   // broken BPM -> 120

	// Smoothing composes: two half steps = one whole step, at any split.
	const double whole = SmoothingStep( 0.1, 0.25 );
	const double half  = SmoothingStep( 0.05, 0.25 );
	CHECK_NEAR( 1.0 - ( 1.0 - half ) * ( 1.0 - half ), whole, 1e-12 );
	CHECK( SmoothingStep( 0.016, 0.0 ) == 1.0 );// 0 = snap
	CHECK( SmoothingStep( 0.0, 0.5 ) == 0.0 );

	// Keep falls to 1 % after fadeTime at any frame rate.
	for( double fps : { 24.0, 60.0, 144.0 } )
	{
		double left = 1.0;
		for( int i = 0; i < static_cast< int >( std::lround( 1.5 * fps ) ); ++i )
			left *= KeepFactor( 1.0 / fps, 1.5 );
		CHECK_NEAR( left, 0.01, 1e-9 );
	}
	CHECK( KeepFactor( 0.016, 0.0 ) == 0.0 );

	CHECK( ClampFrameSeconds( -1.0, 5.0 ) == 0.0 );
	CHECK( ClampFrameSeconds( 1.0, 3.0 ) == kMaxFrameSeconds );
	CHECK( ShouldReset( -1.0, 0.0 ) );
	CHECK( !ShouldReset( 1.0, 1.016 ) );
	CHECK( ShouldReset( 1.0, 1.6 ) );
	CHECK( ShouldReset( 2.0, 1.0 ) );
}

// ---------------------------------------------------------------------------
// 1b. Connected components
// ---------------------------------------------------------------------------
struct Mask
{
	int                         w, h;
	std::vector< std::uint8_t > v;
	Mask( int w_, int h_ ) :
		w( w_ ), h( h_ ), v( static_cast< size_t >( w_ * h_ ), 0 ) {}
	void Rect( int x0, int y0, int rw, int rh, std::uint8_t value = 255 )
	{
		for( int y = y0; y < y0 + rh; ++y )
			for( int x = x0; x < x0 + rw; ++x )
				if( x >= 0 && y >= 0 && x < w && y < h )
					v[ y * w + x ] = value;
	}
};

// Reference: breadth-first flood fill, 8-connected. Returns each component's
// coverage sum, sorted.
static std::vector< double > FloodAreas( const Mask& m, std::uint8_t on )
{
	std::vector< int >    seen( m.v.size(), 0 );
	std::vector< double > areas;
	std::vector< int >    queue;
	for( int i = 0; i < m.w * m.h; ++i )
	{
		if( m.v[ i ] < on || seen[ i ] )
			continue;
		double sum = 0.0;
		queue.assign( 1, i );
		seen[ i ] = 1;
		for( size_t q = 0; q < queue.size(); ++q )
		{
			const int c = queue[ q ], cx = c % m.w, cy = c / m.w;
			sum += m.v[ c ] / 255.0;
			for( int dy = -1; dy <= 1; ++dy )
				for( int dx = -1; dx <= 1; ++dx )
				{
					const int nx = cx + dx, ny = cy + dy;
					if( nx < 0 || ny < 0 || nx >= m.w || ny >= m.h )
						continue;
					const int n = ny * m.w + nx;
					if( m.v[ n ] >= on && !seen[ n ] )
					{
						seen[ n ] = 1;
						queue.push_back( n );
					}
				}
		}
		areas.push_back( sum );
	}
	std::sort( areas.begin(), areas.end() );
	return areas;
}

static void TestLabeling()
{
	Labeler             labeler;
	std::vector< Blob > blobs;

	// Empty.
	{
		Mask m( 20, 10 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.empty() );
	}
	// Two separate rectangles: exact boxes and centroids (full coverage).
	{
		Mask m( 40, 20 );
		m.Rect( 2, 3, 6, 4 );
		m.Rect( 20, 10, 10, 8 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.size() == 2 );
		if( blobs.size() == 2 )
		{
			CHECK_NEAR( blobs[ 0 ].x0 * 40, 2.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].x1 * 40, 8.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].y0 * 20, 3.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].y1 * 20, 7.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].cx * 40, 5.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].cy * 20, 5.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].area, 24.0 / 800.0, 1e-6 );
			CHECK_NEAR( blobs[ 1 ].cx * 40, 25.0, 1e-4 );
			CHECK_NEAR( blobs[ 1 ].cy * 20, 14.0, 1e-4 );
		}
		// Labels() agrees with the blobs.
		CHECK( labeler.Labels()[ 3 * 40 + 2 ] == 1 );
		CHECK( labeler.Labels()[ 10 * 40 + 20 ] == 2 );
		CHECK( labeler.Labels()[ 0 ] == 0 );
	}
	// Diagonal neighbours are connected (8-connectivity), both diagonals.
	{
		Mask m( 10, 10 );
		m.Rect( 1, 1, 1, 1 );
		m.Rect( 2, 2, 1, 1 );
		m.Rect( 3, 1, 1, 1 );// SE of (2,2) seen from the row above
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.size() == 1 );
	}
	// A U opening downward in scan order: two provisional labels that only
	// meet in the last row must merge. And a comb: many merges in one row.
	{
		Mask m( 12, 8 );
		m.Rect( 1, 0, 2, 6 );
		m.Rect( 8, 0, 2, 6 );
		m.Rect( 1, 6, 9, 2 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.size() == 1 );
		Mask comb( 30, 6 );
		for( int x = 0; x < 30; x += 2 )
			comb.Rect( x, 0, 1, 5 );
		comb.Rect( 0, 5, 30, 1 );
		labeler.Label( comb.v.data(), comb.w, comb.h, kOnLevel, blobs );
		CHECK( blobs.size() == 1 );
	}
	// Below the on-level is background.
	{
		Mask m( 10, 10 );
		m.Rect( 2, 2, 3, 3, kOnLevel - 1 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.empty() );
	}
	// Sub-cell edges: a half-covered column on the left puts the edge half a
	// cell in; a lone partial cell gets a centred box as wide as its coverage.
	{
		Mask m( 20, 10 );
		m.Rect( 5, 2, 4, 4 );
		m.Rect( 4, 2, 1, 4, 128 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( blobs.size() == 1 );
		if( blobs.size() == 1 )
		{
			CHECK_NEAR( blobs[ 0 ].x0 * 20, 4.0 + 1.0 - 128.0 / 255.0, 1e-4 );
			CHECK_NEAR( blobs[ 0 ].x1 * 20, 9.0, 1e-4 );
		}
		Mask lone( 10, 10 );
		lone.Rect( 3, 3, 1, 1, 102 );// 0.4
		labeler.Label( lone.v.data(), lone.w, lone.h, kOnLevel, blobs );
		CHECK( blobs.size() == 1 );
		if( blobs.size() == 1 )
		{
			CHECK_NEAR( ( blobs[ 0 ].x1 - blobs[ 0 ].x0 ) * 10, 0.4, 1e-3 );
			CHECK_NEAR( ( blobs[ 0 ].x0 + blobs[ 0 ].x1 ) * 0.5 * 10, 3.5, 1e-4 );
			CHECK_NEAR( ( blobs[ 0 ].y1 - blobs[ 0 ].y0 ) * 10, 0.4, 1e-3 );
		}
	}
	// Random masks against the flood fill: same components, same areas.
	{
		std::mt19937 rng( 1234 );
		bool         allMatch = true;
		for( int round = 0; round < 200; ++round )
		{
			const int w = 8 + static_cast< int >( rng() % 60 ), h = 6 + static_cast< int >( rng() % 40 );
			Mask      m( w, h );
			const double density = 0.2 + 0.4 * ( rng() % 1000 ) / 1000.0;
			for( auto& c : m.v )
				c = ( rng() % 1000 ) / 1000.0 < density ? static_cast< std::uint8_t >( 40 + rng() % 216 ) : 0;
			labeler.Label( m.v.data(), w, h, kOnLevel, blobs );
			std::vector< double > got;
			for( const Blob& b : blobs )
				got.push_back( b.area * w * h );
			std::sort( got.begin(), got.end() );
			const std::vector< double > want = FloodAreas( m, kOnLevel );
			if( got.size() != want.size() )
				allMatch = false;
			else
				for( size_t i = 0; i < got.size(); ++i )
					if( std::fabs( got[ i ] - want[ i ] ) > 1e-3 )
						allMatch = false;
		}
		CHECK( allMatch );
	}
	// No reallocation once warm: the same mask twice keeps the buffers.
	{
		Mask m( 160, 90 );
		m.Rect( 10, 10, 30, 20 );
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		const int* before = labeler.Labels().data();
		const Blob* blobsBefore = blobs.data();
		labeler.Label( m.v.data(), m.w, m.h, kOnLevel, blobs );
		CHECK( labeler.Labels().data() == before );
		CHECK( blobs.data() == blobsBefore );
	}
}

static Blob BlobAt( float cx, float cy, float w, float h )
{
	Blob b;
	b.cx = cx, b.cy = cy;
	b.x0 = cx - w / 2, b.x1 = cx + w / 2, b.y0 = cy - h / 2, b.y1 = cy + h / 2;
	b.area = w * h;
	return b;
}

static void TestFilter()
{
	const float         aspect = 16.0f / 9.0f;
	std::vector< Blob > blobs;
	// A 0.1 x 0.1 (of width/height) blob: side sqrt( 0.01 * 16/9 ) = 13.3 % of height.
	CHECK_NEAR( BlobSizePercent( BlobAt( 0.5f, 0.5f, 0.1f, 0.1f ), aspect ), 13.333, 0.01 );

	blobs = { BlobAt( 0.1f, 0.1f, 0.01f, 0.01f ), BlobAt( 0.5f, 0.5f, 0.1f, 0.1f ), BlobAt( 0.5f, 0.5f, 0.9f, 0.9f ),
		      BlobAt( 0.8f, 0.2f, 0.05f, 0.05f ), BlobAt( 0.2f, 0.8f, 0.2f, 0.1f ) };
	FilterBlobs( blobs, 2.0f, 60.0f, 16, aspect );
	CHECK( blobs.size() == 3 );// the 1.3 % speck and the 120 % slab are gone
	if( blobs.size() == 3 )
	{
		CHECK_NEAR( blobs[ 0 ].area, 0.02, 1e-6 );// largest first
		CHECK_NEAR( blobs[ 2 ].area, 0.0025, 1e-6 );
	}
	FilterBlobs( blobs, 2.0f, 60.0f, 2, aspect );
	CHECK( blobs.size() == 2 );
	CHECK_NEAR( blobs[ 1 ].area, 0.01, 1e-6 );// the two largest stay
	FilterBlobs( blobs, 0.0f, 100.0f, 0, aspect );
	CHECK( blobs.empty() );
}

// ---------------------------------------------------------------------------
// 1c. Tracking
// ---------------------------------------------------------------------------
static const Track* FindId( const Tracker& t, int id )
{
	for( const Track& tr : t.Tracks() )
		if( tr.id == id )
			return &tr;
	return nullptr;
}

static void TestTracker()
{
	const float  aspect = 16.0f / 9.0f;
	const double dt     = 1.0 / 60.0;

	// IDs persist while three blobs move 1 % of the height per update, on
	// different paths, one of them passing near another.
	{
		Tracker t;
		std::vector< Blob > blobs;
		bool    stable = true;
		for( int f = 0; f < 120; ++f )
		{
			const float s = f * 0.01f;
			blobs = { BlobAt( 0.1f + s * 0.5f, 0.3f, 0.05f, 0.05f ), BlobAt( 0.9f - s * 0.4f, 0.35f, 0.08f, 0.08f ),
				      BlobAt( 0.5f, 0.9f - s * 0.5f, 0.04f, 0.06f ) };
			t.Update( blobs, 0.2f, aspect );
			t.Advance( dt, 0.0, 0.3 );
			if( f == 0 )
			{
				CHECK( t.Tracks().size() == 3 );
				continue;
			}
			stable = stable && t.Tracks().size() == 3 && FindId( t, 1 ) && FindId( t, 2 ) && FindId( t, 3 );
			if( stable )
			{
				stable = stable && std::fabs( FindId( t, 1 )->x - blobs[ 0 ].cx ) < 1e-5f;
				stable = stable && std::fabs( FindId( t, 2 )->x - blobs[ 1 ].cx ) < 1e-5f;
				stable = stable && std::fabs( FindId( t, 3 )->y - blobs[ 2 ].cy ) < 1e-5f;
			}
		}
		CHECK( stable );
		CHECK( t.NextId() == 4 );
	}
	// A blob that vanishes lingers (fading), is revived within Linger with its
	// ID, and is released after Linger; a later blob gets a NEW id.
	{
		Tracker             t;
		std::vector< Blob > one = { BlobAt( 0.5f, 0.5f, 0.1f, 0.1f ) }, none;
		t.Update( one, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.3 );
		CHECK( t.Tracks().size() == 1 && t.Tracks()[ 0 ].id == 1 );
		for( int f = 0; f < 6; ++f )// 0.1 s missing
		{
			t.Update( none, 0.2f, aspect );
			t.Advance( dt, 0.0, 0.3 );
		}
		CHECK( t.Tracks().size() == 1 && t.Tracks()[ 0 ].missing );
		CHECK_NEAR( TrackFade( t.Tracks()[ 0 ], 0.3 ), 1.0 - 0.1 / 0.3, 1e-6 );
		std::vector< Blob > back = { BlobAt( 0.52f, 0.5f, 0.1f, 0.1f ) };
		t.Update( back, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.3 );
		CHECK( t.Tracks().size() == 1 && t.Tracks()[ 0 ].id == 1 && !t.Tracks()[ 0 ].missing );// revived
		int framesToRelease = 0;
		while( !t.Tracks().empty() && framesToRelease < 100 )
		{
			t.Update( none, 0.2f, aspect );
			t.Advance( dt, 0.0, 0.3 );
			++framesToRelease;
		}
		CHECK( framesToRelease == 18 );// 0.3 s at 60 fps
		t.Update( one, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.3 );
		CHECK( t.Tracks().size() == 1 && t.Tracks()[ 0 ].id == 2 );// released IDs are not reused
	}
	// Linger 0: gone in the same frame it was missed.
	{
		Tracker             t;
		std::vector< Blob > one = { BlobAt( 0.5f, 0.5f, 0.1f, 0.1f ) }, none;
		t.Update( one, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.0 );
		t.Update( none, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.0 );
		CHECK( t.Tracks().empty() );
	}
	// A jump past Max Move is a new blob; the old one lingers.
	{
		Tracker             t;
		std::vector< Blob > a = { BlobAt( 0.2f, 0.5f, 0.05f, 0.05f ) }, b = { BlobAt( 0.6f, 0.5f, 0.05f, 0.05f ) };
		t.Update( a, 0.2f, aspect );
		t.Advance( dt, 0.0, 0.3 );
		t.Update( b, 0.2f, aspect );// 0.4 wide * 16/9 = 0.71 heights away
		t.Advance( dt, 0.0, 0.3 );
		CHECK( t.Tracks().size() == 2 );
		CHECK( FindId( t, 2 ) != nullptr && !FindId( t, 2 )->missing );
		CHECK( FindId( t, 1 ) != nullptr && FindId( t, 1 )->missing );
	}
	// Greedy picks the globally nearest pair first: two tracks, two blobs, the
	// blob between them goes to the one it is nearer to.
	{
		Tracker             t;
		std::vector< Blob > a = { BlobAt( 0.30f, 0.5f, 0.05f, 0.05f ), BlobAt( 0.40f, 0.5f, 0.05f, 0.05f ) };
		t.Update( a, 0.5f, 1.0f );
		t.Advance( dt, 0.0, 0.3 );
		std::vector< Blob > b = { BlobAt( 0.37f, 0.5f, 0.05f, 0.05f ), BlobAt( 0.46f, 0.5f, 0.05f, 0.05f ) };
		t.Update( b, 0.5f, 1.0f );
		t.Advance( dt, 0.0, 0.3 );
		CHECK( FindId( t, 2 ) && std::fabs( FindId( t, 2 )->tx - 0.37f ) < 1e-6f );// 0.03 away beats 0.07
		CHECK( FindId( t, 1 ) && std::fabs( FindId( t, 1 )->tx - 0.46f ) < 1e-6f );
	}
	// Smoothing. A small step (jitter, well inside kCatchUpDistance) is
	// smoothed with nearly the full time constant; a big one (a real move)
	// is caught up much faster than plain exponential smoothing would. Both
	// the same at 30 and 120 fps.
	{
		CHECK_NEAR( AdaptiveRemaining( 0.0, 0.1, 0.1 ), std::exp( -1.0 ), 1e-12 );
		CHECK_NEAR( AdaptiveRemaining( 1e-6, 0.1, 0.1 ), std::exp( -1.0 ), 1e-4 );
		CHECK( AdaptiveRemaining( 0.05, 0.1, 0.1 ) < 0.1 );
		CHECK( AdaptiveRemaining( 0.05, 0.1, 0.0 ) == 0.0 );
		// Composes: two half steps = one whole step.
		{
			const double d0 = 0.03, first = AdaptiveRemaining( d0, 0.05, 0.1 );
			CHECK_NEAR( first * AdaptiveRemaining( d0 * first, 0.05, 0.1 ), AdaptiveRemaining( d0, 0.1, 0.1 ), 1e-12 );
		}
		double finals[ 2 ][ 2 ] = {};
		int    k                = 0;
		for( double fps : { 30.0, 120.0 } )
		{
			int s = 0;
			for( float step : { 0.001f, 0.1f } )
			{
				Tracker             t;
				std::vector< Blob > a = { BlobAt( 0.2f, 0.5f, 0.1f, 0.1f ) }, b = { BlobAt( 0.2f + step, 0.5f, 0.1f, 0.1f ) };
				t.Update( a, 0.5f, 1.0f );
				t.Advance( 1.0 / fps, 0.1, 0.3 );
				t.Update( b, 0.5f, 1.0f );
				for( int i = 0; i < static_cast< int >( std::lround( 0.1 * fps ) ); ++i )
					t.Advance( 1.0 / fps, 0.1, 0.3 );
				finals[ k ][ s++ ] = ( t.Tracks()[ 0 ].tx - t.Tracks()[ 0 ].x ) / step;// fraction still to go
			}
			++k;
		}
		CHECK( finals[ 0 ][ 0 ] > 0.33 && finals[ 0 ][ 0 ] < std::exp( -1.0 ) + 0.01 );// ~exp( -1 ): jitter is smoothed
		CHECK( finals[ 0 ][ 1 ] < 0.1 );                                                   // a real move is followed
		CHECK_NEAR( finals[ 0 ][ 0 ], finals[ 1 ][ 0 ], 1e-4 );
		CHECK_NEAR( finals[ 0 ][ 1 ], finals[ 1 ][ 1 ], 1e-4 );
		// Smoothing 0 snaps.
		Tracker             t;
		std::vector< Blob > a = { BlobAt( 0.2f, 0.5f, 0.1f, 0.1f ) }, b = { BlobAt( 0.4f, 0.5f, 0.2f, 0.1f ) };
		t.Update( a, 0.5f, 1.0f );
		t.Advance( dt, 0.0, 0.3 );
		t.Update( b, 0.5f, 1.0f );
		t.Advance( dt, 0.0, 0.3 );
		CHECK( t.Tracks()[ 0 ].x == t.Tracks()[ 0 ].tx && t.Tracks()[ 0 ].w == t.Tracks()[ 0 ].tw && t.Tracks()[ 0 ].tx == 0.4f );
	}
	// Room for kMaxTracks, no more; Reset starts IDs at 1 again.
	{
		Tracker             t;
		std::vector< Blob > many;
		for( int i = 0; i < 200; ++i )
			many.push_back( BlobAt( ( i % 20 ) / 20.0f, ( i / 20 ) / 10.0f, 0.01f, 0.01f ) );
		t.Update( many, 0.01f, 1.0f );
		CHECK( static_cast< int >( t.Tracks().size() ) == kMaxTracks );
		t.Reset();
		CHECK( t.Tracks().empty() && t.NextId() == 1 );
	}
}

// ---------------------------------------------------------------------------
// 1d. Labels, font and overlay
// ---------------------------------------------------------------------------
static Track TrackAt( int id, float x, float y, float w, float h )
{
	Track t;
	t.id = id;
	t.x = t.tx = x, t.y = t.ty = y, t.w = t.tw = w, t.h = t.th = h;
	return t;
}

static int CountKind( const std::vector< Instance >& v, int kind )
{
	int n = 0;
	for( const Instance& i : v )
		n += static_cast< int >( i.b[ 2 ] + 0.5f ) == kind ? 1 : 0;
	return n;
}

static void TestOverlay()
{
	char  lines[ kMaxLabelLines ][ kMaxLabelChars ];
	Track t = TrackAt( 12, 0.25f, 0.75f, 0.1f, 0.2f );
	CHECK( FormatLabel( t, kLabelsNone, 1920, 1080, lines ) == 0 );
	CHECK( FormatLabel( t, kLabelsId, 1920, 1080, lines ) == 1 && std::string( lines[ 0 ] ) == "ID 12" );
	CHECK( FormatLabel( t, kLabelsCoordinates, 1920, 1080, lines ) == 1 && std::string( lines[ 0 ] ) == "480,270" );// top-left origin
	CHECK( FormatLabel( t, kLabelsSize, 1920, 1080, lines ) == 1 && std::string( lines[ 0 ] ) == "192x216" );
	CHECK( FormatLabel( t, kLabelsAll, 1920, 1080, lines ) == 3 && std::string( lines[ 2 ] ) == "192x216" );

	// Every character a label can contain has a glyph, and no two glyphs are alike.
	for( const char* c = "0123456789ID,x-"; *c; ++c )
		CHECK( blobfont::HasGlyph( static_cast< unsigned char >( *c ) ) );
	{
		bool distinct = true;
		for( int a = 33; a < 128; ++a )
			for( int b = a + 1; b < 128; ++b )
			{
				if( !blobfont::HasGlyph( a ) || !blobfont::HasGlyph( b ) )
					continue;
				bool same = true;
				for( int r = 0; r < blobfont::kGlyphH && same; ++r )
					for( int c = 0; c < blobfont::kGlyphW && same; ++c )
						same = blobfont::Pixel( a, c, r ) == blobfont::Pixel( b, c, r );
				distinct = distinct && !same;
			}
		CHECK( distinct );
		std::vector< std::uint8_t > atlas;
		blobfont::BuildAtlas( atlas );
		CHECK( atlas.size() == static_cast< size_t >( blobfont::kAtlasW * blobfont::kAtlasH ) );
		CHECK( atlas[ 0 * blobfont::kAtlasW + '1' * blobfont::kCellW + 2 ] == 255 );// top of the "1"
		CHECK( atlas[ 0 * blobfont::kAtlasW + '1' * blobfont::kCellW + 0 ] == 0 );
		CHECK( !blobfont::Pixel( 'q', 2, 3 ) );// no lower case but x
	}

	// Instances per style / lines / labels.
	std::vector< Track > tracks = { TrackAt( 1, 0.2f, 0.5f, 0.1f, 0.1f ), TrackAt( 2, 0.4f, 0.5f, 0.1f, 0.1f ),
		                            TrackAt( 3, 0.8f, 0.5f, 0.1f, 0.1f ), TrackAt( 4, 0.8f, 0.9f, 0.05f, 0.05f ) };
	OverlayParams p;
	p.labels = kLabelsNone;
	p.lines  = kLinesNone;
	std::vector< Instance > out;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 16 && CountKind( out, kKindSegment ) == 16 );// 4 boxes x 4 edges
	p.style = kStyleCorners;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 32 );
	p.style = kStyleCircle;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 4 && CountKind( out, kKindRing ) == 4 );
	p.style = kStyleCrosshair;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( CountKind( out, kKindRing ) == 4 && CountKind( out, kKindSegment ) == 16 );
	p.style = kStyleBox;
	p.lines = kLinesAll;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 16 + 6 );
	p.lines = kLinesChain;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 16 + 3 );
	// Nearest: 1<->2 mutual, 3<->4 mutual (0.4 high = 432 px < 0.4 wide = 768 px): two lines.
	p.lines = kLinesNearest;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 16 + 2 );
	p.lines  = kLinesNone;
	p.labels = kLabelsId;// "ID 1" .. "ID 4": 3 glyphs each (the space draws nothing)
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( CountKind( out, kKindGlyph ) == 12 );
	p.fill = kFillInvert;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( CountKind( out, kKindFill ) == 4 );
	// A lingering track draws at its fade, a fully faded one not at all.
	tracks[ 0 ].missing = true;
	tracks[ 0 ].lost    = 0.15;
	tracks[ 1 ].missing = true;
	tracks[ 1 ].lost    = 0.3;
	p.fill   = kFillNone;
	p.labels = kLabelsNone;
	BuildOverlay( tracks, p, out, 10000 );
	CHECK( out.size() == 12 );
	CHECK_NEAR( out[ 0 ].b[ 1 ], 0.5, 1e-6 );
	// The cap holds.
	BuildOverlay( tracks, p, out, 5 );
	CHECK( out.size() == 5 );

	// OverlayBounds: zajame vsak četverokotnik (z rezervo), obrezan na sliko.
	{
		int box[ 4 ] = { 9, 9, 9, 9 };
		OverlayBounds( {}, 1920, 1080, box );
		CHECK( box[ 0 ] == 0 && box[ 1 ] == 0 && box[ 2 ] == 0 && box[ 3 ] == 0 );// prazno
		Instance seg = { { 100.0f, 200.0f, 300.0f, 200.0f }, { 1.0f, 1.0f, static_cast< float >( kKindSegment ), 0.0f } };
		OverlayBounds( { seg }, 1920, 1080, box );
		// doseg 1 + 1 px, po osi največ 2 * doseg + 1 = 5 px
		CHECK( box[ 0 ] <= 98 && box[ 1 ] <= 198 && box[ 2 ] >= 302 && box[ 3 ] >= 202 );
		CHECK( box[ 0 ] >= 90 && box[ 2 ] <= 310 );
		Instance ring = { { 1900.0f, 10.0f, 50.0f, 0.0f }, { 1.0f, 1.0f, static_cast< float >( kKindRing ), 0.0f } };
		OverlayBounds( { seg, ring }, 1920, 1080, box );
		CHECK( box[ 0 ] <= 98 && box[ 1 ] == 0 && box[ 2 ] == 1920 && box[ 3 ] >= 202 );// obrezano
		Instance off = { { 3000.0f, 3000.0f, 3100.0f, 3100.0f }, { 1.0f, 1.0f, static_cast< float >( kKindFill ), 0.0f } };
		OverlayBounds( { off }, 1920, 1080, box );
		CHECK( box[ 2 ] - box[ 0 ] <= 0 );// vse zunaj slike: nič
		Instance bad = { { NAN, 0.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, static_cast< float >( kKindSegment ), 0.0f } };
		OverlayBounds( { bad }, 1920, 1080, box );
		CHECK( box[ 0 ] == 0 && box[ 1 ] == 0 && box[ 2 ] == 1920 && box[ 3 ] == 1080 );// nekončno: cela slika
		Instance badWidth = { { 100.0f, 200.0f, 300.0f, 200.0f }, { NAN, 1.0f, static_cast< float >( kKindSegment ), 0.0f } };
		OverlayBounds( { badWidth }, 1920, 1080, box );
		CHECK( box[ 0 ] == 0 && box[ 1 ] == 0 && box[ 2 ] == 1920 && box[ 3 ] == 1080 );// nekončna širina: cela slika
		// Vse instance iz BuildOverlay so znotraj (oglišča po blobtrack_overlay.vert).
		p.lines  = kLinesAll;
		p.labels = kLabelsAll;
		p.fill   = kFillTint;
		p.style  = kStyleCrosshair;
		BuildOverlay( tracks, p, out, 10000 );
		OverlayBounds( out, 1920, 1080, box );
		bool inside = !out.empty();
		for( const Instance& in : out )
		{
			const int kind = static_cast< int >( in.b[ 2 ] + 0.5f );
			if( kind == kKindRing )
				inside = inside && in.a[ 0 ] - in.a[ 2 ] >= box[ 0 ] && in.a[ 0 ] + in.a[ 2 ] <= box[ 2 ];
			else if( kind != kKindSegment )
				inside = inside && std::max( 0.0f, in.a[ 0 ] ) >= box[ 0 ] && std::min( 1920.0f, in.a[ 2 ] ) <= box[ 2 ] &&
				         std::max( 0.0f, in.a[ 1 ] ) >= box[ 1 ] && std::min( 1080.0f, in.a[ 3 ] ) <= box[ 3 ];
		}
		CHECK( inside );
		p.lines  = kLinesNone;
		p.labels = kLabelsNone;
		p.fill   = kFillNone;
		p.style  = kStyleBox;
	}

	// Label placement: above the box, inside the frame, whole pixels.
	{
		OverlayParams q;
		q.fontScale = 2;
		float x = 0, y = 0;
		Track top = TrackAt( 1, 0.5f, 0.98f, 0.1f, 0.04f );// box touches the top: label goes below
		LabelOrigin( top, q, 1, 4, 0, x, y );
		CHECK( y + 14 <= ( 0.98f - 0.02f ) * 1080.0f );
		Track mid = TrackAt( 1, 0.5f, 0.5f, 0.1f, 0.1f );
		LabelOrigin( mid, q, 1, 4, 0, x, y );
		CHECK( y >= 0.55f * 1080.0f && y < 0.55f * 1080.0f + 6.0f );
		CHECK( x == std::floor( x ) && y == std::floor( y ) );
		Track edge = TrackAt( 1, 0.0f, 0.5f, 0.1f, 0.1f );// box hangs off the left
		LabelOrigin( edge, q, 1, 4, 0, x, y );
		CHECK( x == 0.0f );
	}
}

// ---------------------------------------------------------------------------
// 2. The plugin, offscreen
// ---------------------------------------------------------------------------
namespace
{
struct Rgba
{
	float r, g, b, a;
};

struct Picture
{
	int                 w, h;
	std::vector< Rgba > px;
	Picture( int w_, int h_, Rgba fill = { 0.0f, 0.0f, 0.0f, 1.0f } ) :
		w( w_ ), h( h_ ), px( static_cast< size_t >( w_ * h_ ), fill ) {}
	// Top-down picture coordinates.
	void Rect( int x0, int y0, int rw, int rh, Rgba c )
	{
		for( int y = y0; y < y0 + rh; ++y )
			for( int x = x0; x < x0 + rw; ++x )
				if( x >= 0 && y >= 0 && x < w && y < h )
					px[ y * w + x ] = c;
	}
	void Disc( float cx, float cy, float r, Rgba c )
	{
		for( int y = 0; y < h; ++y )
			for( int x = 0; x < w; ++x )
			{
				const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
				if( dx * dx + dy * dy <= r * r )
					px[ y * w + x ] = c;
			}
	}
};

const Rgba kWhite = { 1, 1, 1, 1 };

int NextPow2( int v )
{
	int p = 1;
	while( p < v )
		p *= 2;
	return p;
}

// Writes a PNG with stored (uncompressed) deflate blocks: stdlib only.
void WritePng( const std::string& path, const std::vector< std::uint8_t >& rgba, int w, int h )
{
	std::vector< std::uint8_t > raw;
	for( int y = h - 1; y >= 0; --y )// GL rows are bottom-up
	{
		raw.push_back( 0 );
		raw.insert( raw.end(), rgba.begin() + y * w * 4, rgba.begin() + ( y + 1 ) * w * 4 );
	}
	auto crc = []( const std::uint8_t* d, size_t n, std::uint32_t c = 0xffffffffu ) {
		for( size_t i = 0; i < n; ++i )
		{
			c ^= d[ i ];
			for( int k = 0; k < 8; ++k )
				c = ( c >> 1 ) ^ ( 0xedb88320u & ( 0u - ( c & 1u ) ) );
		}
		return c;
	};
	std::vector< std::uint8_t > z = { 0x78, 0x01 };
	std::uint32_t               a = 1, b = 0;
	for( std::uint8_t v : raw )
	{
		a = ( a + v ) % 65521;
		b = ( b + a ) % 65521;
	}
	for( size_t off = 0; off < raw.size(); off += 65535 )
	{
		const size_t n = std::min< size_t >( 65535, raw.size() - off );
		z.push_back( off + n == raw.size() ? 1 : 0 );
		z.push_back( n & 0xff );
		z.push_back( n >> 8 );
		z.push_back( ~n & 0xff );
		z.push_back( ( ~n >> 8 ) & 0xff );
		z.insert( z.end(), raw.begin() + off, raw.begin() + off + n );
	}
	const std::uint32_t adler = ( b << 16 ) | a;
	for( int s = 24; s >= 0; s -= 8 )
		z.push_back( ( adler >> s ) & 0xff );

	FILE* f = std::fopen( path.c_str(), "wb" );
	if( !f )
		return;
	auto be32 = [ & ]( std::uint32_t v ) {
		std::uint8_t q[ 4 ] = { std::uint8_t( v >> 24 ), std::uint8_t( v >> 16 ), std::uint8_t( v >> 8 ), std::uint8_t( v ) };
		std::fwrite( q, 1, 4, f );
	};
	auto chunk = [ & ]( const char* type, const std::vector< std::uint8_t >& data ) {
		be32( static_cast< std::uint32_t >( data.size() ) );
		std::vector< std::uint8_t > td( type, type + 4 );
		td.insert( td.end(), data.begin(), data.end() );
		std::fwrite( td.data(), 1, td.size(), f );
		be32( crc( td.data(), td.size() ) ^ 0xffffffffu );
	};
	const std::uint8_t sig[ 8 ] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	std::fwrite( sig, 1, 8, f );
	std::vector< std::uint8_t > ihdr = { std::uint8_t( w >> 24 ), std::uint8_t( w >> 16 ), std::uint8_t( w >> 8 ), std::uint8_t( w ),
		                                 std::uint8_t( h >> 24 ), std::uint8_t( h >> 16 ), std::uint8_t( h >> 8 ), std::uint8_t( h ),
		                                 8, 6, 0, 0, 0 };
	chunk( "IHDR", ihdr );
	chunk( "IDAT", z );
	chunk( "IEND", {} );
	std::fclose( f );
}

// Parameter indices, as the panel shows them.
enum : unsigned int
{
	P_SOURCE = 0,
	P_THRESHOLD,
	P_SOFTNESS,
	P_KEY_HUE,
	P_ADAPT,
	P_MIN_SIZE,
	P_MAX_SIZE,
	P_MAX_BLOBS,
	P_MAX_MOVE,
	P_SMOOTHING,
	P_LINGER,
	P_UNIT,
	P_STYLE,
	P_FILL,
	P_LINES,
	P_LABELS,
	P_COLOR_H,
	P_COLOR_S,
	P_COLOR_B,
	P_COLOR_A,
	P_LINE_WIDTH,
	P_FONT_SIZE,
	P_BACKGROUND,
	P_MIX
};

class Harness
{
public:
	Harness( int w, int h ) :
		W( w ), H( h ), HW( NextPow2( w + 1 ) ), HH( NextPow2( h + 1 ) ) {}

	bool Init()
	{
		// The picture lives in a bigger "hardware" texture, like Arena's, with
		// bright yellow padding: a tap past MaxUV would read it as a blob.
		glGenTextures( 1, &inputTex );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		std::vector< std::uint8_t > pad( HW * HH * 4, 0 );
		for( size_t i = 0; i < pad.size(); i += 4 )
			pad[ i ] = pad[ i + 1 ] = pad[ i + 3 ] = 255;
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, HW, HH, 0, GL_RGBA, GL_UNSIGNED_BYTE, pad.data() );

		glGenTextures( 1, &outTex );
		glBindTexture( GL_TEXTURE_2D, outTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glGenTextures( 1, &hostTex );
		glBindTexture( GL_TEXTURE_2D, hostTex );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glGenFramebuffers( 1, &hostFbo );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
		if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			return false;
		glViewport( 0, 0, W, H );

		// Host state that is NOT the FFGL default, so "restored" means
		// restored and not merely reset to 0.
		glGenVertexArrays( 1, &hostVao );
		glGenBuffers( 1, &hostBuffer );
		const char* vs = "#version 410 core\nvoid main(){ gl_Position = vec4( 0.0 ); }";
		const char* fs = "#version 410 core\nout vec4 c; void main(){ c = vec4( 1.0 ); }";
		if( !hostProgram.Compile( vs, fs ) )
			return false;

		plugin.SetClockForTests( [ this ] { return now; } );
		FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ) };
		return plugin.InitGL( &vp ) == FF_SUCCESS;
	}

	std::vector< std::uint8_t > Bytes( const Picture& p ) const
	{
		std::vector< std::uint8_t > bytes( W * H * 4 );
		for( int i = 0; i < W * H; ++i )
		{
			Rgba c = p.px[ ( H - 1 - i / W ) * W + i % W ];// top-down -> GL bottom-up
			c.r    = std::min( std::max( c.r, 0.0f ), 1.0f );
			c.g    = std::min( std::max( c.g, 0.0f ), 1.0f );
			c.b    = std::min( std::max( c.b, 0.0f ), 1.0f );
			bytes[ i * 4 + 0 ] = std::uint8_t( std::lround( c.r * c.a * 255.0f ) );// premultiplied, like Arena
			bytes[ i * 4 + 1 ] = std::uint8_t( std::lround( c.g * c.a * 255.0f ) );
			bytes[ i * 4 + 2 ] = std::uint8_t( std::lround( c.b * c.a * 255.0f ) );
			bytes[ i * 4 + 3 ] = std::uint8_t( std::lround( c.a * 255.0f ) );
		}
		return bytes;
	}

	void SetHostState()
	{
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glUseProgram( hostProgram.GetGLID() );
		glBindVertexArray( hostVao );
		glBindBuffer( GL_ARRAY_BUFFER, hostBuffer );
		glPixelStorei( GL_PACK_ALIGNMENT, 8 );
		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, hostTex );
		glActiveTexture( GL_TEXTURE1 );
		glEnable( GL_DEPTH_TEST );
		glEnable( GL_BLEND );
		glBlendFunc( GL_SRC_ALPHA, GL_ONE );
		glClearColor( 0.25f, 0.5f, 0.75f, 1.0f );
	}

	bool HostStateKept()
	{
		GLint     fbo = -1, vp[ 4 ] = {}, prog = -1, vao = -1, unit = -1, tex0 = -1, src = -1, dst = -1, eq = -1, buf = -1, pack = -1, align = -1;
		GLfloat   clear[ 4 ] = {};
		glGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
		glGetIntegerv( GL_VIEWPORT, vp );
		glGetIntegerv( GL_CURRENT_PROGRAM, &prog );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &vao );
		glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &buf );
		glGetIntegerv( GL_PIXEL_PACK_BUFFER_BINDING, &pack );
		glGetIntegerv( GL_PACK_ALIGNMENT, &align );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &unit );
		glActiveTexture( GL_TEXTURE0 );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &tex0 );
		glActiveTexture( static_cast< GLenum >( unit ) );
		glGetIntegerv( GL_BLEND_SRC_RGB, &src );
		glGetIntegerv( GL_BLEND_DST_RGB, &dst );
		glGetIntegerv( GL_BLEND_EQUATION_RGB, &eq );
		glGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
		return fbo == static_cast< GLint >( hostFbo ) && vp[ 2 ] == W && vp[ 3 ] == H &&
		       prog == static_cast< GLint >( hostProgram.GetGLID() ) && vao == static_cast< GLint >( hostVao ) &&
		       buf == static_cast< GLint >( hostBuffer ) && pack == 0 && align == 8 &&
		       unit == GL_TEXTURE1 && tex0 == static_cast< GLint >( hostTex ) &&
		       glIsEnabled( GL_DEPTH_TEST ) && glIsEnabled( GL_BLEND ) && src == GL_SRC_ALPHA && dst == GL_ONE && eq == GL_FUNC_ADD &&
		       clear[ 0 ] == 0.25f && clear[ 2 ] == 0.75f;
	}

	// One host frame: advance time, upload, host state, ProcessOpenGL, checks, read back.
	bool Frame( const Picture& p, double dt = 1.0 / 60.0 )
	{
		now += dt;
		++GlSpy().frame;
		uploaded = Bytes( p );
		glBindTexture( GL_TEXTURE_2D, inputTex );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, uploaded.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );

		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glViewport( 0, 0, W, H );
		glDisable( GL_BLEND );
		glClearColor( 1, 0, 1, 1 );// magenta: anything not drawn shows up
		glClear( GL_COLOR_BUFFER_BIT );
		SetHostState();

		FFGLTextureStruct   tex  = { static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ), static_cast< FFUInt32 >( HW ), static_cast< FFUInt32 >( HH ), inputTex };
		FFGLTextureStruct*  list = &tex;
		ProcessOpenGLStruct gl   = { 1, &list, hostFbo };
		const bool          ok   = plugin.ProcessOpenGL( &gl ) == FF_SUCCESS;

		hostStateKept = hostStateKept && HostStateKept();
		glError       = glError || glGetError() != GL_NO_ERROR;

		glUseProgram( 0 );
		glBindVertexArray( 0 );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_BLEND );
		glBindBuffer( GL_PIXEL_PACK_BUFFER, 0 );
		glPixelStorei( GL_PACK_ALIGNMENT, 4 );
		pixels.assign( W * H * 4, 0 );
		glBindFramebuffer( GL_FRAMEBUFFER, hostFbo );
		glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );// the test's own, synchronous
		return ok;
	}

	// Picture coordinates: y = 0 at the TOP.
	float At( int x, int y, int channel ) const
	{
		if( x < 0 || y < 0 || x >= W || y >= H )
			return 0.0f;
		return pixels[ ( ( H - 1 - y ) * W + x ) * 4 + channel ] / 255.0f;
	}
	// GL coordinates: y = 0 at the BOTTOM.
	float AtGL( int x, int y, int channel ) const
	{
		if( x < 0 || y < 0 || x >= W || y >= H )
			return 0.0f;
		return pixels[ ( y * W + x ) * 4 + channel ] / 255.0f;
	}
	float Max( int x, int y ) const
	{
		return std::max( At( x, y, 0 ), std::max( At( x, y, 1 ), At( x, y, 2 ) ) );
	}
	float MaxIn( int x0, int y0, int w, int h ) const
	{
		float m = 0.0f;
		for( int y = y0; y < y0 + h; ++y )
			for( int x = x0; x < x0 + w; ++x )
				m = std::max( m, Max( x, y ) );
		return m;
	}
	void Save( const std::string& name ) const
	{
		WritePng( std::string( TEST_OUT_DIR ) + "/" + name, pixels, W, H );
	}
	void Set( unsigned int index, float value )
	{
		plugin.SetFloatParameter( index, value );
	}
	const std::vector< Track >& Tracks() const
	{
		return plugin.TrackerForTests().Tracks();
	}
	void Release()
	{
		plugin.DeInitGL();
		hostProgram.FreeGLResources();
		glDeleteVertexArrays( 1, &hostVao );
		glDeleteBuffers( 1, &hostBuffer );
	}

	const int                   W, H, HW, HH;
	BlobTrackPlugin             plugin;
	std::vector< std::uint8_t > pixels, uploaded;
	double                      now           = 100.0;
	bool                        hostStateKept = true;
	bool                        glError       = false;
	GLuint                      inputTex = 0, outTex = 0, hostTex = 0, hostFbo = 0, hostVao = 0, hostBuffer = 0;
	ffglex::FFGLShader          hostProgram;
};

// Plain look for numeric checks: box only, no lines, no labels, no smoothing,
// on black, 1 px lines.
void Plain( Harness& h )
{
	h.Set( P_SMOOTHING, 0.0f );
	h.Set( P_LINES, kLinesNone );
	h.Set( P_LABELS, kLabelsNone );
	h.Set( P_STYLE, kStyleBox );
	h.Set( P_FILL, kFillNone );
	h.Set( P_BACKGROUND, 2.0f );// Black
	h.Set( P_LINE_WIDTH, 1.0f );
}

// Empty frames until every lingering track has gone.
void Clear( Harness& h )
{
	Picture none( h.W, h.H );
	for( int i = 0; i < 40 && !h.Tracks().empty(); ++i )
		h.Frame( none );
}

// Expected normalised GL centre of a top-down rectangle.
void Centre( const Harness& h, int x, int y, int w, int hh, float& cx, float& cy )
{
	cx = ( x + 0.5f * w ) / h.W;
	cy = 1.0f - ( y + 0.5f * hh ) / h.H;
}

const Track* NearestTrack( const std::vector< Track >& tracks, float cx, float cy )
{
	const Track* best = nullptr;
	float        bd   = 1e9f;
	for( const Track& t : tracks )
	{
		const float d = std::fabs( t.x - cx ) + std::fabs( t.y - cy );
		if( d < bd )
		{
			bd   = d;
			best = &t;
		}
	}
	return best;
}

// A deliberately non-symmetric scene: a dim gradient, a static grey bar below
// the threshold, a big disc on a Lissajous path, a bar sliding along the
// bottom, a small square bouncing top right, and a fourth shape that appears
// at frame 20 and is gone after frame 45.
Picture MovingScene( int w, int h, int frame )
{
	Picture p( w, h );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float fx = static_cast< float >( x ) / w, fy = static_cast< float >( y ) / h;
			p.px[ y * w + x ] = { 0.05f + 0.12f * fx, 0.06f + 0.05f * fy, 0.14f - 0.08f * fx, 1.0f };
		}
	p.Rect( w / 10, h * 6 / 10, w / 3, h / 30, { 0.35f, 0.35f, 0.38f, 1.0f } );// below threshold: never a blob
	const float t = frame / 60.0f;
	p.Disc( w * ( 0.32f + 0.18f * std::sin( t * 2.1f ) ), h * ( 0.42f + 0.2f * std::sin( t * 3.3f + 0.6f ) ), h * 0.13f, { 1.0f, 0.95f, 0.85f, 1.0f } );
	p.Rect( static_cast< int >( w * ( 0.05f + 0.5f * t ) ), static_cast< int >( h * 0.78f ), w / 7, h / 12, { 0.9f, 0.9f, 1.0f, 1.0f } );
	const float bounce = std::fabs( std::sin( t * 4.0f ) );
	p.Rect( static_cast< int >( w * 0.8f ), static_cast< int >( h * ( 0.08f + 0.25f * bounce ) ), w / 22, w / 22, { 1.0f, 1.0f, 1.0f, 1.0f } );
	if( frame >= 20 && frame <= 45 )
		p.Disc( w * ( 0.7f - 0.004f * ( frame - 20 ) * 10.0f / 6.0f ), h * 0.55f, h * 0.07f, { 0.95f, 1.0f, 0.95f, 1.0f } );
	return p;
}
}// namespace

static void TestPlugin()
{
	Harness h( 640, 360 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not create a GL context / init the plugin\n" );
		++failures;
		return;
	}

	// -- Defaults are what the panel says --
	CHECK( h.plugin.GetFloatParameter( P_SOURCE ) == 0.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_THRESHOLD ), 0.5, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MAX_BLOBS ), 16.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LINGER ), 0.3, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_SMOOTHING ), 0.05, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_LINE_WIDTH ), 2.0, 1e-6 );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_FONT_SIZE ), 2.0, 1e-6 );
	CHECK( h.plugin.GetFloatParameter( P_UNIT ) == 1.0f );
	CHECK( h.plugin.GetFloatParameter( P_LINES ) == 1.0f );
	CHECK( h.plugin.GetFloatParameter( P_LABELS ) == 1.0f );
	CHECK_NEAR( h.plugin.GetFloatParameter( P_MIX ), 100.0, 1e-6 );
	// Out-of-range and unknown values clamp, never fail.
	CHECK( h.plugin.SetFloatParameter( P_STYLE, 99.0f ) == FF_SUCCESS );
	CHECK( h.plugin.GetFloatParameter( P_STYLE ) == 3.0f );
	CHECK( h.plugin.SetFloatParameter( P_THRESHOLD, NAN ) == FF_SUCCESS );
	CHECK( h.plugin.GetFloatParameter( P_THRESHOLD ) == 0.0f );
	CHECK( h.plugin.SetFloatParameter( 77, 1.0f ) == FF_SUCCESS );
	CHECK( h.plugin.SetTextParameter( 3, "x" ) == FF_SUCCESS );
	h.Set( P_STYLE, 0.0f );
	h.Set( P_THRESHOLD, 0.5f );
	Plain( h );

	// -- Two bright squares on black (yellow padding round the picture) --
	Picture two( h.W, h.H );
	two.Rect( 100, 80, 60, 60, kWhite );
	two.Rect( 400, 200, 100, 70, kWhite );
	CHECK( h.Frame( two ) );
	// Frame 1: the readback was only started; nothing is tracked yet.
	CHECK( h.Tracks().empty() );
	CHECK( h.MaxIn( 0, 0, h.W, h.H ) < 0.01f );
	CHECK( h.Frame( two ) );
	CHECK( h.plugin.ReadbackStatsForTests().lastLatency == 1 );
	CHECK( h.Tracks().size() == 2 );// and the padding made no blob of its own
	float cx = 0, cy = 0;
	Centre( h, 100, 80, 60, 60, cx, cy );
	const Track* a = NearestTrack( h.Tracks(), cx, cy );
	CHECK( a != nullptr );
	if( a )
	{
		CHECK_NEAR( a->x * h.W, 130.0, 1.0 );
		CHECK_NEAR( ( 1.0f - a->y ) * h.H, 110.0, 1.0 );
		CHECK_NEAR( a->w * h.W, 60.0, 2.5 );
		CHECK_NEAR( a->h * h.H, 60.0, 2.5 );
	}
	Centre( h, 400, 200, 100, 70, cx, cy );
	const Track* b = NearestTrack( h.Tracks(), cx, cy );
	CHECK( b != nullptr && b != a );
	if( b )
	{
		CHECK_NEAR( b->x * h.W, 450.0, 1.0 );
		CHECK_NEAR( ( 1.0f - b->y ) * h.H, 235.0, 1.0 );
		CHECK_NEAR( b->w * h.W, 100.0, 2.5 );
		CHECK_NEAR( b->h * h.H, 70.0, 2.5 );
	}
	// The box is drawn at the square's edges; inside and far away stay black.
	CHECK( h.MaxIn( 98, 105, 4, 10 ) > 0.6f );  // left edge
	CHECK( h.MaxIn( 158, 105, 4, 10 ) > 0.6f ); // right edge
	CHECK( h.MaxIn( 125, 78, 10, 4 ) > 0.6f );  // top edge
	CHECK( h.MaxIn( 125, 138, 10, 4 ) > 0.6f ); // bottom edge
	CHECK( h.MaxIn( 110, 90, 40, 40 ) < 0.02f );// interior: black background
	CHECK( h.MaxIn( 250, 20, 100, 40 ) < 0.02f );
	CHECK( h.MaxIn( 398, 220, 4, 20 ) > 0.6f );
	h.Save( "t1_two_squares.png" );

	// -- IDs stay put while the squares move 4 px a frame; boxes trail by one frame --
	{
		const int idA = a ? a->id : -1, idB = b ? b->id : -1;
		bool      stable = true, onTime = true;
		for( int f = 1; f <= 40; ++f )
		{
			Picture moving( h.W, h.H );
			moving.Rect( 100 + 4 * f, 80 + 2 * f, 60, 60, kWhite );
			moving.Rect( 400 + 2 * f, 200 + f, 100, 70, kWhite );
			h.Frame( moving );
			Centre( h, 100 + 4 * ( f - 1 ), 80 + 2 * ( f - 1 ), 60, 60, cx, cy );// one frame ago
			const Track* ta = NearestTrack( h.Tracks(), cx, cy );
			stable = stable && h.Tracks().size() == 2 && ta && ta->id == idA;
			const bool here = ta && std::fabs( ta->x * h.W - ( 130 + 4 * ( f - 1 ) ) ) < 1.0f;
			if( !here && onTime )
				std::printf( "  frame %d: track at %.2f, expected %d\n", f, ta ? ta->x * h.W : -1.0f, 130 + 4 * ( f - 1 ) );
			onTime = onTime && here;
			Centre( h, 400 + 2 * ( f - 1 ), 200 + ( f - 1 ), 100, 70, cx, cy );
			const Track* tb = NearestTrack( h.Tracks(), cx, cy );
			stable = stable && tb && tb->id == idB;
		}
		CHECK( stable );
		CHECK( onTime );
	}

	// -- Disappear: lingers 0.3 s, then released; a new square gets the next ID --
	{
		Picture one( h.W, h.H );
		one.Rect( 260, 160, 60, 60, kWhite );// where square A ended
		h.Frame( one );
		h.Frame( one );
		CHECK( h.Tracks().size() == 2 );// B is lingering
		int lingering = 0;
		while( h.Tracks().size() == 2 && lingering < 100 )
		{
			h.Frame( one );
			++lingering;
		}
		CHECK( lingering >= 16 && lingering <= 18 );// 0.3 s at 60 fps, counted from the frame B was seen missing
		CHECK( h.Tracks().size() == 1 );
		const int highest = h.Tracks()[ 0 ].id;
		Picture back = one;
		back.Rect( 500, 40, 40, 40, kWhite );
		h.Frame( back );
		h.Frame( back );
		CHECK( h.Tracks().size() == 2 );
		bool newId = false;
		for( const Track& t : h.Tracks() )
			newId = newId || t.id == 3;
		CHECK( newId && ( highest == 1 || highest == 2 ) );// B was larger, so it may have been ID 1
	}

	// -- Linger in Frames and in Beats --
	{
		Picture one( h.W, h.H ), none( h.W, h.H );
		one.Rect( 200, 100, 50, 50, kWhite );
		h.Set( P_UNIT, 0.0f );
		h.Set( P_LINGER, 4.0f );// frames
		h.Frame( none );
		h.Frame( none );
		for( int i = 0; i < 6; ++i )
			h.Frame( one );
		int frames = 0;
		while( !h.Tracks().empty() && frames < 100 )
		{
			h.Frame( none );
			++frames;
		}
		CHECK( frames == 5 );// 1 frame of readback latency + 4 frames of linger
		h.Set( P_UNIT, 2.0f );
		h.Set( P_LINGER, 1.0f );// one beat
		h.plugin.SetBeatInfo( 120.0f, 0.0f );// = 0.5 s
		for( int i = 0; i < 6; ++i )
			h.Frame( one );
		frames = 0;
		while( !h.Tracks().empty() && frames < 200 )
		{
			h.Frame( none );
			++frames;
		}
		CHECK( frames >= 30 && frames <= 32 );
		h.Set( P_UNIT, 1.0f );
		h.Set( P_LINGER, 0.3f );
	}

	// -- Labels render, pixel for pixel, at Font Size 2 --
	{
		h.Set( P_LABELS, kLabelsId );
		h.Set( P_FONT_SIZE, 2.0f );
		float labelOx = 0, labelOy = 0;
		Picture sq( h.W, h.H );
		sq.Rect( 300, 150, 60, 60, kWhite );
		for( int i = 0; i < 4; ++i )
			h.Frame( sq );
		CHECK( h.Tracks().size() == 1 );
		if( h.Tracks().size() == 1 )
		{
			const Track&  t = h.Tracks()[ 0 ];
			OverlayParams q;
			q.lineWidth = 1.0f;
			q.fontScale = 2;
			q.width     = static_cast< float >( h.W );
			q.height    = static_cast< float >( h.H );
			char text[ kMaxLabelLines ][ kMaxLabelChars ];
			FormatLabel( t, kLabelsId, q.width, q.height, text );
			const int len = static_cast< int >( std::strlen( text[ 0 ] ) );
			float     ox = 0, oy = 0;
			LabelOrigin( t, q, 1, len, 0, ox, oy );
			int lit = 0, wrong = 0;
			for( int k = 0; k < len; ++k )
				for( int row = 0; row < blobfont::kGlyphH; ++row )
					for( int col = 0; col < blobfont::kGlyphW; ++col )
					{
						const bool want = blobfont::Pixel( static_cast< unsigned char >( text[ 0 ][ k ] ), col, row );
						const int  px   = static_cast< int >( ox ) + k * kGlyphAdvance * 2 + col * 2 + 1;
						const int  py   = static_cast< int >( oy ) + ( kGlyphH - 1 - row ) * 2 + 1;
						const float v   = h.AtGL( px, py, 0 );
						lit += want ? 1 : 0;
						wrong += ( want ? v < 0.9f : v > 0.1f ) ? 1 : 0;
					}
			CHECK( lit > 20 );
			CHECK( wrong == 0 );
			labelOx = ox;
			labelOy = oy;
			CHECK( std::string( text[ 0 ] ) == "ID " + std::to_string( t.id ) );
		}
		h.Save( "t2_label.png" );
		// On a grey clip the halo darkens the pixel left of the "I"'s top
		// bar (font column 0, an unlit pixel next to a lit one).
		Picture greySq( h.W, h.H, { 0.4f, 0.4f, 0.4f, 1.0f } );
		greySq.Rect( 300, 150, 60, 60, kWhite );
		h.Set( P_BACKGROUND, 0.0f );
		h.Frame( greySq );
		h.Frame( greySq );
		// The grey edge blurs the box a pixel or two wider: place the label afresh.
		if( !h.Tracks().empty() )
		{
			OverlayParams q;
			q.lineWidth = 1.0f;
			q.fontScale = 2;
			q.width     = static_cast< float >( h.W );
			q.height    = static_cast< float >( h.H );
			char text[ kMaxLabelLines ][ kMaxLabelChars ];
			FormatLabel( h.Tracks()[ 0 ], kLabelsId, q.width, q.height, text );
			LabelOrigin( h.Tracks()[ 0 ], q, 1, static_cast< int >( std::strlen( text[ 0 ] ) ), 0, labelOx, labelOy );
		}
		const int hx = static_cast< int >( labelOx ) + 1, hy = static_cast< int >( labelOy ) + 6 * 2 + 1;
		CHECK( h.AtGL( hx, hy, 0 ) < 0.12f );                                       // the halo
		CHECK( h.AtGL( hx + 2, hy, 0 ) > 0.95f );                                    // the "I" itself
		CHECK_NEAR( h.AtGL( static_cast< int >( labelOx ) - 8, hy, 0 ), 0.4, 0.02 );// the clip beside the label
		h.Set( P_BACKGROUND, 2.0f );
		h.Set( P_LABELS, kLabelsNone );
	}

	// -- Lines connect centres; Circle draws a ring --
	{
		Clear( h );
		Picture pair( h.W, h.H );
		pair.Rect( 100, 100, 40, 40, kWhite );// centre 120,120
		pair.Rect( 400, 220, 40, 40, kWhite );// centre 420,240
		h.Set( P_LINES, kLinesChain );
		for( int i = 0; i < 3; ++i )
			h.Frame( pair );
		CHECK( h.Tracks().size() == 2 );
		CHECK( h.MaxIn( 268, 178, 5, 5 ) > 0.5f );// on the line, half way
		CHECK( h.MaxIn( 268, 120, 5, 5 ) < 0.02f );
		h.Set( P_LINES, kLinesNone );
		h.Set( P_STYLE, kStyleCircle );
		h.Frame( pair );
		CHECK( h.MaxIn( 119, 98, 3, 4 ) > 0.5f );  // top of the ring (r = 20)
		CHECK( h.MaxIn( 101, 101, 3, 3 ) < 0.05f );// the box corner is not drawn
		h.Set( P_STYLE, kStyleBox );
	}

	// -- Fill Invert on the Clip background; Dimmed; Transparent; colour --
	{
		Clear( h );
		Picture grey( h.W, h.H, { 0.3f, 0.3f, 0.3f, 1.0f } );
		grey.Rect( 200, 100, 80, 80, { 0.9f, 0.8f, 0.7f, 1.0f } );
		h.Set( P_BACKGROUND, 0.0f );
		h.Set( P_FILL, kFillInvert );
		for( int i = 0; i < 3; ++i )
			h.Frame( grey );
		CHECK_NEAR( h.At( 240, 140, 0 ), 0.1, 0.02 );// inverted inside the box
		CHECK_NEAR( h.At( 240, 140, 2 ), 0.3, 0.02 );
		CHECK_NEAR( h.At( 50, 300, 0 ), 0.3, 0.02 );// the clip outside it
		h.Set( P_FILL, kFillNone );
		h.Set( P_BACKGROUND, 1.0f );// Dimmed
		h.Frame( grey );
		CHECK_NEAR( h.At( 50, 300, 0 ), 0.09, 0.02 );
		CHECK_NEAR( h.At( 240, 140, 0 ), 0.27, 0.02 );
		h.Set( P_BACKGROUND, 3.0f );// Transparent
		h.Set( P_COLOR_S, 1.0f );    // hue 0, full saturation: red
		h.Frame( grey );
		CHECK( h.At( 50, 300, 3 ) < 0.01f );
		CHECK( h.MaxIn( 198, 130, 4, 20 ) > 0.6f );
		{
			// The brightest pixel of the left edge is red and opaque.
			int bx = 198, by = 140;
			for( int x = 196; x < 204; ++x )
				if( h.At( x, 140, 0 ) > h.At( bx, by, 0 ) )
					bx = x;
			CHECK( h.At( bx, by, 0 ) > 0.6f && h.At( bx, by, 1 ) < 0.05f && h.At( bx, by, 3 ) > 0.6f );
		}
		h.Set( P_COLOR_S, 0.0f );
		h.Set( P_BACKGROUND, 2.0f );
	}

	// -- Sources: Darkness, Color, Motion --
	{
		Clear( h );
		Picture light( h.W, h.H, { 0.9f, 0.9f, 0.9f, 1.0f } );
		light.Rect( 100, 100, 50, 50, { 0.05f, 0.05f, 0.05f, 1.0f } );
		h.Set( P_SOURCE, 3.0f );
		for( int i = 0; i < 3; ++i )
			h.Frame( light );
		CHECK( h.Tracks().size() == 1 );
		if( !h.Tracks().empty() )
			CHECK_NEAR( h.Tracks()[ 0 ].x * h.W, 125.0, 1.0 );

		Picture colours( h.W, h.H, { 0.4f, 0.4f, 0.4f, 1.0f } );
		colours.Rect( 100, 100, 50, 50, { 0.9f, 0.1f, 0.1f, 1.0f } );// red
		colours.Rect( 400, 100, 50, 50, { 0.1f, 0.9f, 0.1f, 1.0f } );// green
		Clear( h );
		h.Set( P_SOURCE, 2.0f );
		h.Set( P_KEY_HUE, 0.0f );
		for( int i = 0; i < 3; ++i )
			h.Frame( colours );
		CHECK( h.Tracks().size() == 1 );
		if( !h.Tracks().empty() )
			CHECK_NEAR( h.Tracks()[ 0 ].x * h.W, 125.0, 1.0 );
		h.Set( P_KEY_HUE, 120.0f );
		for( int i = 0; i < 25; ++i )// the red one lingers out
			h.Frame( colours );
		CHECK( h.Tracks().size() == 1 );
		if( !h.Tracks().empty() )
			CHECK_NEAR( h.Tracks()[ 0 ].x * h.W, 425.0, 1.0 );

		// Motion: a still square is not a blob once the background has
		// absorbed it; moving, it is.
		h.Set( P_SOURCE, 1.0f );
		h.Set( P_ADAPT, 0.2f );
		Picture still( h.W, h.H );
		still.Rect( 300, 150, 50, 50, kWhite );
		for( int i = 0; i < 60; ++i )
			h.Frame( still );
		CHECK( h.Tracks().empty() );
		for( int f = 1; f <= 10; ++f )
		{
			Picture mv( h.W, h.H );
			mv.Rect( 300 + 8 * f, 150, 50, 50, kWhite );
			h.Frame( mv );
		}
		CHECK( !h.Tracks().empty() );
		h.Set( P_SOURCE, 0.0f );
	}

	// -- Size filter and Max Blobs --
	{
		Clear( h );
		Picture three( h.W, h.H );
		three.Rect( 50, 50, 80, 80, kWhite );
		three.Rect( 300, 50, 60, 60, kWhite );
		three.Rect( 500, 50, 40, 40, kWhite );
		three.Rect( 500, 250, 4, 4, kWhite );// 1.1 % of the height: under Min Size 2
		h.Set( P_LINGER, 0.0f );
		for( int i = 0; i < 3; ++i )
			h.Frame( three );
		CHECK( h.Tracks().size() == 3 );
		h.Set( P_MAX_BLOBS, 2.0f );
		h.Frame( three );
		h.Frame( three );
		CHECK( h.Tracks().size() == 2 );
		bool smallestGone = true;
		for( const Track& t : h.Tracks() )
			smallestGone = smallestGone && t.x * h.W < 450.0f;
		CHECK( smallestGone );
		h.Set( P_MAX_BLOBS, 16.0f );
		h.Set( P_LINGER, 0.3f );
	}

	// -- A gap (layer stopped) starts over: IDs from 1 --
	{
		Picture sq( h.W, h.H );
		sq.Rect( 300, 150, 60, 60, kWhite );
		h.Frame( sq, 2.0 );
		CHECK( h.Tracks().empty() );
		h.Frame( sq );
		CHECK( h.Tracks().size() == 1 && h.Tracks()[ 0 ].id == 1 );
	}

	// -- Mix 0: the input, bit-exact, and no analysis at all --
	{
		Picture busy = MovingScene( h.W, h.H, 30 );
		h.Set( P_BACKGROUND, 2.0f );
		h.Frame( busy );
		const int issuedBefore = h.plugin.ReadbackStatsForTests().issued;
		h.Set( P_MIX, 0.0f );
		h.Frame( busy );
		CHECK( h.pixels == h.uploaded );
		CHECK( h.plugin.ReadbackStatsForTests().issued == issuedBefore );
		h.Set( P_MIX, 100.0f );
		h.Frame( busy );
		CHECK( h.Tracks().empty() );// restarted clean
	}

	// -- No stall anywhere in the render path, and the ring was used --
	{
		const GlSpyCounters& s = GlSpy();
		CHECK( s.readPixels > 0 );
		CHECK( s.readPixelsNoPbo == 0 );
		CHECK( s.readPixelsDefaultFb == 0 );
		CHECK( s.clientWaits > 0 );
		CHECK( s.clientWaitsBlocking == 0 );
		CHECK( s.waitSyncs == 0 );
		CHECK( s.finishes == 0 );
		CHECK( s.queryReads == 0 );
		CHECK( s.getTexImages == 0 );
		CHECK( s.maps == h.plugin.ReadbackStatsForTests().consumed + h.plugin.ReadbackStatsForTests().mapFailures );
		CHECK( h.plugin.ReadbackStatsForTests().mapFailures == 0 );
		CHECK( h.plugin.ReadbackStatsForTests().fenceFailures == 0 );
		std::printf( "  readback: %d issued, %d consumed, %d skipped, %d discarded; %d fence polls, all zero-timeout\n",
		             h.plugin.ReadbackStatsForTests().issued, h.plugin.ReadbackStatsForTests().consumed,
		             h.plugin.ReadbackStatsForTests().skipped, h.plugin.ReadbackStatsForTests().discarded, s.clientWaits );
	}

	// -- Napake readbacka so preštete in zapisane, ne tihe --
	{
		const BlobTrackPlugin::ReadbackStats& st = h.plugin.ReadbackStatsForTests();
		h.Frame( two );
		h.Frame( two );
		const int consumedBefore = st.consumed;
		GlSpy().failNextMaps     = 1;
		h.Frame( two );
		CHECK( st.mapFailures == 1 );
		CHECK( st.consumed == consumedBefore );// the failed map was not counted as consumed
		CHECK( Logged( "glMapBufferRange failed" ) );
		h.Frame( two );
		CHECK( st.consumed == consumedBefore + 1 );// and the next one works again

		const int issuedBefore = st.issued;
		GlSpy().failNextFences = 1;
		h.Frame( two );
		CHECK( st.fenceFailures == 1 );
		CHECK( st.issued == issuedBefore );// no fence = not issued (it could never be polled)
		CHECK( Logged( "glFenceSync returned null" ) );
		h.Frame( two );
		CHECK( st.issued == issuedBefore + 1 );

		// The failures changed the problem counters, so the next ~10 s check
		// logs them (as the health line if this instance has not had one yet).
		Logs().clear();
		h.Frame( two, 11.0 );
		CHECK( Logged( "readback (periodic)" ) || Logged( "readback (health)" ) );
		CHECK( GlSpy().failNextMaps == 0 && GlSpy().failNextFences == 0 );
	}

	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	h.Release();
	CHECK( Logged( "readback (DeInitGL)" ) );
}

// Log števcev readbacka: ena zdravstvena vrstica ~10 s po začetku, potem tišina,
// dokler je vse zdravo (issued/consumed rasteta vsako sličico in ne štejeta),
// nova vrstica šele, ko se problematičen števec spremeni; in vrstica ob DeInitGL.
static void TestReadbackLog()
{
	Harness h( 320, 180 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (readback log)\n" );
		++failures;
		return;
	}
	Logs().clear();
	Picture two( h.W, h.H );
	two.Rect( 40, 40, 40, 40, kWhite );
	two.Rect( 200, 90, 50, 40, kWhite );
	const double dt = 0.25;// below the 0.5 s gap: no reset, no discards
	for( int i = 0; i < 38; ++i )// 9.5 s
		h.Frame( two, dt );
	CHECK( !Logged( "BlobTrack: readback (" ) );
	for( int i = 0; i < 4; ++i )// čez 10 s
		h.Frame( two, dt );
	CHECK( Logged( "readback (health)" ) );

	Logs().clear();
	for( int i = 0; i < 88; ++i )// 22 s of healthy frames
		h.Frame( two, dt );
	CHECK( !Logged( "BlobTrack: readback (" ) );

	GlSpy().failNextMaps = 1;
	for( int i = 0; i < 44; ++i )// 11 s: the failure shows up in the next line
		h.Frame( two, dt );
	CHECK( Logged( "readback (periodic)" ) );
	CHECK( h.plugin.ReadbackStatsForTests().mapFailures == 1 );

	// DeInitGL + InitGL na isti instanci: stanje loga se ponastavi, zato pride
	// spet zdravstvena vrstica. Čakajoči readback, ki ga DeInitGL zavrže, je
	// reset (resetDiscards), ne prehiten, in ne sproži vrstice "periodic".
	const int discardedBefore = h.plugin.ReadbackStatsForTests().discarded;
	const int resetBefore     = h.plugin.ReadbackStatsForTests().resetDiscards;
	h.plugin.DeInitGL();
	CHECK( Logged( "readback (DeInitGL)" ) );
	CHECK( h.plugin.ReadbackStatsForTests().resetDiscards == resetBefore + 1 );
	CHECK( h.plugin.ReadbackStatsForTests().discarded == discardedBefore );
	Logs().clear();
	FFGLViewportStruct vp = { 0, 0, static_cast< FFUInt32 >( h.W ), static_cast< FFUInt32 >( h.H ) };
	CHECK( h.plugin.InitGL( &vp ) == FF_SUCCESS );
	for( int i = 0; i < 38; ++i )// 9.5 s
		h.Frame( two, dt );
	CHECK( !Logged( "BlobTrack: readback (" ) );
	for( int i = 0; i < 4; ++i )// čez 10 s
		h.Frame( two, dt );
	CHECK( Logged( "readback (health)" ) );
	for( int i = 0; i < 88; ++i )// 22 s
		h.Frame( two, dt );
	CHECK( !Logged( "readback (periodic)" ) );

	Logs().clear();
	h.Release();
	CHECK( Logged( "readback (DeInitGL)" ) );
}

static int LoggedCount( const char* text )
{
	int n = 0;
	for( const std::string& line : Logs() )
		if( line.find( text ) != std::string::npos )
			++n;
	return n;
}

// GPU, ki je občasno sličico zadaj, je normalen (not-ready / discarded) in ne
// sme pisati v log; GPU, ki stalno zaostaja, se zapiše enkrat in potem redčeno
// (10 s, 60 s, 10 min); po dolgem miru prava napaka spet pride takoj.
static void TestReadbackLogBackoff()
{
	Harness h( 320, 180 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (readback log backoff)\n" );
		++failures;
		return;
	}
	Logs().clear();
	Picture two( h.W, h.H );
	two.Rect( 40, 40, 40, 40, kWhite );
	two.Rect( 200, 90, 50, 40, kWhite );
	const BlobTrackPlugin::ReadbackStats& st = h.plugin.ReadbackStatsForTests();
	for( int i = 0; i < 42; ++i )// 10.5 s
		h.Frame( two, 0.25 );
	CHECK( Logged( "readback (health)" ) );

	// Mix utripa (4 sličice 100 %, 4 sličice 0 %, 40 s pri 60 fps) na zdravem
	// GPU: vsak povratek iz Mix 0 zavrže čakajoči readback (reset), kar ni
	// zaostajanje. Tiho.
	Logs().clear();
	{
		const int resetBefore = st.resetDiscards, discardedBefore = st.discarded, notReadyStart = st.notReady;
		for( int i = 0; i < 2400; ++i )
		{
			h.Set( P_MIX, ( i / 4 ) % 2 == 0 ? 100.0f : 0.0f );
			h.Frame( two, 1.0 / 60.0 );
		}
		h.Set( P_MIX, 100.0f );
		CHECK( st.resetDiscards - resetBefore >= 250 );// približno en na utrip
		CHECK( st.discarded == discardedBefore && st.notReady == notReadyStart );
		CHECK( !Logged( "BlobTrack: readback (" ) );
	}

	// Isto na GPU, ki je stalno 2 sličici zadaj (kot GPU-bound Arena): po
	// vsakem resetu je v prvi sličici le en čakajoči readback, star 1 sličico,
	// in še ni gotov. To je polnjenje obroča (notReadyAfterReset), ne
	// zaostajanje. Tiho. Brez resetov ta GPU ne da nobenega not-ready.
	{
		GlSpy().fenceLatencyFrames = 2;
		const int notReadyStart = st.notReady, afterResetStart = st.notReadyAfterReset, consumedStart = st.consumed;
		for( int i = 0; i < 2400; ++i )
		{
			h.Set( P_MIX, ( i / 4 ) % 2 == 0 ? 100.0f : 0.0f );
			h.Frame( two, 1.0 / 60.0 );
		}
		h.Set( P_MIX, 100.0f );
		CHECK( st.notReadyAfterReset - afterResetStart >= 250 );// en na utrip
		CHECK( st.notReady == notReadyStart );
		CHECK( st.consumed - consumedStart >= 500 );// dva na utrip: readbacki še prihajajo, 2 sličici pozno
		CHECK( st.lastLatency == 2 );
		CHECK( !Logged( "BlobTrack: readback (" ) );
		for( int i = 0; i < 4; ++i )// utripanje se je končalo pri Mix 0: ta povratek je še en reset
			h.Frame( two, 1.0 / 60.0 );
		const int steadyStart = st.notReady + st.notReadyAfterReset;
		for( int i = 0; i < 120; ++i )// 2 s, Mix ostane gor: noben not-ready
			h.Frame( two, 1.0 / 60.0 );
		CHECK( st.notReady + st.notReadyAfterReset == steadyStart );
		CHECK( st.lastLatency == 2 );
		GlSpy().fenceLatencyFrames = 0;
	}

	// Občasno: vsaka 20. sličica ni gotova (5 %, 5 na 10-s okno, več kot
	// kRingSize, a pod 10 %). Tiho.
	Logs().clear();
	const int notReadyBefore = st.notReady, skippedBefore = st.skipped, mapBefore = st.mapFailures;
	GlSpy().notReadyEveryN = 20;
	for( int i = 0; i < 300; ++i )// 30 s pri 10 fps
		h.Frame( two, 0.1 );
	CHECK( st.notReady - notReadyBefore >= 14 );// kavelj je res zakasnil sličice
	CHECK( st.skipped == skippedBefore && st.mapFailures == mapBefore );
	CHECK( !Logged( "BlobTrack: readback (" ) );

	// Stalno: vsaka druga sličica (50 %). Ena vrstica, potem 60 s nič, potem
	// druga, potem 10 min nič. Prvo okno je lahko mešano (del še občasen), zato
	// je prva vrstica v 20 s, druga 60 s za njo, tretja 600 s za drugo.
	GlSpy().notReadyEveryN = 2;
	const int discardedSustained = st.discarded, resetSustained = st.resetDiscards;
	double t = 0.0;
	auto   run = [ & ]( double until ) {
		for( ; t < until; t += 0.25 )
			h.Frame( two, 0.25 );
	};
	run( 50.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 1 );
	run( 85.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 2 );
	run( 655.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 2 );
	run( 685.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 3 );
	CHECK( st.skipped == skippedBefore && st.mapFailures == mapBefore );// zamuda, ne napaka
	// Prehiteni readbacki (pravo zaostajanje) so v discarded, ne v resetDiscards:
	// vsaka druga sličica ima dva čakajoča in starejšega prehiti novejši.
	CHECK( st.discarded - discardedSustained >= 1000 );
	CHECK( st.resetDiscards == resetSustained );
	CHECK( !Logged( "readback (health)" ) );

	// Spet zdravo: 10 min miru vrne razmik na 10 s, zato prava napaka (map)
	// pride v naslednjem oknu. Zadnje okno s težavo se konča najkasneje pri
	// 695 s (mešano okno), 600 s miru za njim je torej najkasneje 1295 s.
	GlSpy().notReadyEveryN    = 0;
	GlSpy().pollFrameNotReady = false;
	run( 1315.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 3 );
	GlSpy().failNextMaps = 1;
	run( 1326.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 4 );
	CHECK( st.mapFailures == mapBefore + 1 );
	// Ponastavitev je res bila: druga napaka 60 s za to vrstico pride (razmik
	// je spet 60 s); brez ponastavitve bi bil razmik še 600 s in bi bila tiha.
	run( 1386.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 4 );
	GlSpy().failNextMaps = 1;
	run( 1397.0 );
	CHECK( LoggedCount( "readback (periodic)" ) == 5 );
	CHECK( st.mapFailures == mapBefore + 2 );
	CHECK( GlSpy().failNextMaps == 0 );
	CHECK( h.hostStateKept );
	CHECK( !h.glError );
	h.Release();
}

// BPM ne sme tiho ostati na privzetih 120: plugin enkrat zapiše, če Beats teče
// brez SetBeatInfo, in enkrat, ko prava vrednost pride.
static void TestBpmLog()
{
	Harness h( 320, 180 );
	if( !h.Init() )
	{
		std::printf( "FAIL could not init the plugin (BPM log)\n" );
		++failures;
		return;
	}
	Logs().clear();// earlier instances logged their own BPM lines
	Picture none( h.W, h.H );
	h.Frame( none );
	CHECK( !Logged( "has sent no BPM" ) );// Seconds: no reason to complain
	h.Set( P_UNIT, 2.0f );
	for( int i = 0; i < 130; ++i )
		h.Frame( none );
	CHECK( Logged( "Unit is Beats but the host has sent no BPM" ) );
	CHECK( !Logged( "from the host (used as" ) );
	h.plugin.SetBeatInfo( 128.0f, 0.0f );
	h.Frame( none );
	CHECK( Logged( "bpm 128.00 from the host (used as 128.0)" ) );
	h.Release();
}

// The look, by eye: the moving scene through the default settings and three
// other looks. Frame numbers chosen to catch the fourth shape before it
// appears, while it is there, and lingering after it left.
static void Snapshots()
{
	struct Look
	{
		const char* name;
		float       style, fill, lines, labels, background, lineWidth, fontSize;
	};
	const Look looks[] = {
		{ "defaults", 0, 0, 1, 1, 0, 1.5f, 2 },
		{ "corners_all_coords_dimmed", 1, 0, 2, 2, 1, 1.5f, 2 },
		{ "circle_chain_size_black", 2, 0, 3, 3, 2, 2.0f, 2 },
		{ "crosshair_invert_all_labels", 3, 2, 1, 4, 0, 1.0f, 1 },
	};
	for( const Look& look : looks )
	{
		Harness h( 960, 540 );
		if( !h.Init() )
		{
			++failures;
			return;
		}
		if( look.style != 0 || std::string( look.name ) != "defaults" )
		{
			h.Set( P_STYLE, look.style );
			h.Set( P_FILL, look.fill );
			h.Set( P_LINES, look.lines );
			h.Set( P_LABELS, look.labels );
			h.Set( P_BACKGROUND, look.background );
			h.Set( P_LINE_WIDTH, look.lineWidth );
			h.Set( P_FONT_SIZE, look.fontSize );
		}
		for( int f = 0; f <= 56; ++f )
		{
			h.Frame( MovingScene( h.W, h.H, f ) );
			if( f == 12 || f == 32 || f == 50 )
				h.Save( std::string( "s_" ) + look.name + "_f" + std::to_string( f ) + ".png" );
		}
		CHECK( h.hostStateKept );
		CHECK( !h.glError );
		h.Release();
	}
	// The input itself, for comparison.
	{
		Harness h( 960, 540 );
		if( h.Init() )
		{
			h.Set( P_MIX, 0.0f );
			h.Frame( MovingScene( h.W, h.H, 32 ) );
			h.Save( "s_input_f32.png" );
			h.Release();
		}
	}
}

int main()
{
	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
		kCGLPFAAccelerated,
		kCGLPFAColorSize, (CGLPixelFormatAttribute)24,
		kCGLPFAAlphaSize, (CGLPixelFormatAttribute)8,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj pix;
	GLint             npix = 0;
	CGLContextObj     ctx  = nullptr;
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
	{
		std::printf( "FAIL no GL context\n" );
		return 1;
	}
	CGLDestroyPixelFormat( pix );
	CGLSetCurrentContext( ctx );
	FFGLLog::SetLogCallback( CaptureLog );

	TestTime();
	TestLabeling();
	TestFilter();
	TestTracker();
	TestOverlay();
	TestPlugin();
	TestReadbackLog();
	TestReadbackLogBackoff();
	TestBpmLog();
	Snapshots();
	std::printf( "BlobTrack tests: %d checks, %d failure(s)\n", checks, failures );
	return failures == 0 ? 0 : 1;
}
