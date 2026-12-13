#include "BlobMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace blobmath
{
// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
Unit UnitFromIndex( int index )
{
	switch( index )
	{
	case 0:
		return Unit::Frames;
	case 2:
		return Unit::Beats;
	default:
		return Unit::Seconds;
	}
}

const char* UnitLabel( Unit unit )
{
	switch( unit )
	{
	case Unit::Frames:
		return "frames";
	case Unit::Beats:
		return "beats";
	case Unit::Seconds:
		break;
	}
	return "seconds";
}

float SanitizeBpm( float bpm )
{
	if( !std::isfinite( bpm ) || bpm <= 0.0f )
		return kDefaultBpm;
	return std::min( std::max( bpm, kMinBpm ), kMaxBpm );
}

double ClampFrameSeconds( double lastSeconds, double nowSeconds )
{
	if( lastSeconds < 0.0 )
		return 0.0;
	return std::min( std::max( nowSeconds - lastSeconds, 0.0 ), kMaxFrameSeconds );
}

bool ShouldReset( double lastSeconds, double nowSeconds )
{
	return lastSeconds < 0.0 || nowSeconds < lastSeconds || nowSeconds - lastSeconds > kResetGapSeconds;
}

double ElapsedUnits( Unit unit, double frameSeconds, float bpm )
{
	if( !std::isfinite( frameSeconds ) || frameSeconds < 0.0 )
		frameSeconds = 0.0;
	switch( unit )
	{
	case Unit::Frames:
		return 1.0;
	case Unit::Beats:
		return frameSeconds * static_cast< double >( SanitizeBpm( bpm ) ) / 60.0;
	case Unit::Seconds:
		break;
	}
	return frameSeconds;
}

double SmoothingStep( double elapsed, double tau )
{
	if( !std::isfinite( tau ) || tau <= 0.0 )
		return 1.0;
	if( !std::isfinite( elapsed ) || elapsed <= 0.0 )
		return 0.0;
	return 1.0 - std::exp( -elapsed / tau );
}

double KeepFactor( double elapsed, double fadeTime )
{
	if( !std::isfinite( fadeTime ) || fadeTime <= 0.0 )
		return 0.0;
	if( !std::isfinite( elapsed ) || elapsed <= 0.0 )
		return 1.0;
	// 0.01 ^ ( elapsed / fadeTime ): the product over any split of fadeTime
	// is exactly 0.01, whatever the frame rate was on the way.
	return std::pow( 0.01, elapsed / fadeTime );
}

// ---------------------------------------------------------------------------
// Connected components
// ---------------------------------------------------------------------------
int Labeler::Find( int a )
{
	// Path halving: every other node on the way up points at its grandparent,
	// which keeps the trees flat without a second pass or recursion.
	while( parent[ a ] != a )
	{
		parent[ a ] = parent[ parent[ a ] ];
		a           = parent[ a ];
	}
	return a;
}

int Labeler::Union( int a, int b )
{
	const int ra = Find( a ), rb = Find( b );
	if( ra == rb )
		return ra;
	// The smaller label stays the root, so the final numbering follows the
	// scan order (bottom-left first) and is deterministic.
	if( ra < rb )
	{
		parent[ rb ] = ra;
		return ra;
	}
	parent[ ra ] = rb;
	return rb;
}

// The classic two-pass algorithm (Rosenfeld & Pfaltz 1966, with a union-find
// equivalence table): pass 1 gives every "on" cell the label of an already
// visited neighbour (W, SW, S, SE in GL rows -- the row below is the one
// scanned before) and records when two different labels touch; pass 2
// replaces each label by its set's root and accumulates the blob statistics.
void Labeler::Label( const std::uint8_t* mask, int width, int height, std::uint8_t onLevel, std::vector< Blob >& out )
{
	out.clear();
	if( mask == nullptr || width <= 0 || height <= 0 )
		return;
	const int cells = width * height;
	// Worst cases, reserved once per mask size so a busier frame never
	// allocates: every cell its own provisional label, and one blob per
	// 2 x 2 block (8-connected blobs need a gap between them).
	const size_t maxLabels = static_cast< size_t >( cells ) + 1;
	const size_t maxBlobs  = static_cast< size_t >( ( width + 1 ) / 2 ) * static_cast< size_t >( ( height + 1 ) / 2 );
	if( parent.capacity() < maxLabels )
	{
		parent.reserve( maxLabels );
		remap.reserve( maxLabels );
	}
	if( acc.capacity() < maxBlobs )
	{
		acc.reserve( maxBlobs );
		peakScratch.reserve( maxBlobs );
	}
	if( out.capacity() < maxBlobs )
		out.reserve( maxBlobs );
	labels.assign( static_cast< size_t >( cells ), 0 );
	parent.clear();
	parent.push_back( 0 );// label 0 = background

	for( int y = 0; y < height; ++y )
		for( int x = 0; x < width; ++x )
		{
			const int i = y * width + x;
			if( mask[ i ] < onLevel )
				continue;
			int best = 0;
			auto touch = [ & ]( int nx, int ny ) {
				if( nx < 0 || nx >= width || ny < 0 )
					return;
				const int l = labels[ ny * width + nx ];
				if( l == 0 )
					return;
				best = best == 0 ? Find( l ) : Union( best, l );
			};
			touch( x - 1, y );
			touch( x - 1, y - 1 );
			touch( x, y - 1 );
			touch( x + 1, y - 1 );
			if( best == 0 )
			{
				best = static_cast< int >( parent.size() );
				parent.push_back( best );
			}
			labels[ i ] = best;
		}

	remap.assign( parent.size(), 0 );
	acc.clear();
	std::vector< float >& peak = peakScratch;
	peak.clear();
	for( int y = 0; y < height; ++y )
		for( int x = 0; x < width; ++x )
		{
			const int i = y * width + x;
			if( labels[ i ] == 0 )
				continue;
			const int root = Find( labels[ i ] );
			if( remap[ root ] == 0 )
			{
				acc.push_back( { 0.0, 0.0, 0.0, 1e9f, 1e9f, -1e9f, -1e9f } );
				peak.push_back( 0.0f );
				remap[ root ] = static_cast< int >( acc.size() );
			}
			const int    k   = remap[ root ];
			Accumulator& a   = acc[ k - 1 ];
			const float  cov = static_cast< float >( mask[ i ] ) / 255.0f;
			labels[ i ]      = k;
			a.sumW += cov;
			a.sumX += cov * ( x + 0.5 );
			a.sumY += cov * ( y + 0.5 );
			// Sub-cell edges: a cell on the blob's edge that is only partly
			// covered is covered from the blob's side, so its outer edge sits
			// `cov` into the cell. Interior cells are full and never win.
			a.x0               = std::min( a.x0, x + 1.0f - cov );
			a.x1               = std::max( a.x1, x + cov );
			a.y0               = std::min( a.y0, y + 1.0f - cov );
			a.y1               = std::max( a.y1, y + cov );
			peak[ k - 1 ]      = std::max( peak[ k - 1 ], cov );
		}

	const float invW = 1.0f / static_cast< float >( width ), invH = 1.0f / static_cast< float >( height );
	for( size_t k = 0; k < acc.size(); ++k )
	{
		Accumulator& a = acc[ k ];
		if( a.sumW <= 0.0 )
			continue;
		// A blob one partial cell wide has no side "toward the blob": the
		// rule above crosses its own edges. Centre it with the peak width.
		if( a.x1 < a.x0 )
		{
			const float m = 0.5f * ( a.x0 + a.x1 );
			a.x0          = m - 0.5f * peak[ k ];
			a.x1          = m + 0.5f * peak[ k ];
		}
		if( a.y1 < a.y0 )
		{
			const float m = 0.5f * ( a.y0 + a.y1 );
			a.y0          = m - 0.5f * peak[ k ];
			a.y1          = m + 0.5f * peak[ k ];
		}
		Blob b;
		b.cx   = static_cast< float >( a.sumX / a.sumW ) * invW;
		b.cy   = static_cast< float >( a.sumY / a.sumW ) * invH;
		b.x0   = a.x0 * invW;
		b.x1   = a.x1 * invW;
		b.y0   = a.y0 * invH;
		b.y1   = a.y1 * invH;
		b.area = static_cast< float >( a.sumW ) / static_cast< float >( cells );
		out.push_back( b );
	}
}

float BlobSizePercent( const Blob& blob, float aspect )
{
	return 100.0f * std::sqrt( std::max( blob.area, 0.0f ) * std::max( aspect, 1e-3f ) );
}

void FilterBlobs( std::vector< Blob >& blobs, float minSize, float maxSize, int maxCount, float aspect )
{
	blobs.erase( std::remove_if( blobs.begin(), blobs.end(),
	                             [ & ]( const Blob& b ) {
		                             const float s = BlobSizePercent( b, aspect );
		                             return s < minSize || s > maxSize;
	                             } ),
	             blobs.end() );
	// Largest first; ties by position so the order never depends on the sort.
	std::sort( blobs.begin(), blobs.end(), []( const Blob& a, const Blob& b ) {
		if( a.area != b.area )
			return a.area > b.area;
		if( a.cy != b.cy )
			return a.cy < b.cy;
		return a.cx < b.cx;
	} );
	if( static_cast< int >( blobs.size() ) > std::max( maxCount, 0 ) )
		blobs.resize( static_cast< size_t >( std::max( maxCount, 0 ) ) );
}

// ---------------------------------------------------------------------------
// Tracking
// ---------------------------------------------------------------------------
Tracker::Tracker()
{
	// Grown once here, so Update never allocates on the render thread.
	tracks.reserve( kMaxTracks );
	pairs.reserve( static_cast< size_t >( kMaxTracks ) * 64 );
	trackUsed.reserve( kMaxTracks );
	blobUsed.reserve( 256 );
}

void Tracker::Reset()
{
	tracks.clear();
	nextId = 1;
}

void Tracker::Update( const std::vector< Blob >& blobs, float maxMove, float aspect )
{
	// Greedy over globally sorted distances, not the Hungarian algorithm: with
	// a distance gate and blobs that move a fraction of their own size per
	// frame the two agree, greedy is O(n^2 log n) with no matrix, and when they
	// disagree (two blobs crossing) neither knows which one is which anyway.
	pairs.clear();
	for( int t = 0; t < static_cast< int >( tracks.size() ); ++t )
		for( int b = 0; b < static_cast< int >( blobs.size() ); ++b )
		{
			const float dx = ( tracks[ t ].tx - blobs[ b ].cx ) * aspect;
			const float dy = tracks[ t ].ty - blobs[ b ].cy;
			const float d  = std::sqrt( dx * dx + dy * dy );
			if( d <= maxMove )
				pairs.push_back( { d, t, b } );
		}
	std::sort( pairs.begin(), pairs.end(), []( const Pair& a, const Pair& b ) {
		if( a.d != b.d )
			return a.d < b.d;
		if( a.track != b.track )
			return a.track < b.track;
		return a.blob < b.blob;
	} );

	trackUsed.assign( tracks.size(), 0 );
	blobUsed.assign( blobs.size(), 0 );
	for( const Pair& p : pairs )
	{
		if( trackUsed[ p.track ] || blobUsed[ p.blob ] )
			continue;
		trackUsed[ p.track ] = 1;
		blobUsed[ p.blob ]   = 1;
		Track&      t        = tracks[ p.track ];
		const Blob& b        = blobs[ p.blob ];
		t.tx                 = b.cx;
		t.ty                 = b.cy;
		t.tw                 = b.x1 - b.x0;
		t.th                 = b.y1 - b.y0;
		t.missing            = false;
		t.lost               = 0.0;
	}
	for( size_t t = 0; t < trackUsed.size(); ++t )
		if( !trackUsed[ t ] && !tracks[ t ].missing )
		{
			tracks[ t ].missing = true;
			tracks[ t ].lost    = 0.0;
		}
	// New blobs, largest first (FilterBlobs sorted them), while there is room.
	for( size_t b = 0; b < blobs.size(); ++b )
	{
		if( blobUsed[ b ] || static_cast< int >( tracks.size() ) >= kMaxTracks )
			continue;
		Track t;
		t.id = nextId;
		nextId = nextId >= kMaxId ? 1 : nextId + 1;
		t.tx = t.x = blobs[ b ].cx;
		t.ty = t.y = blobs[ b ].cy;
		t.tw = t.w = blobs[ b ].x1 - blobs[ b ].x0;
		t.th = t.h = blobs[ b ].y1 - blobs[ b ].y0;
		tracks.push_back( t );
	}
}

double AdaptiveRemaining( double distance, double elapsed, double smoothing )
{
	if( !std::isfinite( smoothing ) || smoothing <= 0.0 )
		return 0.0;
	if( !std::isfinite( elapsed ) || elapsed <= 0.0 )
		return 1.0;
	const double decay = std::exp( -elapsed / smoothing );
	if( !std::isfinite( distance ) || distance <= 1e-12 )
		return decay;// the limit for a vanishing lag: plain exponential
	const double u0 = distance / kCatchUpDistance;
	const double r  = u0 / ( 1.0 + u0 ) * decay;
	const double u1 = r / ( 1.0 - r );
	return u1 / u0;
}

void Tracker::Advance( double elapsed, double smoothing, double linger, float aspect )
{
	for( Track& t : tracks )
	{
		// Position and size adapt separately: a blob that grows in place
		// should not make its centre twitch, nor a moving one its size.
		// x - target is shrunk by the factor along a straight line, which is
		// exactly what the 2D version of the equation does.
		const double dx    = ( t.tx - t.x ) * aspect, dy = t.ty - t.y;
		const float  kPos  = static_cast< float >( AdaptiveRemaining( std::sqrt( dx * dx + dy * dy ), elapsed, smoothing ) );
		const double ds    = std::max( std::fabs( ( t.tw - t.w ) * aspect ), std::fabs( t.th - t.h ) );
		const float  kSize = static_cast< float >( AdaptiveRemaining( ds, elapsed, smoothing ) );
		t.x                = t.tx - ( t.tx - t.x ) * kPos;
		t.y                = t.ty - ( t.ty - t.y ) * kPos;
		t.w                = t.tw - ( t.tw - t.w ) * kSize;
		t.h                = t.th - ( t.th - t.h ) * kSize;
		if( t.missing )
			t.lost += std::max( elapsed, 0.0 );
	}
	// Order-preserving removal, so IDs stay ascending (Chain follows it).
	tracks.erase( std::remove_if( tracks.begin(), tracks.end(),
	                              [ & ]( const Track& t ) { return t.missing && t.lost >= linger; } ),
	              tracks.end() );
}

float TrackFade( const Track& track, double linger )
{
	if( !track.missing )
		return 1.0f;
	if( linger <= 0.0 )
		return 0.0f;
	return static_cast< float >( std::min( std::max( 1.0 - track.lost / linger, 0.0 ), 1.0 ) );
}

// ---------------------------------------------------------------------------
// Overlay
// ---------------------------------------------------------------------------
int FormatLabel( const Track& track, int labels, float width, float height, char ( &lines )[ kMaxLabelLines ][ kMaxLabelChars ] )
{
	const int id = track.id;
	const long cx = std::lround( track.x * width );
	const long cy = std::lround( ( 1.0f - track.y ) * height );// top-left origin, the way a picture is read
	const long sw = std::lround( track.w * width );
	const long sh = std::lround( track.h * height );
	switch( labels )
	{
	case kLabelsId:
		std::snprintf( lines[ 0 ], kMaxLabelChars, "ID %d", id );
		return 1;
	case kLabelsCoordinates:
		std::snprintf( lines[ 0 ], kMaxLabelChars, "%ld,%ld", cx, cy );
		return 1;
	case kLabelsSize:
		std::snprintf( lines[ 0 ], kMaxLabelChars, "%ldx%ld", sw, sh );
		return 1;
	case kLabelsAll:
		std::snprintf( lines[ 0 ], kMaxLabelChars, "ID %d", id );
		std::snprintf( lines[ 1 ], kMaxLabelChars, "%ld,%ld", cx, cy );
		std::snprintf( lines[ 2 ], kMaxLabelChars, "%ldx%ld", sw, sh );
		return 3;
	default:
		return 0;
	}
}

namespace
{
struct BoxPx
{
	float l, b, r, t, cx, cy;
};

// Puts a horizontal or vertical line's centre where a line of this width
// covers whole pixels: on a pixel centre for an odd width, on a pixel edge for
// an even one. A 1 px line centred on a pixel edge is two grey pixels instead
// of one white one -- the crisp hairline look is the point of the style.
float Snap( float v, float lineWidth )
{
	const int px = std::max( static_cast< int >( std::lround( lineWidth ) ), 1 );
	return ( px & 1 ) ? std::floor( v ) + 0.5f : std::round( v );
}

BoxPx BoxOf( const Track& track, const OverlayParams& p )
{
	// At least 2 px either way, so a tiny blob still draws as a box.
	const float w = std::max( track.w * p.width, 2.0f ), h = std::max( track.h * p.height, 2.0f );
	const float cx = track.x * p.width, cy = track.y * p.height;
	return { Snap( cx - 0.5f * w, p.lineWidth ), Snap( cy - 0.5f * h, p.lineWidth ), Snap( cx + 0.5f * w, p.lineWidth ),
		     Snap( cy + 0.5f * h, p.lineWidth ), Snap( cx, p.lineWidth ), Snap( cy, p.lineWidth ) };
}

void Push( std::vector< Instance >& out, size_t maxInstances, const Instance& instance )
{
	if( out.size() < maxInstances )
		out.push_back( instance );
}

void Segment( std::vector< Instance >& out, size_t maxInstances, float x0, float y0, float x1, float y1, float halfWidth, float strength )
{
	Push( out, maxInstances, { { x0, y0, x1, y1 }, { halfWidth, strength, static_cast< float >( kKindSegment ), 0.0f } } );
}
}// namespace

void LabelOrigin( const Track& track, const OverlayParams& params, int lineCount, int longestLine, int line, float& x, float& y )
{
	const float s      = static_cast< float >( std::max( params.fontScale, 1 ) );
	const BoxPx box    = BoxOf( track, params );
	const float textW  = static_cast< float >( longestLine * kGlyphAdvance - 1 ) * s;
	const float blockH = static_cast< float >( lineCount * kLinePitch - ( kLinePitch - kGlyphH ) ) * s;
	const float gap    = std::max( params.lineWidth * 0.5f, 0.5f ) + 3.0f;

	float bottom = box.t + gap;// above the box, the usual place
	if( bottom + blockH > params.height )
		bottom = box.b - gap - blockH;// no room: below it
	bottom = std::min( std::max( bottom, 0.0f ), std::max( params.height - blockH, 0.0f ) );
	float left = std::min( std::max( box.l, 0.0f ), std::max( params.width - textW, 0.0f ) );

	x = std::floor( left );
	y = std::floor( bottom + static_cast< float >( ( lineCount - 1 - line ) * kLinePitch ) * s );
}

void BuildOverlay( const std::vector< Track >& tracks, const OverlayParams& params, std::vector< Instance >& out, size_t maxInstances )
{
	out.clear();
	const float hw = params.lineWidth * 0.5f;
	const int   n  = std::min( static_cast< int >( tracks.size() ), kMaxTracks );

	float fade[ kMaxTracks ];
	for( int i = 0; i < n; ++i )
		fade[ i ] = TrackFade( tracks[ i ], params.linger );

	// ---- Fills under everything (their own channel, so order is moot) ----
	if( params.fill != kFillNone )
		for( int i = 0; i < n; ++i )
			if( fade[ i ] > 0.0f )
			{
				const BoxPx b = BoxOf( tracks[ i ], params );
				Push( out, maxInstances, { { b.l, b.b, b.r, b.t }, { 0.0f, fade[ i ], static_cast< float >( kKindFill ), 0.0f } } );
			}

	// ---- Connections, centre to centre ----
	auto connect = [ & ]( int i, int j ) {
		const float s = std::min( fade[ i ], fade[ j ] );
		if( s <= 0.0f )
			return;
		Segment( out, maxInstances, tracks[ i ].x * params.width, tracks[ i ].y * params.height,
		         tracks[ j ].x * params.width, tracks[ j ].y * params.height, hw, s );
	};
	if( params.lines == kLinesNearest )
	{
		int nearest[ kMaxTracks ];
		for( int i = 0; i < n; ++i )
		{
			nearest[ i ] = -1;
			float best   = 1e30f;
			if( fade[ i ] <= 0.0f )
				continue;
			for( int j = 0; j < n; ++j )
			{
				if( j == i || fade[ j ] <= 0.0f )
					continue;
				const float dx = ( tracks[ i ].x - tracks[ j ].x ) * params.width;
				const float dy = ( tracks[ i ].y - tracks[ j ].y ) * params.height;
				const float d  = dx * dx + dy * dy;
				if( d < best )
				{
					best         = d;
					nearest[ i ] = j;
				}
			}
		}
		// Mutual nearest pairs once, not twice.
		for( int i = 0; i < n; ++i )
		{
			const int j = nearest[ i ];
			if( j < 0 || ( nearest[ j ] == i && j < i ) )
				continue;
			connect( i, j );
		}
	}
	else if( params.lines == kLinesAll )
	{
		for( int i = 0; i < n; ++i )
			for( int j = i + 1; j < n; ++j )
				connect( i, j );
	}
	else if( params.lines == kLinesChain )
	{
		// Tracks are kept in creation order, so this walks the IDs upward and
		// the chain does not reshuffle while the blobs move.
		int previous = -1;
		for( int i = 0; i < n; ++i )
		{
			if( fade[ i ] <= 0.0f )
				continue;
			if( previous >= 0 )
				connect( previous, i );
			previous = i;
		}
	}

	// ---- The marker around each blob ----
	for( int i = 0; i < n; ++i )
	{
		const float f = fade[ i ];
		if( f <= 0.0f )
			continue;
		const BoxPx b = BoxOf( tracks[ i ], params );
		switch( params.style )
		{
		case kStyleCorners:
		{
			// A quarter of the shorter side, never less than 3 px.
			const float len = std::max( 0.25f * std::min( b.r - b.l, b.t - b.b ), 3.0f );
			Segment( out, maxInstances, b.l, b.b, b.l + len, b.b, hw, f );
			Segment( out, maxInstances, b.l, b.b, b.l, b.b + len, hw, f );
			Segment( out, maxInstances, b.r, b.b, b.r - len, b.b, hw, f );
			Segment( out, maxInstances, b.r, b.b, b.r, b.b + len, hw, f );
			Segment( out, maxInstances, b.r, b.t, b.r - len, b.t, hw, f );
			Segment( out, maxInstances, b.r, b.t, b.r, b.t - len, hw, f );
			Segment( out, maxInstances, b.l, b.t, b.l + len, b.t, hw, f );
			Segment( out, maxInstances, b.l, b.t, b.l, b.t - len, hw, f );
			break;
		}
		case kStyleCircle:
			Push( out, maxInstances, { { b.cx, b.cy, 0.5f * std::max( b.r - b.l, b.t - b.b ), 0.0f }, { hw, f, static_cast< float >( kKindRing ), 0.0f } } );
			break;
		case kStyleCrosshair:
		{
			// A gun sight: a ring and four ticks crossing it.
			const float r = std::max( 0.35f * std::max( b.r - b.l, b.t - b.b ), 4.0f );
			Push( out, maxInstances, { { b.cx, b.cy, r, 0.0f }, { hw, f, static_cast< float >( kKindRing ), 0.0f } } );
			Segment( out, maxInstances, b.cx - 1.5f * r, b.cy, b.cx - 0.5f * r, b.cy, hw, f );
			Segment( out, maxInstances, b.cx + 0.5f * r, b.cy, b.cx + 1.5f * r, b.cy, hw, f );
			Segment( out, maxInstances, b.cx, b.cy - 1.5f * r, b.cx, b.cy - 0.5f * r, hw, f );
			Segment( out, maxInstances, b.cx, b.cy + 0.5f * r, b.cx, b.cy + 1.5f * r, hw, f );
			break;
		}
		case kStyleBox:
		default:
			Segment( out, maxInstances, b.l, b.b, b.r, b.b, hw, f );
			Segment( out, maxInstances, b.r, b.b, b.r, b.t, hw, f );
			Segment( out, maxInstances, b.r, b.t, b.l, b.t, hw, f );
			Segment( out, maxInstances, b.l, b.t, b.l, b.b, hw, f );
			break;
		}
	}

	// ---- Labels ----
	if( params.labels != kLabelsNone )
	{
		const float s = static_cast< float >( std::max( params.fontScale, 1 ) );
		char        text[ kMaxLabelLines ][ kMaxLabelChars ];
		for( int i = 0; i < n; ++i )
		{
			if( fade[ i ] <= 0.0f )
				continue;
			const int lineCount = FormatLabel( tracks[ i ], params.labels, params.width, params.height, text );
			int       longest   = 0;
			for( int l = 0; l < lineCount; ++l )
				longest = std::max( longest, static_cast< int >( std::char_traits< char >::length( text[ l ] ) ) );
			for( int l = 0; l < lineCount; ++l )
			{
				float x = 0.0f, y = 0.0f;
				LabelOrigin( tracks[ i ], params, lineCount, longest, l, x, y );
				for( const char* c = text[ l ]; *c != '\0'; ++c, x += kGlyphAdvance * s )
				{
					if( *c == ' ' )
						continue;
					// One font pixel of margin all round, for the dark halo
					// that keeps a label readable over a bright blob.
					Push( out, maxInstances, { { x - s, y - s, x + ( kGlyphW + 1 ) * s, y + ( kGlyphH + 1 ) * s },
					                           { 0.0f, fade[ i ], static_cast< float >( kKindGlyph ), static_cast< float >( static_cast< unsigned char >( *c ) ) } } );
				}
			}
		}
	}
}

void OverlayBounds( const std::vector< Instance >& instances, int width, int height, int ( &box )[ 4 ] )
{
	box[ 0 ] = box[ 1 ] = box[ 2 ] = box[ 3 ] = 0;
	if( instances.empty() || width <= 0 || height <= 0 )
		return;
	float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
	auto  grow = [ & ]( float x0, float y0, float x1, float y1 ) {
		minX = std::min( minX, std::min( x0, x1 ) );
		minY = std::min( minY, std::min( y0, y1 ) );
		maxX = std::max( maxX, std::max( x0, x1 ) );
		maxY = std::max( maxY, std::max( y0, y1 ) );
	};
	for( const Instance& in : instances )
	{
		// Nekončna koordinata ali polovična širina: obsega ne znamo omejiti,
		// zato cela slika (nikoli narisan piksel zunaj pravokotnika).
		bool finite = std::isfinite( in.b[ 0 ] );
		for( float v : in.a )
			finite = finite && std::isfinite( v );
		if( !finite )
		{
			box[ 2 ] = width;
			box[ 3 ] = height;
			return;
		}
		// Isti doseg kot v blobtrack_overlay.vert, plus 1 px rezerve.
		const int   kind  = static_cast< int >( in.b[ 2 ] + 0.5f );
		const float reach = std::max( in.b[ 0 ], 0.5f ) + 1.0f;
		if( kind == 0 )
		{
			// Usmerjen pravokotnik okoli daljice: vogali so krajišča +- reach
			// vzdolž in prečno, po osi največ reach * sqrt( 2 ) < 2 * reach.
			const float m = 2.0f * reach + 1.0f;
			grow( in.a[ 0 ] - m, in.a[ 1 ] - m, in.a[ 0 ] + m, in.a[ 1 ] + m );
			grow( in.a[ 2 ] - m, in.a[ 3 ] - m, in.a[ 2 ] + m, in.a[ 3 ] + m );
		}
		else if( kind == 1 )
		{
			const float m = std::fabs( in.a[ 2 ] ) + reach + 1.0f;
			grow( in.a[ 0 ] - m, in.a[ 1 ] - m, in.a[ 0 ] + m, in.a[ 1 ] + m );
		}
		else
			grow( in.a[ 0 ] - 1.0f, in.a[ 1 ] - 1.0f, in.a[ 2 ] + 1.0f, in.a[ 3 ] + 1.0f );
	}
	const int x0 = std::max( 0, static_cast< int >( std::floor( std::max( minX, -1.0f ) ) ) );
	const int y0 = std::max( 0, static_cast< int >( std::floor( std::max( minY, -1.0f ) ) ) );
	const int x1 = std::min( width, static_cast< int >( std::ceil( std::min( maxX, static_cast< float >( width ) + 1.0f ) ) ) );
	const int y1 = std::min( height, static_cast< int >( std::ceil( std::min( maxY, static_cast< float >( height ) + 1.0f ) ) ) );
	if( x0 >= x1 || y0 >= y1 )
		return;// vse oznake zunaj slike: nič za brisati ali brati
	box[ 0 ] = x0;
	box[ 1 ] = y0;
	box[ 2 ] = x1;
	box[ 3 ] = y1;
}
}// namespace blobmath
