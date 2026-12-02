// Analysis, step 1: the "how much does this count" value of every sub-cell of
// a small grid (twice the mask's resolution each way, 320 x 180 for a 16:9
// picture), averaged straight off the full-size input -- the down-res step of
// every TouchDesigner blob-tracking recipe, done in one pass.
//
//   0 Brightness -- Rec. 709 luma of the premultiplied input (transparent = dark)
//   1 Motion     -- |luma - background| x 4, against a running-average
//                   background kept in BackgroundTexture (Adapt); the
//                   background subtraction the Blob Track TOP does with a
//                   second input, with the background learned instead
//   2 Color      -- chroma of the un-premultiplied average, near Key Hue
//   3 Darkness   -- alpha - luma: dark parts of an opaque picture
//
// Second output: the updated motion background, mix( luma, old, Keep ), so a
// change is 99 % absorbed after Adapt (Keep from BlobMath, per frame). Keep < 0
// = reset: the background becomes this frame and nothing counts as motion.
uniform sampler2D InputTexture;     // padded: read through MaxUV
uniform sampler2D BackgroundTexture;// last frame's background, this grid's size
uniform vec2 MaxUV;
uniform vec2 InputTexel;            // 1 / input picture size
uniform vec2 CellUV;                // one sub-cell, in picture uv
uniform int Taps;                   // per axis, 1..4
uniform int Source;
uniform float KeyHue;               // 0..1
uniform float Keep;

in vec2 uv;
layout( location = 0 ) out vec4 valueOut;
layout( location = 1 ) out vec4 backgroundOut;

const vec3 kLuma = vec3( 0.2126, 0.7152, 0.0722 );

vec4 CellAverage()
{
	// Taps spread evenly over the sub-cell; linear filtering averages the
	// 2 x 2 input pixels around each, so 4 x 4 taps cover a 7 x 7 px cell
	// (1080p) without a gap. Every tap is clamped half a texel inside the
	// picture: past it is the padding of Arena's hardware texture.
	vec4  sum = vec4( 0.0 );
	float n   = float( Taps );
	for( int j = 0; j < Taps; ++j )
		for( int i = 0; i < Taps; ++i )
		{
			vec2 o = ( vec2( float( i ), float( j ) ) + 0.5 ) / n - 0.5;
			vec2 p = clamp( uv + o * CellUV, InputTexel * 0.5, vec2( 1.0 ) - InputTexel * 0.5 );
			sum += texture( InputTexture, p * MaxUV );
		}
	return sum / ( n * n );
}

float HueOf( vec3 c, out float chroma )
{
	float mx = max( c.r, max( c.g, c.b ) );
	float mn = min( c.r, min( c.g, c.b ) );
	chroma   = mx - mn;
	if( chroma < 1e-5 )
		return 0.0;
	float h;
	if( mx == c.r )
		h = mod( ( c.g - c.b ) / chroma, 6.0 );
	else if( mx == c.g )
		h = ( c.b - c.r ) / chroma + 2.0;
	else
		h = ( c.r - c.g ) / chroma + 4.0;
	return h / 6.0;
}

void main()
{
	vec4  c          = CellAverage();
	float luma       = dot( c.rgb, kLuma );
	float background = texture( BackgroundTexture, uv ).r;

	float value;
	if( Source == 1 )
		value = Keep < 0.0 ? 0.0 : abs( luma - background ) * 4.0;
	else if( Source == 2 )
	{
		vec3  straight = c.a > 1e-4 ? c.rgb / c.a : vec3( 0.0 );
		float chroma;
		float hue = HueOf( straight, chroma );
		float d   = abs( hue - KeyHue );
		d         = min( d, 1.0 - d );// around the colour wheel
		// Full weight within 30 degrees of the key, none past 60.
		value = chroma * c.a * ( 1.0 - smoothstep( 1.0 / 12.0, 1.0 / 6.0, d ) );
	}
	else if( Source == 3 )
		value = max( c.a - luma, 0.0 );
	else
		value = luma;

	valueOut      = vec4( value, 0.0, 0.0, 1.0 );
	backgroundOut = vec4( Keep < 0.0 ? luma : mix( luma, background, Keep ), 0.0, 0.0, 1.0 );
}
