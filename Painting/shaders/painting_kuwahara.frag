// Pass 5: the anisotropic Kuwahara filter (Kyprianidis, Kang & Doellner 2009)
// with polynomial sector weights (Kyprianidis, Semmo, Kang & Doellner 2010),
// in the form Acerola's implementation popularised.
//
// Around each pixel an ellipse is laid along the stroke direction: long axis
// a = r * e, short axis b = r / e, e = 1 + Stretch * A (A = anisotropy from
// the flow pass), so a straight edge gets a long thin brush and a flat area a
// round one; a * b = r^2 keeps the area -- and the cost -- the same. The
// ellipse is cut into 8 overlapping sectors. Each sector's weighted mean and
// variance is gathered; the output mixes the sector means, weighted by
//
//   w_k = 1 / ( 1 + ( Hardness * 1000 * variance_k ) ^ ( Sharpness / 2 ) )
//
// A sector lying across an edge has a large variance and drops out; the
// sectors that sit inside one region win. That is what keeps edges hard while
// smoothing everything inside a region into flat strokes.
//
// The polynomial weights replace the paper's original texture of precomputed,
// convolved sector weights: each of the 8 is ( max( 0, y + zeta - eta x^2 ) )^2
// in the sector's own frame, evaluated directly. zeta sets how much the
// sectors overlap at the centre, the zero crossing (0.58 rad, ~ 3 pi / 16) how
// wide each sector is; eta follows from both. Both are fixed: neither reads as
// anything a VJ would reach for, and Acerola and Blender ship them fixed too.
//
// Cost is everything here (it is ~90 % of the frame), so three things that
// change nothing in the result:
//
// - The grid is walked in the ELLIPSE's own frame (i along the stroke, j
//   across), each row only over its own span inside the ellipse: a long
//   diagonal ellipse fills a third of its image-space bounding box, and even
//   an axis-aligned one only pi/4 of its own.
// - Taps come in pairs, v and -v (Kyprianidis et al. 2010, "rotational
//   symmetry"): the weights at -v are the weights at v shifted by four
//   sectors, so one weight evaluation serves two taps and the loop covers
//   half the ellipse.
// - A sector's variance summed over r, g, b is E[ |c|^2 ] - |E[ c ]|^2, so per
//   sector only the scalar sum of |c|^2 is gathered, not an rgb vector of
//   squares. The eight per-sector scalars travel as two vec4s (sectors
//   0 2 4 6 and 1 3 5 7), which is also how the weights come out.
//
// Measured on an M3 Pro, 1080p at Half, Radius 10: the straightforward version
// (arrays of 8, every tap weighed, rgb variance) took 4.4 ms for this pass,
// this one 2.5 ms; with PaintMath's sparser grid (2.5 steps per radius, taps
// reading a box-downsampled copy) ~0.5 ms, and ~0.1 ms at Quarter, the default.
//
// The pass is ALU-bound, not bandwidth-bound: reading an RGBA8 source instead
// of RGBA16F changed nothing measurable.
uniform sampler2D SourceTexture;// prep (work res) or a 2^n box-downsampled copy when the step is >= 2 work px
uniform sampler2D FlowTexture;  // doubled angle, A, strength -- at half the work resolution, linearly filtered
uniform vec2 TexelSize;         // 1 / work size
uniform float Radius;           // work px
uniform float Step;             // work px between taps (PaintMath::TapStep)
uniform float Stretch;          // 0..3
uniform float Sharpness;        // q, 1..16
uniform float Hardness;         // 1..32

in vec2 uv;
out vec4 fragColor;

const float kZeta         = 0.2;
const float kZeroCrossing = 0.58;
const float kMaxElongation = 3.0;// a/b up to 9: longer than that reads as smear, not stroke

// The stroke direction from the flow's doubled angle ( cos 2t, sin 2t ):
// half-angle formulas instead of atan + cos + sin, per pixel.
vec2 Tangent( vec2 doubled )
{
	doubled = doubled / max( length( doubled ), 1e-6 );// linear filtering shortens it between texels
	return vec2( sqrt( max( 0.5 + 0.5 * doubled.x, 0.0 ) ), ( doubled.y >= 0.0 ? 1.0 : -1.0 ) * sqrt( max( 0.5 - 0.5 * doubled.x, 0.0 ) ) );
}

// The eight sector weights of one tap at v (|v| <= 0.5), already multiplied by
// the Gaussian fall-off and normalised so they sum to it: sectors 0 2 4 6 in
// `even`, 1 3 5 7 in `odd`. The tap at -v has the weights even.zwxy, odd.zwxy.
void Weights( vec2 v, float eta, out vec4 even, out vec4 odd )
{
	float vxx = kZeta - eta * v.x * v.x;
	float vyy = kZeta - eta * v.y * v.y;
	even      = max( vec4( v.y + vxx, -v.x + vyy, -v.y + vxx, v.x + vyy ), 0.0 );
	even *= even;
	vec2 r = 0.70710678 * vec2( v.x - v.y, v.x + v.y );// the same, 45 degrees on
	vxx    = kZeta - eta * r.x * r.x;
	vyy    = kZeta - eta * r.y * r.y;
	odd    = max( vec4( r.y + vxx, -r.x + vyy, -r.y + vxx, r.x + vyy ), 0.0 );
	odd *= odd;
	float g = exp( -3.125 * dot( v, v ) ) / max( dot( even + odd, vec4( 1.0 ) ), 1e-8 );
	even *= g;
	odd *= g;
}

void main()
{
	vec4 flow = texture( FlowTexture, uv );
	vec2  t         = Tangent( flow.xy );                        // along the stroke
	vec2  n         = vec2( -t.y, t.x );                         // across it
	float e         = clamp( 1.0 + Stretch * flow.z, 1.0, kMaxElongation );
	float a         = max( Radius * e, 0.5 );
	float b         = max( Radius / e, 0.5 );

	float sinZ = sin( kZeroCrossing );
	float eta  = ( kZeta + cos( kZeroCrossing ) ) / ( sinZ * sinZ );

	// Per sector: weighted sum of premultiplied RGBA ...
	vec4 m0 = vec4( 0.0 ), m1 = vec4( 0.0 ), m2 = vec4( 0.0 ), m3 = vec4( 0.0 );
	vec4 m4 = vec4( 0.0 ), m5 = vec4( 0.0 ), m6 = vec4( 0.0 ), m7 = vec4( 0.0 );
	// ... of |rgb|^2, and of the weights, for sectors 0 2 4 6 / 1 3 5 7.
	vec4 sqEven = vec4( 0.0 ), sqOdd = vec4( 0.0 );
	vec4 wEven  = vec4( 0.0 ), wOdd  = vec4( 0.0 );

	vec2 stepT = t * Step * TexelSize;
	vec2 stepN = n * Step * TexelSize;
	vec2 toV   = vec2( 0.5 * Step / a, 0.5 * Step / b );// grid index -> normalised ellipse coords, |v| <= 0.5

	// The centre tap, alone (it is its own mirror image).
	{
		vec4 E, O;
		Weights( vec2( 0.0 ), eta, E, O );
		vec4  c  = texture( SourceTexture, uv );
		float c2 = dot( c.rgb, c.rgb );
		m0 += c * E.x; m2 += c * E.y; m4 += c * E.z; m6 += c * E.w;
		m1 += c * O.x; m3 += c * O.y; m5 += c * O.z; m7 += c * O.w;
		sqEven += c2 * E; sqOdd += c2 * O;
		wEven += E; wOdd += O;
	}

	// Half the ellipse: row 0 for i > 0, rows j > 0 for every i; each tap
	// (i, j) brings its mirror (-i, -j) along.
	int nb = int( floor( 0.5 / toV.y ) );
	for( int j = 0; j <= nb; ++j )
	{
		float vy   = float( j ) * toV.y;
		int   span = int( floor( sqrt( max( 0.25 - vy * vy, 0.0 ) ) / toV.x ) );
		for( int i = ( j == 0 ? 1 : -span ); i <= span; ++i )
		{
			vec2 v = vec2( float( i ) * toV.x, vy );
			vec4 E, O;
			Weights( v, eta, E, O );
			vec2  offset = float( i ) * stepT + float( j ) * stepN;
			vec4  c      = texture( SourceTexture, uv + offset );// at v
			vec4  d      = texture( SourceTexture, uv - offset );// at -v
			float c2     = dot( c.rgb, c.rgb );
			float d2     = dot( d.rgb, d.rgb );
			m0 += c * E.x + d * E.z;
			m2 += c * E.y + d * E.w;
			m4 += c * E.z + d * E.x;
			m6 += c * E.w + d * E.y;
			m1 += c * O.x + d * O.z;
			m3 += c * O.y + d * O.w;
			m5 += c * O.z + d * O.x;
			m7 += c * O.w + d * O.y;
			sqEven += c2 * E + d2 * E.zwxy;
			sqOdd += c2 * O + d2 * O.zwxy;
			wEven += E + E.zwxy;
			wOdd += O + O.zwxy;
		}
	}

	// The weight 1 / ( 1 + x^p ) with x = Hardness * 1000 * variance and
	// p = Sharpness / 2 overflows: at Hardness 32, Sharpness 16 a busy sector
	// has x ~ 1e4 and x^8 ~ 1e32, past half-float and close to float range.
	// When EVERY sector overflows, all weights become 0 and the pixel has no
	// answer -- exactly in the busiest texture, where it shows as sparkle.
	// So the weights are formed in log space and divided by the best sector's
	// x^p before exponentiating; the common factor cancels in the final
	// normalisation, and the best sector always keeps a weight near 1.
	// (Every sector receives the centre tap, so no weight sum is ever 0.)
	vec4 meanE[ 4 ] = vec4[ 4 ]( m0 / wEven.x, m2 / wEven.y, m4 / wEven.z, m6 / wEven.w );
	vec4 meanO[ 4 ] = vec4[ 4 ]( m1 / wOdd.x, m3 / wOdd.y, m5 / wOdd.z, m7 / wOdd.w );
	vec4 lenE = vec4( dot( meanE[ 0 ].rgb, meanE[ 0 ].rgb ), dot( meanE[ 1 ].rgb, meanE[ 1 ].rgb ),
	                  dot( meanE[ 2 ].rgb, meanE[ 2 ].rgb ), dot( meanE[ 3 ].rgb, meanE[ 3 ].rgb ) );
	vec4 lenO = vec4( dot( meanO[ 0 ].rgb, meanO[ 0 ].rgb ), dot( meanO[ 1 ].rgb, meanO[ 1 ].rgb ),
	                  dot( meanO[ 2 ].rgb, meanO[ 2 ].rgb ), dot( meanO[ 3 ].rgb, meanO[ 3 ].rgb ) );
	vec4 varE = abs( sqEven / wEven - lenE );
	vec4 varO = abs( sqOdd / wOdd - lenO );
	float p   = 0.5 * Sharpness;
	vec4 lwE  = p * log( max( Hardness * 1000.0 * varE, 1e-20 ) );// log( x^p )
	vec4 lwO  = p * log( max( Hardness * 1000.0 * varO, 1e-20 ) );
	vec4 lo4  = min( lwE, lwO );
	float shift = max( min( min( lo4.x, lo4.y ), min( lo4.z, lo4.w ) ), 0.0 );
	// 1 / ( 1 + x^p ), times e^shift: 1 / ( e^-shift + x^p / e^shift ).
	vec4 wE = 1.0 / ( exp( -shift ) + exp( min( lwE - shift, 80.0 ) ) );
	vec4 wO = 1.0 / ( exp( -shift ) + exp( min( lwO - shift, 80.0 ) ) );

	vec4 result = meanE[ 0 ] * wE.x + meanE[ 1 ] * wE.y + meanE[ 2 ] * wE.z + meanE[ 3 ] * wE.w
	            + meanO[ 0 ] * wO.x + meanO[ 1 ] * wO.y + meanO[ 2 ] * wO.z + meanO[ 3 ] * wO.w;
	fragColor = result / dot( wE + wO, vec4( 1.0 ) );
}
