// Pass 7: what the host sees, at full output resolution.
//
// This pass runs once per OUTPUT pixel (2 MP at 1080p), so every fetch counts:
// it reads 17 textures per pixel, where the first version read ~40 (and before
// that cost 2.3 ms, most of it in an arithmetic noise hash).
//
// 1. The painted work-resolution picture, brought up to full size. A plain
//    bilinear upsample would turn every crisp stroke edge into a 2-4 px ramp.
//    Instead the 4 nearest painted texels are weighed by how much each
//    resembles this pixel of the INPUT (a joint bilateral upsample, Kopf et
//    al. 2007, guided by the painted texels themselves): across an edge the
//    input pixel resembles one side's paint and not the other, so the edge
//    falls where the input's edge is, to the pixel. Inside a region all four
//    are alike and it is an ordinary bilinear blend.
// 2. Saturation, around Rec. 709 luma.
// 3. Edges: dark accents where the painted picture changes sharply. The
//    gradient comes from the SAME four texels the upsample just read (a 2x2
//    difference, per work px), so it costs no fetch at all.
// 4. Brush: bristle streaks along the stroke direction. Static noise is
//    averaged along a short line following the flow (a line integral
//    convolution), smearing it into streaks that lie the way the strokes go.
//    One fetch per tap returns both scales: R = bristles, G = the same noise
//    pre-smoothed over 4 texels (one stroke's brightness). The noise is fixed
//    in picture space -- strokes stay put while the video moves under them --
//    so nothing animates and no time parameter is needed.
// 5. Canvas: a faint woven grain, also fixed in picture space (no fetch).
// 6. Mix with the untouched input.
//
// All of it works on premultiplied colour: every step is a linear mix or a
// multiply, which commutes with alpha, and the result is clamped to
// [ 0, alpha ] so it stays a valid premultiplied colour.
uniform sampler2D InputTexture;// host input, padded: read through MaxUV
uniform sampler2D PaintTexture;// Kuwahara result, work res
uniform sampler2D FlowTexture; // doubled angle, A, strength
uniform sampler2D NoiseTexture;// 256 x 256 static noise, R fine, G smooth; REPEAT + LINEAR
uniform vec2 MaxUV;
uniform vec2 PictureSize;      // output px
uniform vec2 WorkSize;         // work px
uniform int Divisor;           // 1 / 2 / 4
uniform float Radius;          // output px
uniform float Brush;           // 0..1
uniform float Canvas;          // 0..1
uniform float Edges;           // 0..1
uniform float Saturation;      // 0..2, 1 = unchanged
uniform float Mix;             // 0..1

in vec2 uv;
out vec4 fragColor;

const vec3  kLuma  = vec3( 0.2126, 0.7152, 0.0722 );
const float kNoise = 256.0;// NoiseTexture's size

float Hash( vec2 p )
{
	p = fract( p * vec2( 0.1031, 0.1030 ) );
	p += dot( p, p.yx + 33.33 );
	return fract( ( p.x + p.y ) * p.x );
}

// The stroke direction from the flow's doubled angle ( cos 2t, sin 2t ):
// half-angle formulas instead of atan + cos + sin, per pixel.
vec2 Tangent( vec2 doubled )
{
	doubled = doubled / max( length( doubled ), 1e-6 );// linear filtering shortens it between texels
	return vec2( sqrt( max( 0.5 + 0.5 * doubled.x, 0.0 ) ), ( doubled.y >= 0.0 ? 1.0 : -1.0 ) * sqrt( max( 0.5 - 0.5 * doubled.x, 0.0 ) ) );
}

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );

	// -- 1. The 4 nearest painted texels: upsample + their gradient --
	vec2 pos  = uv * WorkSize - 0.5;
	vec2 base = floor( pos );
	vec2 f    = pos - base;
	vec2 lo   = ( clamp( base, vec2( 0.0 ), WorkSize - 1.0 ) + 0.5 ) / WorkSize;
	vec2 hi   = ( clamp( base + 1.0, vec2( 0.0 ), WorkSize - 1.0 ) + 0.5 ) / WorkSize;
	vec4 p00  = texture( PaintTexture, lo );
	vec4 p10  = texture( PaintTexture, vec2( hi.x, lo.y ) );
	vec4 p01  = texture( PaintTexture, vec2( lo.x, hi.y ) );
	vec4 p11  = texture( PaintTexture, hi );

	vec4 paint;
	if( Divisor <= 1 )
		paint = p00;// work = output: the nearest texel IS this pixel (f = 0)
	else
	{
		// Range sigma ~0.15 of full scale: wide enough that a region's own
		// texture (which the paint flattened) does not matter, narrow enough
		// that the two sides of an edge never mix. The small floor keeps a
		// pixel that resembles none of the four on the plain bilinear blend.
		vec4 w  = vec4( ( 1.0 - f.x ) * ( 1.0 - f.y ), f.x * ( 1.0 - f.y ), ( 1.0 - f.x ) * f.y, f.x * f.y );
		vec4 d2 = vec4( dot( p00 - source, p00 - source ), dot( p10 - source, p10 - source ),
		                dot( p01 - source, p01 - source ), dot( p11 - source, p11 - source ) );
		w *= exp( -22.0 * d2 ) + 1e-4;
		paint = ( p00 * w.x + p10 * w.y + p01 * w.z + p11 * w.w ) / dot( w, vec4( 1.0 ) );
	}
	vec3 colour = paint.rgb;

	// -- 2. Saturation --
	float luma = dot( colour, kLuma );
	colour     = mix( vec3( luma ), colour, Saturation );

	// -- 3. Dark accents along the painted contours --
	if( Edges > 0.0 )
	{
		vec4  l  = vec4( dot( p00.rgb, kLuma ), dot( p10.rgb, kLuma ), dot( p01.rgb, kLuma ), dot( p11.rgb, kLuma ) );
		float gx = 0.5 * ( ( l.y + l.w ) - ( l.x + l.z ) );
		float gy = 0.5 * ( ( l.z + l.w ) - ( l.x + l.y ) );
		float magnitude = length( vec2( gx, gy ) );// change per work px
		colour *= 1.0 - Edges * 0.6 * smoothstep( 0.03, 0.2, magnitude );
	}

	vec2 px = uv * PictureSize;// output px, fixed to the picture

	// -- 4. Brush streaks along the flow --
	if( Brush > 0.0 )
	{
		vec4  flow      = texture( FlowTexture, uv );
		vec2  t         = Tangent( flow.xy );
		float len       = max( 3.0, 1.6 * Radius );       // streak length, px
		float bristle   = max( 1.0, 0.18 * Radius ) * kNoise;// px per noise texel x texture size
		// 11 taps spread over +-len (0.32 Radius apart, ~1.8 bristle widths):
		// neighbouring pixels along the stroke share most of their taps, and
		// that sharing is what makes a long streak rather than speckle. A
		// shorter span (tried: +-len/2 with 9 taps) read as scratchy hatching.
		const int kTaps = 5;
		vec2 sum = vec2( 0.0 );
		for( int k = -kTaps; k <= kTaps; ++k )
			sum += texture( NoiseTexture, ( px + t * ( float( k ) / float( kTaps ) * len ) ) / bristle ).rg;
		sum /= float( 2 * kTaps + 1 );
		// Averaging shrinks each scale's spread; the gains put it back to
		// roughly +-0.5 around zero.
		float fine   = ( sum.r - 0.5 ) * 2.6;
		float coarse = ( sum.g - 0.5 ) * 1.6;
		float relief = clamp( 0.6 * fine + 0.4 * coarse, -0.6, 0.6 );
		colour *= 1.0 + Brush * 0.45 * relief;
	}

	// -- 5. Canvas weave --
	if( Canvas > 0.0 )
	{
		vec2  g     = px / 3.0;// one thread every 3 px
		float warp  = 0.5 + 0.5 * cos( 6.2831853 * g.x );
		float weft  = 0.5 + 0.5 * cos( 6.2831853 * g.y );
		float over  = mod( floor( g.x ) + floor( g.y ), 2.0 );// plain weave: threads alternate over/under
		float weave = mix( warp, weft, over ) * 0.75 + 0.25 * Hash( floor( px ) );
		colour *= 1.0 + Canvas * 0.22 * ( weave - 0.5 );
	}

	colour    = clamp( colour, vec3( 0.0 ), vec3( paint.a ) );
	fragColor = mix( source, vec4( colour, paint.a ), Mix );
}
