// Pass 1: the host's input -> our work-resolution copy (RGBA16F).
//
// Full copies, Half box-averages 2x2, Quarter 4x4: a work texel's centre lies
// on the corner between input texels, so one linear tap averages 2x2 and four
// of them average 4x4. Averaging (not point-sampling) matters -- a decimated
// picture aliases fine texture into crawling noise, which Kuwahara then turns
// into crawling strokes.
//
// Every tap is clamped to the PICTURE, half a texel in. The input is a padded
// hardware texture (Arena's, and the test's): a tap past the edge would read
// the padding, and the last strokes along the frame edge would take its
// colour. Difference/CLAUDE.md has the bug this rule came from.
//
// Colour stays premultiplied: averaging premultiplied RGBA is the correct
// filter for a picture with alpha, and every later pass treats all four
// channels alike.
uniform sampler2D InputTexture;
uniform vec2 MaxUV;
uniform vec2 InputTexel;// 1 / picture size, in picture uv
uniform int Divisor;    // 1 / 2 / 4

in vec2 uv;
out vec4 fragColor;

vec4 Tap( vec2 p )
{
	p = clamp( p, InputTexel * 0.5, vec2( 1.0 ) - InputTexel * 0.5 );
	return texture( InputTexture, p * MaxUV );
}

void main()
{
	if( Divisor >= 4 )
	{
		vec2 d = InputTexel;// one input pixel: the four 2x2 blocks around the centre
		fragColor = 0.25 * ( Tap( uv + vec2( -d.x, -d.y ) ) + Tap( uv + vec2( d.x, -d.y ) )
		                   + Tap( uv + vec2( -d.x, d.y ) ) + Tap( uv + vec2( d.x, d.y ) ) );
	}
	else
		fragColor = Tap( uv );
}
