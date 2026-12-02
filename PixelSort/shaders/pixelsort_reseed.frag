// Progressive, once per frame: carry last frame's sort over to this frame.
//
// The state is not colour, it is a permutation: per position, the offset of
// the pixel shown there (source = position + offset), packed with the key of
// that source (State format, pixelsort_common.glsl). Colours are always
// fetched from the CURRENT frame through it, so a moving picture never leaves
// ghosts of old frames, and an already sorted span stays sorted when the next
// frame is nearly the same picture. Keys are re-read from this frame's key
// texture at each source, so the odd-even steps compare what is on screen now.
//
// An offset is kept only while it still makes sense: this position is keyed
// now, and its source is keyed and in the same cell. Otherwise the position
// shows its own pixel again (offset 0) and the steps re-sort it from there.
// Reset = 1 (first frame, a gap, a resize, entering Progressive) starts from
// the unsorted picture: every offset 0.
uniform sampler2D  KeyTexture;
uniform usampler2D PreviousState;
uniform int        Reset;

out uvec4 packedOut;

float KeyAt( int u, int v )
{
	return Lane( texelFetch( KeyTexture, ivec2( u >> 2, v ), 0 ), u & 3 );
}

uint Carry( int p, int v, int cellStart, int cellEnd, float ownKey, uint previous )
{
	float offset = StateOffset( previous );
	if( ownKey < 0.0 || Reset != 0 || offset == 0.0 )
		return PackState( 0.0, ownKey );
	int source = p + int( offset );
	if( source < cellStart || source >= cellEnd )
		return PackState( 0.0, ownKey );
	float k = KeyAt( source, v );
	if( k < 0.0 )
		return PackState( 0.0, ownKey );
	return PackState( offset, k );
}

void main()
{
	ivec2 g    = ivec2( gl_FragCoord.xy );
	int   v    = g.y;
	int   p    = 4 * g.x;
	vec4  own  = texelFetch( KeyTexture, g, 0 );
	uvec4 prev = texelFetch( PreviousState, g, 0 );
	int   cellStart, cellEnd;
	CellBounds( v, p, cellStart, cellEnd );
	packedOut = uvec4( Carry( p, v, cellStart, cellEnd, own.x, prev.x ),
	                   Carry( p + 1, v, cellStart, cellEnd, own.y, prev.y ),
	                   Carry( p + 2, v, cellStart, cellEnd, own.z, prev.z ),
	                   Carry( p + 3, v, cellStart, cellEnd, own.w, prev.w ) );
}
