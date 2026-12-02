// One direction of the sensor softness, run twice (horizontal, then vertical).
//
// The first pass reads the host's padded, premultiplied input and turns it
// into ( luma * alpha, alpha ); the second reads that back from our own float
// buffer. Blurring the PREMULTIPLIED luminance together with alpha and
// dividing only at the end (lumaheat_output.frag) is what keeps a transparent
// background from bleeding a dark halo into the edge of a logo: blurring the
// un-premultiplied luminance would average the "black" of empty pixels in.
//
// Luma is Rec. 709 weights on the encoded values -- the brightness a person
// sees, what a gradient map / TouchDesigner's Lookup TOP sorts by -- not linear
// light. Taking it from premultiplied colour is exact: luma is linear in rgb,
// so dot( rgb * a, w ) = luma * a.
uniform sampler2D SourceTexture;
uniform int FromInput;  // 1: the host's input (padded, read through MaxUV); 0: our buffer
uniform vec2 MaxUV;
uniform vec2 PixelSize; // 1 / picture size: Radius is in picture pixels
uniform vec2 ClampTexel;// 1 / size of the texture read: keep taps half a texel inside it
uniform vec2 Direction; // (1,0) or (0,1)
uniform float Radius;   // picture px; the kernel reaches 3 sigma at this distance
uniform int TapsPerSide;// 1..6, about one per working texel (LumaHeatPlugin.cpp)

in vec2 uv;
out vec4 fragColor;

const vec3 kLumaWeights = vec3( 0.2126, 0.7152, 0.0722 );

vec2 Sample( vec2 p )
{
	// Clamp to the picture before reading: the input is a padded hardware
	// texture, and a tap past the edge would read the padding (Difference's
	// "every edge of the frame moves forever" bug).
	p = clamp( p, ClampTexel * 0.5, vec2( 1.0 ) - ClampTexel * 0.5 );
	if( FromInput == 1 )
	{
		vec4 c = texture( SourceTexture, p * MaxUV );
		return vec2( dot( c.rgb, kLumaWeights ), c.a );
	}
	return texture( SourceTexture, p ).rg;
}

void main()
{
	if( Radius <= 0.0 )// the plugin sends exactly 0 for "no blur"
	{
		fragColor = vec4( Sample( uv ), 0.0, 1.0 );
		return;
	}

	// 2 * TapsPerSide + 1 taps, Radius / TapsPerSide apart: at the 32 px
	// maximum that is ~5 px with sigma ~11 px, still two taps per sigma, and
	// the bilinear fetch between texels hides the rest. Gaussian weights,
	// normalised here.
	float sigma = Radius / 3.0;
	float step  = Radius / float( TapsPerSide );
	vec2  sum   = vec2( 0.0 );
	float total = 0.0;
	for( int k = -TapsPerSide; k <= TapsPerSide; ++k )
	{
		float d = float( k ) * step;
		float w = exp( -0.5 * d * d / ( sigma * sigma ) );
		sum += Sample( uv + Direction * PixelSize * d ) * w;
		total += w;
	}
	fragColor = vec4( sum / total, 0.0, 1.0 );
}
