// The point map: one texel per point of the cloud, Cols wide and Rows high,
// holding the average premultiplied colour of the picture in that point's
// cell. The point pass then needs one texelFetch per point instead of a
// dozen input taps repeated for each of a quad's four corners.
//
// Each texel averages its whole cell rather than taking one tap at the cell's
// centre: a picture finer than the grid is averaged instead of aliased, so a
// thin bright line between two points still lights both a little instead of
// flickering in and out as it moves -- and the depth it drives does not
// shimmer.
uniform sampler2D InputTexture;// padded hardware texture: read through MaxUV
uniform vec2 MaxUV;
uniform vec2 TexelSize;        // 1 / input picture size
uniform int Cols;
uniform int Rows;
uniform int TapsU;             // 1..5: one tap per ~2 input px of the cell (linear
uniform int TapsV;             //        filtering averages the pixel pair between)

out vec4 fragColor;

void main()
{
	int   j    = int( gl_FragCoord.x );
	int   r    = int( gl_FragCoord.y );
	vec2  cell = vec2( 1.0 / float( Cols ), 1.0 / float( Rows ) );
	vec2  base = vec2( float( j ), float( r ) ) * cell;// the cell's lower left corner

	vec4 sum = vec4( 0.0 );
	for( int a = 0; a < TapsU; ++a )
	{
		for( int b = 0; b < TapsV; ++b )
		{
			vec2 f = vec2( ( float( a ) + 0.5 ) / float( TapsU ), ( float( b ) + 0.5 ) / float( TapsV ) );
			// Clamped to the picture: past it lies the padding of the hardware
			// texture (Difference's edge bug), not more picture.
			vec2 p = clamp( base + f * cell, TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 );
			sum += texture( InputTexture, p * MaxUV );
		}
	}
	fragColor = sum / float( TapsU * TapsV );
}
