// What the host sees. Each picture pixel looks up its work pixel, reads which
// pixel of the line landed there (an offset along the line) and fetches that
// pixel from the input. Offset 0 -- outside every span, or a pixel that
// happens to stay put -- returns the pixel's own input texel, bit-exact.
//
// Every fetch is texelFetch at an integer coordinate inside the picture: the
// input is padded, and padding must never be sorted in.
//
// Feather fades the sorted result back to the input over the last pixels of
// each span (the span's ends come from the wall bitmask). Mix blends with the
// input. Premultiplied pixels are moved whole, alpha included.
uniform sampler2D InputTexture;
uniform usampler2D StateTexture;// State format: the offset per pixel
uniform float     Feather;// px; 0 = hard span ends
uniform float     Mix;    // 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	ivec2 size = ivec2( PictureSize );
	ivec2 q    = clamp( ivec2( floor( uv * PictureSize ) ), ivec2( 0 ), size - 1 );
	vec4  c    = texelFetch( InputTexture, q, 0 );

	ivec2 w = PictureToWork( q );
	if( w.x < 0 || w.y < 0 || w.x >= WorkWidth || w.y >= WorkHeight )
	{
		fragColor = c;
		return;
	}
	ivec2 t      = ivec2( w.x >> 2, w.y );
	uvec4 state  = texelFetch( StateTexture, t, 0 );
	int   lane   = w.x & 3;
	float offset = StateOffset( lane == 0 ? state.x : lane == 1 ? state.y : lane == 2 ? state.z : state.w );
	if( offset == 0.0 )
	{
		fragColor = c;
		return;
	}
	ivec2 s      = clamp( WorkToPicture( w.x + int( offset ), w.y ), ivec2( 0 ), size - 1 );
	vec4  sorted = texelFetch( InputTexture, s, 0 );

	float weight = Mix;
	if( Feather > 0.0 )
	{
		int cellStart, cellEnd;
		CellBounds( w.y, w.x, cellStart, cellEnd );
		int   start = LastWallBefore( w.x, w.y, cellStart ) + 1;
		int   end   = FirstWallAfter( w.x, w.y, cellEnd );
		float edge  = float( min( w.x - start, end - 1 - w.x ) );// 0 at either end of the span
		weight *= clamp( ( edge + 0.5 ) / Feather, 0.0, 1.0 );
	}
	fragColor = weight >= 1.0 ? sorted : mix( c, sorted, weight );
}
