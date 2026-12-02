// Shared by every P6 Overlay Sort fragment shader: prepended after #version at
// InitGL. The line hash and the cell bounds are also written in C++
// (src/SortMath.cpp) and the test checks the two agree.
//
// Work space: work pixel (u, v) is pixel u of line v, +u is the sort
// direction. The packed textures hold four consecutive pixels of a line per
// texel (x, y, z, w = u % 4), so texel (g, v) is pixels 4g .. 4g+3 of line v.

uniform vec2  PictureSize;// W, H in picture px
uniform vec2  WorkCenter; // work-space centre (unpadded)
uniform vec2  Dir;        // GL picture-space unit vector along a line (+u)
uniform vec2  Across;     // GL picture-space unit vector from line to line (+v)
uniform int   WorkWidth;  // pixels per line in use, a multiple of 4
uniform int   WorkHeight; // lines in use
uniform int   CellLength; // the Length cap, a multiple of 4
uniform float Randomness; // 0..1

// Keys are integers 0..kKeyLevels (11 bits), -1 for a wall.
const float kKeyLevels = 2047.0;

// Everything after the key pass is packed: one uint per pixel, four per
// RGBA32UI texel, one texture per pass instead of two (it halved the bytes
// every merge and odd-even pass moves).
//
// "Sort" format, between the merge sort's passes:
//   bits 0..9   source position, relative to the cell (< 1024)
//   bits 10..30 composite key: spanStart * 2048 + key, spanStart relative to
//               the cell (pixelsort_init.frag explains the composite)
// The source in the low bits makes every value unique and orders equal keys
// by position, so a plain integer comparison IS the stable sort.
//
// "State" format, what the output pass reads (the last Sort pass writes it,
// Progressive keeps its state in it):
//   bits 0..10  offset + 1024: source - position, |offset| < 1024
//   bits 11..22 key + 1 (0 = wall); used by Progressive only
uint PackState( float offset, float key )
{
	return uint( int( offset ) + 1024 ) | ( uint( int( key ) + 1 ) << 11u );
}

float StateOffset( uint s )
{
	return float( int( s & 2047u ) - 1024 );
}

float StateKey( uint s )
{
	return float( int( ( s >> 11u ) & 4095u ) - 1 );
}

// Picture pixel holding the centre of work pixel (u, v). At multiples of 90
// degrees every term is exact, so this is an integer permutation.
ivec2 WorkToPicture( int u, int v )
{
	vec2 p = PictureSize * 0.5 + ( float( u ) + 0.5 - WorkCenter.x ) * Dir + ( float( v ) + 0.5 - WorkCenter.y ) * Across;
	return ivec2( floor( p ) );
}

ivec2 PictureToWork( ivec2 q )
{
	vec2 r = vec2( q ) + 0.5 - PictureSize * 0.5;
	return ivec2( floor( WorkCenter + vec2( dot( r, Dir ), dot( r, Across ) ) ) );
}

bool InsidePicture( ivec2 q )
{
	return q.x >= 0 && q.y >= 0 && float( q.x ) < PictureSize.x && float( q.y ) < PictureSize.y;
}

// "lowbias32" (Chris Wellons' hash-prospector). Public domain.
uint HashU( uint x )
{
	x ^= x >> 16u;
	x *= 0x7feb352du;
	x ^= x >> 15u;
	x *= 0x846ca68bu;
	x ^= x >> 16u;
	return x;
}

float LineHash( int line, uint salt )
{
	return float( HashU( uint( line ) * 4u + salt ) >> 8u ) * ( 1.0 / 16777216.0 );
}

// [start, end) of the cell holding pixel u of line v. Whole groups of 4, a
// random phase per line, Randomness shortens the line's cells.
void CellBounds( int v, int u, out int start, out int end )
{
	float h1     = LineHash( v, 0u );
	float h2     = LineHash( v, 1u );
	float scale  = 1.0 - 0.75 * Randomness * h1;
	int   groups = max( 1, int( floor( float( CellLength / 4 ) * scale + 0.5 ) ) );
	int   len    = groups * 4;
	int   phase  = 4 * int( floor( h2 * float( groups ) ) );
	int   k      = u >= phase ? ( u - phase ) / len : -1;
	start        = max( phase + k * len, 0 );
	end          = min( phase + ( k + 1 ) * len, WorkWidth );
}

// Lane `lane` (0..3) of a packed texel, without dynamic vector indexing.
float Lane( vec4 t, int lane )
{
	return dot( t, vec4( equal( ivec4( lane ), ivec4( 0, 1, 2, 3 ) ) ) );
}

#ifdef WALLS
// One bit per work pixel, 32 per texel, set where the pixel is a wall (key < 0).
// Finding a span's ends is then a findMSB / findLSB on one word, rarely a
// short walk over a few more, instead of a walk over the keys.
uniform usampler2D WallTexture;

uint WallWord( int word, int v )
{
	return texelFetch( WallTexture, ivec2( word, v ), 0 ).r;
}

// The last wall before u that is >= floorPos, or floorPos - 1 when none is.
int LastWallBefore( int u, int v, int floorPos )
{
	int  word  = u >> 5;
	uint below = WallWord( word, v ) & ( ( 1u << uint( u & 31 ) ) - 1u );
	if( below != 0u )
		return max( word * 32 + findMSB( below ), floorPos - 1 );
	for( int w = word - 1; w >= ( floorPos >> 5 ); --w )
	{
		uint x = WallWord( w, v );
		if( x != 0u )
			return max( w * 32 + findMSB( x ), floorPos - 1 );
	}
	return floorPos - 1;
}

// The first wall after u that is < ceilPos, or ceilPos when none is.
int FirstWallAfter( int u, int v, int ceilPos )
{
	int  word  = u >> 5;
	int  bit   = u & 31;
	uint above = bit == 31 ? 0u : WallWord( word, v ) & ~( ( 2u << uint( bit ) ) - 1u );
	if( above != 0u )
		return min( word * 32 + findLSB( above ), ceilPos );
	for( int w = word + 1; w <= ( ( ceilPos - 1 ) >> 5 ); ++w )
	{
		uint x = WallWord( w, v );
		if( x != 0u )
			return min( w * 32 + findLSB( x ), ceilPos );
	}
	return ceilPos;
}
#endif
