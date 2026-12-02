// Sort, first pass of the merge sort: every run of 16 pixels (aligned to its
// cell's start) sorted on its own, four output pixels per fragment. Starting
// at 16 rather than 1 saves four merge passes for a few dozen vector compares
// per fragment.
//
// The trick that lets ONE sort of the whole cell respect the spans: the key
// sorted on is a composite, spanStart * 2048 + key, with spanStart the
// position (in the cell) where the pixel's span begins. Spans are ordered by
// position, so sorting the composite never moves a pixel out of its span. A
// wall gets its own position as spanStart and key 0: it is above everything
// of the span before it and below everything of the span after it, so it
// stays exactly where it is. Packed with the source position below it (Sort
// format, pixelsort_common.glsl), every value is unique and the rank is a
// plain count.
//
// With Final (cells of 16 or less: no merge pass follows) the output is in
// State format, which is what the output pass reads.
//
// Written out in vectors with no arrays and no loops on purpose: the first
// version, with float[16] arrays in nested loops, spilled to memory and cost
// 0.5 ms at 1080p.
uniform sampler2D KeyTexture;
uniform int       Final;

out uvec4 packedOut;

uvec4 C0, C1, C2, C3;// the run's packed values, in position order
const vec4 I0 = vec4( 0.0, 1.0, 2.0, 3.0 );

float Rank( uint c )
{
	uvec4 cc = uvec4( c );
	vec4  n  = vec4( lessThan( C0, cc ) ) + vec4( lessThan( C1, cc ) ) + vec4( lessThan( C2, cc ) ) + vec4( lessThan( C3, cc ) );
	return dot( n, vec4( 1.0 ) );
}

float gFirst;// this fragment's first slot in the run
uvec4 gOut;

void Place( uint c, float idx )
{
	vec4 slot = vec4( equal( vec4( Rank( c ) - gFirst ), I0 ) );
	if( slot == vec4( 0.0 ) )
		return;
	uint value = c;
	if( Final != 0 )
		value = PackState( idx - gFirst - dot( slot, I0 ), 0.0 );// source - destination
	gOut += uvec4( slot ) * value;
}

// Last wall strictly before each element, carried along the run (-1e9 = none).
vec4 PrefixWall( vec4 keys, vec4 pos, inout float carry )
{
	vec4 w = mix( vec4( -1e9 ), pos, vec4( lessThan( keys, vec4( 0.0 ) ) ) );
	vec4 e;
	e.x   = carry;
	e.y   = max( e.x, w.x );
	e.z   = max( e.y, w.y );
	e.w   = max( e.z, w.z );
	carry = max( e.w, w.w );
	return e;
}

uvec4 Pack( vec4 keys, vec4 pos, vec4 lastWall, float startBase, float cellStart, float runEnd )
{
	vec4  start = max( vec4( startBase ), lastWall + 1.0 );
	vec4  wall  = vec4( lessThan( keys, vec4( 0.0 ) ) );
	vec4  comp  = mix( ( start - cellStart ) * 2048.0 + keys, ( pos - cellStart ) * 2048.0, wall );
	uvec4 value = ( uvec4( comp ) << 10u ) | uvec4( pos - cellStart );
	uvec4 past  = uvec4( greaterThanEqual( pos, vec4( runEnd ) ) );
	return value | ( past * 0xffffffffu );// past the cell: all ones, sorts last, never placed
}

void main()
{
	ivec2 g  = ivec2( gl_FragCoord.xy );
	int   v  = g.y;
	int   u0 = 4 * g.x;
	int   cellStart, cellEnd;
	CellBounds( v, u0, cellStart, cellEnd );
	// Four walls (outside the band, or the empty corners of a turned work space)
	// stay put: their own composite at their own position, nothing to rank.
	if( all( lessThan( texelFetch( KeyTexture, g, 0 ), vec4( 0.0 ) ) ) )
	{
		uvec4 pos = uvec4( u0 - cellStart ) + uvec4( 0u, 1u, 2u, 3u );
		packedOut = Final != 0 ? uvec4( PackState( 0.0, 0.0 ) ) : ( pos << 21u ) | pos;
		return;
	}
	int runBase = cellStart + ( ( u0 - cellStart ) / 16 ) * 16;
	int runEnd  = min( runBase + 16, cellEnd );
	int t0      = runBase >> 2;

	vec4 K0 = texelFetch( KeyTexture, ivec2( t0, v ), 0 );
	vec4 K1 = runBase + 4 < runEnd ? texelFetch( KeyTexture, ivec2( t0 + 1, v ), 0 ) : vec4( -1.0 );
	vec4 K2 = runBase + 8 < runEnd ? texelFetch( KeyTexture, ivec2( t0 + 2, v ), 0 ) : vec4( -1.0 );
	vec4 K3 = runBase + 12 < runEnd ? texelFetch( KeyTexture, ivec2( t0 + 3, v ), 0 ) : vec4( -1.0 );

	// One bitmask lookup for the span start at the run's first pixel; inside
	// the run, a prefix max of wall positions does the rest.
	float base      = float( runBase );
	float startBase = float( LastWallBefore( runBase, v, cellStart ) + 1 );
	float carry     = -1e9;
	vec4  P0 = base + I0, P1 = P0 + 4.0, P2 = P0 + 8.0, P3 = P0 + 12.0;
	vec4  E0 = PrefixWall( K0, P0, carry );
	vec4  E1 = PrefixWall( K1, P1, carry );
	vec4  E2 = PrefixWall( K2, P2, carry );
	vec4  E3 = PrefixWall( K3, P3, carry );
	float cs = float( cellStart ), re = float( runEnd );
	C0 = Pack( K0, P0, E0, startBase, cs, re );
	C1 = Pack( K1, P1, E1, startBase, cs, re );
	C2 = Pack( K2, P2, E2, startBase, cs, re );
	C3 = Pack( K3, P3, E3, startBase, cs, re );

	gFirst = float( u0 - runBase );
	gOut   = uvec4( 0u );
	Place( C0.x, 0.0 );
	Place( C0.y, 1.0 );
	Place( C0.z, 2.0 );
	Place( C0.w, 3.0 );
	Place( C1.x, 4.0 );
	Place( C1.y, 5.0 );
	Place( C1.z, 6.0 );
	Place( C1.w, 7.0 );
	Place( C2.x, 8.0 );
	Place( C2.y, 9.0 );
	Place( C2.z, 10.0 );
	Place( C2.w, 11.0 );
	Place( C3.x, 12.0 );
	Place( C3.y, 13.0 );
	Place( C3.z, 14.0 );
	Place( C3.w, 15.0 );
	packedOut = gOut;
}
