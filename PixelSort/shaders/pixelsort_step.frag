// Progressive: up to 8 phases of odd-even transposition sort (GPU Gems 2,
// ch. 46) in one pass. Each fragment owns four pixels and loads two groups
// either side (20 pixels): after n phases a pixel depends only on pixels
// within n of it, so the middle four are exact for n <= 8. One pass instead
// of eight saves seven full writes and reads of the state.
//
// A pair is swapped when the left key is strictly greater, so equal keys keep
// their order: the result is the same stable sort the Sort mode computes, and
// a span of n pixels is sorted after n phases. Walls (key < 0), pixels of
// another cell and pixels off the line never move.
//
// Written in vec4s with fixed swizzles: the first version kept the window in
// float[20] arrays and ran at 0.55 ms a pass at 1080p (spilled registers).
uniform usampler2D StateTexture;// State format (pixelsort_common.glsl): offset and key
uniform int        Parity;      // of the first phase
uniform int        Phases;      // 1..8

out uvec4 packedOut;

// The window: keys K0..K4 and absolute source positions S0..S4, four pixels
// each, pixel u0 - 8 .. u0 + 11. u0 - 8 is a multiple of 4, so .x / .z are
// the even positions.
vec4 K0, K1, K2, K3, K4;
vec4 S0, S1, S2, S3, S4;

// Compare-exchange (a, b) -> ordered, where both are keyed.
void Exchange( inout float ka, inout float kb, inout float sa, inout float sb )
{
	if( ka >= 0.0 && kb >= 0.0 && ka > kb )
	{
		float t = ka;
		ka      = kb;
		kb      = t;
		t       = sa;
		sa      = sb;
		sb      = t;
	}
}

// Even phase on one group: pairs (x, y) and (z, w), two lanes at once.
void Even( inout vec4 k, inout vec4 s )
{
	vec2  a  = k.xz, b = k.yw;
	bvec2 sw = bvec2( vec2( greaterThanEqual( a, vec2( 0.0 ) ) ) * vec2( greaterThanEqual( b, vec2( 0.0 ) ) ) * vec2( greaterThan( a, b ) ) );
	vec2  lo = mix( a, b, vec2( sw ) ), hi = mix( b, a, vec2( sw ) );
	vec2  sa = mix( s.xz, s.yw, vec2( sw ) ), sb = mix( s.yw, s.xz, vec2( sw ) );
	k        = vec4( lo.x, hi.x, lo.y, hi.y );
	s        = vec4( sa.x, sb.x, sa.y, sb.y );
}

// Odd phase: (y, z) inside each group and (w, next group's x).
void Odd()
{
	Exchange( K0.y, K0.z, S0.y, S0.z );
	Exchange( K1.y, K1.z, S1.y, S1.z );
	Exchange( K2.y, K2.z, S2.y, S2.z );
	Exchange( K3.y, K3.z, S3.y, S3.z );
	Exchange( K4.y, K4.z, S4.y, S4.z );
	Exchange( K0.w, K1.x, S0.w, S1.x );
	Exchange( K1.w, K2.x, S1.w, S2.x );
	Exchange( K2.w, K3.x, S2.w, S3.x );
	Exchange( K3.w, K4.x, S3.w, S4.x );
}

void Phase( int parity )
{
	if( parity == 0 )
	{
		Even( K0, S0 );
		Even( K1, S1 );
		Even( K2, S2 );
		Even( K3, S3 );
		Even( K4, S4 );
	}
	else
		Odd();
}

void Load( int gx, int v, int cellStart, int cellEnd, out vec4 k, out vec4 s )
{
	int  base   = 4 * gx;
	bool inside = base >= cellStart && base < cellEnd;// cells are whole groups
	uvec4 t     = inside ? texelFetch( StateTexture, ivec2( gx, v ), 0 ) : uvec4( 1024u );// offset 0, key -1
	k           = vec4( StateKey( t.x ), StateKey( t.y ), StateKey( t.z ), StateKey( t.w ) );
	s           = vec4( StateOffset( t.x ), StateOffset( t.y ), StateOffset( t.z ), StateOffset( t.w ) ) + vec4( float( base ) ) + vec4( 0.0, 1.0, 2.0, 3.0 );
}

void main()
{
	ivec2 g  = ivec2( gl_FragCoord.xy );
	int   v  = g.y;
	int   u0 = 4 * g.x;
	int   cellStart, cellEnd;
	CellBounds( v, u0, cellStart, cellEnd );
	uvec4 own = texelFetch( StateTexture, g, 0 );
	if( own == uvec4( 1024u ) )// four walls (offset 0, key -1): they never move
	{
		packedOut = own;
		return;
	}
	Load( g.x - 2, v, cellStart, cellEnd, K0, S0 );
	Load( g.x - 1, v, cellStart, cellEnd, K1, S1 );
	Load( g.x, v, cellStart, cellEnd, K2, S2 );
	Load( g.x + 1, v, cellStart, cellEnd, K3, S3 );
	Load( g.x + 2, v, cellStart, cellEnd, K4, S4 );

	int parity = Parity;
	for( int ph = 0; ph < 8; ++ph )
	{
		if( ph >= Phases )
			break;
		Phase( parity );
		parity = 1 - parity;
	}

	vec4 offset = S2 - ( vec4( float( u0 ) ) + vec4( 0.0, 1.0, 2.0, 3.0 ) );
	packedOut   = uvec4( PackState( offset.x, K2.x ), PackState( offset.y, K2.y ), PackState( offset.z, K2.z ), PackState( offset.w, K2.w ) );
}
