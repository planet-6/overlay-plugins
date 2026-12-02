// The luma map: one texel per vertex of the raster, Samples wide and Rows
// high, holding the average premultiplied colour of the picture under that
// vertex. Everything the line pass needs is then one texelFetch per vertex
// instead of dozens of input taps repeated for every vertex and its two
// neighbours.
//
// Each texel averages a box: across, the gap to the next vertex plus Smoothing
// px either side (smoothing the luma ALONG the line, the classic control that
// turns a jagged edge into a ramp); up, the whole band between this line and
// the next, so a picture finer than the line spacing is averaged rather than
// aliased -- a thin bright stripe between two lines still lifts both a little
// instead of flickering in and out as it moves.
uniform sampler2D InputTexture;// padded hardware texture: read through MaxUV
uniform vec2 MaxUV;
uniform vec2 TexelSize;        // 1 / input picture size
uniform int Samples;
uniform int Rows;
uniform float SpanU;           // half the box across, in u
uniform float SpanV;           // half the box up, in v
uniform int TapsU;             // 2..9: one tap per ~2 input px of the box (linear
uniform int TapsV;             // 2..5   filtering averages the pixel pair between)

out vec4 fragColor;

void main()
{
	int j = int( gl_FragCoord.x );
	int r = int( gl_FragCoord.y );
	// Vertices run edge to edge (u = 0 and u = 1 both drawn); rows sit at
	// band centres. Must match Project() in lumalines_lines.vert.
	float u = float( j ) / float( Samples - 1 );
	float v = ( float( r ) + 0.5 ) / float( Rows );

	vec4 sum = vec4( 0.0 );
	for( int a = 0; a < TapsU; ++a )
	{
		float du = ( float( a ) / float( TapsU - 1 ) * 2.0 - 1.0 ) * SpanU;
		for( int b = 0; b < TapsV; ++b )
		{
			float dv = ( ( float( b ) + 0.5 ) / float( TapsV ) * 2.0 - 1.0 ) * SpanV;
			// Clamped to the picture: past it lies the padding of the hardware
			// texture (Difference's edge bug), not more picture.
			vec2 p = clamp( vec2( u + du, v + dv ), TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 );
			sum += texture( InputTexture, p * MaxUV );
		}
	}
	fragColor = sum / float( TapsU * TapsV );
}
