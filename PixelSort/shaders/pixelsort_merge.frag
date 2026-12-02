// Sort, one merge pass: sorted runs of RunLength become sorted runs of twice
// that, inside each cell. A fragment shader can only gather, so each fragment
// finds where ITS four output slots sit on the merge path (a binary search,
// Green, McColl & Bader, "GPU merge path", 2012), loads the next four of each
// run in two texel fetches apiece and merges four steps in registers. Values
// are unique (Sort format, pixelsort_common.glsl), so there are no ties to
// break and the order is the stable sort.
//
// log2( Length / 16 ) passes in all: 4 for the default 256. The cost per pass
// does not grow with the span length (walls are skipped early), unlike a rank count, which is quadratic in
// the span length (CLAUDE.md, Performance, has the numbers). The last pass
// (Final) writes State format for the output pass.
uniform usampler2D SortTexture;
uniform int        RunLength;
uniform int        Final;

out uvec4 packedOut;

int gV;
int gLastTexel;

uint At( int u )
{
	uvec4 t = texelFetch( SortTexture, ivec2( u >> 2, gV ), 0 );
	int   r = u & 3;
	return r == 0 ? t.x : r == 1 ? t.y : r == 2 ? t.z : t.w;
}

// Elements u .. u+3: two texel fetches and a lane shift.
uvec4 Four( int u )
{
	int   t  = u >> 2;
	int   r  = u & 3;
	uvec4 lo = texelFetch( SortTexture, ivec2( t, gV ), 0 );
	if( r == 0 )
		return lo;
	uvec4 hi = texelFetch( SortTexture, ivec2( min( t + 1, gLastTexel ), gV ), 0 );
	if( r == 1 )
		return uvec4( lo.yzw, hi.x );
	if( r == 2 )
		return uvec4( lo.zw, hi.xy );
	return uvec4( lo.w, hi.xyz );
}

void main()
{
	ivec2 g    = ivec2( gl_FragCoord.xy );
	gV         = g.y;
	gLastTexel = WorkWidth / 4 - 1;
	int u0     = 4 * g.x;
	int cellStart, cellEnd;
	CellBounds( gV, u0, cellStart, cellEnd );
	// Four values already alone in their own place (walls): the composite says
	// "my span starts here" with key 0, and exactly the values of earlier
	// positions are smaller, so no pass ever moves them. No search, no merge.
	uvec4 pos = uvec4( u0 - cellStart ) + uvec4( 0u, 1u, 2u, 3u );
	uvec4 own = texelFetch( SortTexture, g, 0 );
	if( own == ( ( pos << 21u ) | pos ) )
	{
		packedOut = Final != 0 ? uvec4( PackState( 0.0, 0.0 ) ) : own;
		return;
	}
	int m        = RunLength;
	int pairBase = cellStart + ( ( u0 - cellStart ) / ( 2 * m ) ) * ( 2 * m );
	int aEnd     = min( pairBase + m, cellEnd );
	int bEnd     = min( pairBase + 2 * m, cellEnd );
	int lenA     = aEnd - pairBase;
	int lenB     = bEnd - aEnd;
	int o        = u0 - pairBase;

	// Merge path: i = how many of the first o outputs come from run A.
	int lo = max( 0, o - lenB );
	int hi = min( o, lenA );
	while( lo < hi )
	{
		int mid = ( lo + hi ) >> 1;
		if( At( pairBase + mid ) < At( aEnd + o - mid - 1 ) )
			lo = mid + 1;
		else
			hi = mid;
	}
	int i = lo;
	int j = o - lo;

	// The next four of each run. Past a run's end the values are junk, but
	// the i < lenA / j < lenB tests never take them.
	uvec4 a = Four( pairBase + i );
	uvec4 b = Four( aEnd + j );

	uvec4 result;
	for( int k = 0; k < 4; ++k )
	{
		uint av    = a.x;
		uint bv    = b.x;
		bool takeA = i < lenA && ( j >= lenB || av < bv );
		uint value;
		if( takeA )
		{
			value = av;
			a     = a.yzwx;
			++i;
		}
		else
		{
			value = bv;
			b     = b.yzwx;
			++j;
		}
		if( Final != 0 )// cell-relative source -> offset from here
			value = PackState( float( cellStart + int( value & 1023u ) - ( u0 + k ) ), 0.0 );
		result[ k ] = value;
	}
	packedOut = result;
}
