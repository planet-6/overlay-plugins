// Pass 1: the sort key of every work pixel, four per texel, or -1 where the
// pixel is not in an interval (outside the threshold band, transparent, or
// outside the picture -- a rotated work space has empty corners). -1 is what
// breaks a line into spans: every later pass treats a negative key as a wall.
//
// The input is premultiplied and padded: it is read with texelFetch at
// integer picture coordinates that WorkToPicture keeps inside the picture, so
// no padding texel can ever be sorted in.
uniform sampler2D InputTexture;
uniform float Low;     // band on the Mask By channel; Low > High selects the outside
uniform float High;
uniform int   MaskBy;  // 0 luma, 1 hue, 2 saturation
uniform int   SortBy;  // 0 luma, 1 hue, 2 saturation
uniform int   Reverse; // 1: key = 2047 - key, so the sort runs descending with ties still in order
uniform float Jitter;  // Randomness * kThresholdJitter

out vec4 fragColor;

// Rec. 709 weights on the encoded values: what "brightness" means to a VJ.
float Luma( vec3 c )
{
	return dot( c, vec3( 0.2126, 0.7152, 0.0722 ) );
}

// HSV hue in [0, 1) and saturation; grey has hue 0.
vec2 HueSaturation( vec3 c )
{
	float mx = max( c.r, max( c.g, c.b ) );
	float mn = min( c.r, min( c.g, c.b ) );
	float d  = mx - mn;
	float s  = mx > 0.0 ? d / mx : 0.0;
	if( d <= 0.0 )
		return vec2( 0.0, s );
	float h;
	if( mx == c.r )
		h = ( c.g - c.b ) / d;
	else if( mx == c.g )
		h = ( c.b - c.r ) / d + 2.0;
	else
		h = ( c.r - c.g ) / d + 4.0;
	h = h / 6.0;
	return vec2( h < 0.0 ? h + 1.0 : h, s );
}

float Channel( vec3 c, int which )
{
	if( which == 1 )
		return HueSaturation( c ).x;
	if( which == 2 )
		return HueSaturation( c ).y;
	return Luma( c );
}

bool InBand( float value, float lo, float hi )
{
	// Low > High wraps: everything outside the band (for hue, the band across red).
	return lo <= hi ? ( value >= lo && value <= hi ) : ( value >= lo || value <= hi );
}

float KeyAt( int u, int v, float lo, float hi )
{
	if( u >= WorkWidth )
		return -1.0;
	ivec2 q = WorkToPicture( u, v );
	if( !InsidePicture( q ) )
		return -1.0;
	vec4 c = texelFetch( InputTexture, q, 0 );
	if( c.a < 0.5 / 255.0 )
		return -1.0;// fully transparent: keeps the clip's shape
	vec3 rgb = clamp( c.rgb / c.a, 0.0, 1.0 );
	if( !InBand( Channel( rgb, MaskBy ), lo, hi ) )
		return -1.0;
	// 11 bits, as an integer: exact in half float (integers to 2048), small
	// enough for the merge sort's composite key, and the SAME quantised key in
	// Sort and Progressive, so both arrive at the same stable order.
	float k = floor( Channel( rgb, SortBy ) * kKeyLevels + 0.5 );
	return Reverse != 0 ? kKeyLevels - k : k;
}

void main()
{
	ivec2 g  = ivec2( gl_FragCoord.xy );
	float j  = Jitter * ( 2.0 * LineHash( g.y, 2u ) - 1.0 );
	float lo = Low + j;
	float hi = High + j;
	// A slider at its end means everything on that side: without this the jitter
	// made pure white (High 1) and pure black (Low 0) walls on half the lines.
	if( Low <= High )
	{
		if( Low <= 0.0 )
			lo = -1.0;
		if( High >= 1.0 )
			hi = 2.0;
	}
	int   u  = 4 * g.x;
	fragColor = vec4( KeyAt( u, g.y, lo, hi ), KeyAt( u + 1, g.y, lo, hi ),
	                  KeyAt( u + 2, g.y, lo, hi ), KeyAt( u + 3, g.y, lo, hi ) );
}
