// The displacement field, in pixels, at a quarter of the picture's resolution.
//
// Every later pass samples the picture at  p + field( p ) , so the picture's
// content moves by  -field . The field is smooth on the scale of Scale
// (>= 16 px), so a quarter-resolution field interpolated bilinearly is
// indistinguishable from a full one and costs a sixteenth.
//
// Both sources produce a 2D gradient and then rotate it by Angle:
//
//   Noise -- the gradient of a scalar fBm "potential", domain-warped once
//            (Inigo Quilez, "Domain Warping"). Rotated by 90 degrees the
//            gradient becomes the CURL of the potential: a divergence-free
//            field, which moves the picture around in eddies without
//            squeezing it into ridges or holes. That is what reads as liquid
//            (Bridson's curl noise); 0 degrees (plain gradient) bunches the
//            picture up along lines instead.
//   Luma  -- the gradient of the input's brightness, smoothed to Scale (the
//            TouchDesigner Slope TOP -> Displace TOP recipe). At 0 degrees the
//            picture is sampled uphill, so content moves away from bright
//            areas: bright shapes swell. 90 degrees slides it along the
//            brightness contours, 180 pulls it into the bright areas.
uniform int Source;          // 0 Noise, 1 Luma
uniform vec2 PictureSize;    // px
uniform float Amount;        // px, the cap on |field|
uniform float Scale;         // px, the size of one feature
uniform float Detail;        // 1..5 octaves, fractional
uniform float Angle;         // radians
uniform float Phase;         // the flow clock, lattice cells, wraps at 256
uniform vec2 DriftOffset;    // how far the pattern has drifted, lattice cells (not Scale-widths), wraps at 256
uniform sampler2D LumaTexture;// our own R16F buffer with mips, no padding
uniform float LumaLod;       // mip level of the HALF-res chain that matches Scale; the CPU keeps it below the last level
uniform float FieldSpacing;  // picture px per texel of this field (4)

// Lattice cells per Scale-width; the same number as DisplaceMath's
// kCellsPerScale (one swirl is about half a cell, so this makes it ~Scale).
const float kCellsPerScale = 0.5;

// Noise gradient -> "full strength". See the calibration note in main().
const float kNoiseGain = 0.39;

in vec2 uv;
out vec4 fragColor;

// ---------------------------------------------------------------------------
// Periodic 3D gradient noise.
//
// The lattice repeats every 256 cells in x, y and z (corner indices & 255).
// The CPU wraps Phase and DriftOffset at 256 too, so the clock can run for
// days without the float precision loss that would make the flow step --
// and the wrap itself is invisible, because the noise is periodic there.
// Every octave uses an integer multiple of both, which keeps it periodic too.
// ---------------------------------------------------------------------------
uint Hash( ivec3 c )
{
	uvec3 u = uvec3( c & 255 );
	uint  s = u.x + 256u * ( u.y + 256u * u.z );
	// PCG output permutation: cheap and with no visible lattice pattern.
	s      = s * 747796405u + 2891336453u;
	uint w = ( ( s >> ( ( s >> 28u ) + 4u ) ) ^ s ) * 277803737u;
	return ( w >> 22u ) ^ w;
}

// Ken Perlin's 12 edge gradients (16 with 4 repeats, his "improved noise"
// table), as vectors so the noise can return its own derivatives.
const vec3 kGradients[ 16 ] = vec3[](
	vec3( 1, 1, 0 ), vec3( -1, 1, 0 ), vec3( 1, -1, 0 ), vec3( -1, -1, 0 ),
	vec3( 1, 0, 1 ), vec3( -1, 0, 1 ), vec3( 1, 0, -1 ), vec3( -1, 0, -1 ),
	vec3( 0, 1, 1 ), vec3( 0, -1, 1 ), vec3( 0, 1, -1 ), vec3( 0, -1, -1 ),
	vec3( 1, 1, 0 ), vec3( 0, -1, 1 ), vec3( -1, 1, 0 ), vec3( 0, -1, -1 ) );

vec3 Gradient( ivec3 c )
{
	return kGradients[ Hash( c ) & 15u ];
}

// Gradient noise with its analytic derivatives: vec4( value, d/dx, d/dy, d/dz ).
// (Inigo Quilez, "Gradient noise derivatives".) The field IS a derivative, so
// computing it analytically costs one noise evaluation where a central
// difference costs four -- the difference between ~2 ms and ~0.5 ms at 1080p.
vec4 NoiseD( vec3 p )
{
	vec3  pf = floor( p );
	ivec3 i  = ivec3( pf );
	vec3  w  = p - pf;
	// Quintic fade: continuous second derivative, so the field has no creases
	// at cell borders.
	vec3 u  = w * w * w * ( w * ( w * 6.0 - 15.0 ) + 10.0 );
	vec3 du = 30.0 * w * w * ( w * ( w - 2.0 ) + 1.0 );

	vec3 ga = Gradient( i + ivec3( 0, 0, 0 ) );
	vec3 gb = Gradient( i + ivec3( 1, 0, 0 ) );
	vec3 gc = Gradient( i + ivec3( 0, 1, 0 ) );
	vec3 gd = Gradient( i + ivec3( 1, 1, 0 ) );
	vec3 ge = Gradient( i + ivec3( 0, 0, 1 ) );
	vec3 gf = Gradient( i + ivec3( 1, 0, 1 ) );
	vec3 gg = Gradient( i + ivec3( 0, 1, 1 ) );
	vec3 gh = Gradient( i + ivec3( 1, 1, 1 ) );

	float va = dot( ga, w - vec3( 0, 0, 0 ) );
	float vb = dot( gb, w - vec3( 1, 0, 0 ) );
	float vc = dot( gc, w - vec3( 0, 1, 0 ) );
	float vd = dot( gd, w - vec3( 1, 1, 0 ) );
	float ve = dot( ge, w - vec3( 0, 0, 1 ) );
	float vf = dot( gf, w - vec3( 1, 0, 1 ) );
	float vg = dot( gg, w - vec3( 0, 1, 1 ) );
	float vh = dot( gh, w - vec3( 1, 1, 1 ) );

	float k1 = vb - va, k2 = vc - va, k3 = ve - va;
	float k4 = va - vb - vc + vd, k5 = va - vc - ve + vg, k6 = va - vb - ve + vf;
	float k7 = -va + vb + vc - vd + ve - vf - vg + vh;

	float value = va + u.x * k1 + u.y * k2 + u.z * k3 + u.x * u.y * k4 + u.y * u.z * k5 + u.z * u.x * k6 + u.x * u.y * u.z * k7;
	vec3  grad  = ga + u.x * ( gb - ga ) + u.y * ( gc - ga ) + u.z * ( ge - ga )
	           + u.x * u.y * ( ga - gb - gc + gd ) + u.y * u.z * ( ga - gc - ge + gg ) + u.z * u.x * ( ga - gb - ge + gf )
	           + u.x * u.y * u.z * ( -ga + gb + gc - gd + ge - gf - gg + gh )
	           + du * vec3( k1 + u.y * k4 + u.z * k6 + u.y * u.z * k7,
	                        k2 + u.z * k5 + u.x * k4 + u.z * u.x * k7,
	                        k3 + u.x * k6 + u.y * k5 + u.x * u.y * k7 );
	return vec4( value, grad );
}

// The gradient (d/dx, d/dy) of the potential, in lattice units.
//
// The potential is fBm: octave k has frequency 2^k and weight 4^-k, so its
// share of the GRADIENT is 2^-k -- the fine octaves add texture without
// turning the flow into fizz (with the usual 2^-k weights every octave's
// gradient would be equally strong). Detail's fraction fades the last octave
// in, so the slider is continuous. All octaves evolve at the same rate:
// faster small octaves read as shimmer, not as liquid.
//
// It is domain-warped once at the base frequency -- IQ's  f( p + h( p ) ) --
// which bends the straight-ish noise valleys into curls. The chain rule
// carries the warp's Jacobian into the gradient:
//   grad_x f( x + W q( x ) ) = ( I + W Jq )^T grad f.
vec2 PotentialGradient( vec2 x )
{
	const float W  = 0.6;
	vec4        q1 = NoiseD( vec3( x + vec2( 17.0, 3.0 ), Phase + 31.0 ) );
	vec4        q2 = NoiseD( vec3( x + vec2( 5.0, 41.0 ), Phase + 67.0 ) );
	vec2        xw = x + W * vec2( q1.x, q2.x );

	vec2  g    = vec2( 0.0 );
	float freq = 1.0;
	float amp  = 1.0;
	for( int k = 0; k < 5; ++k )
	{
		// Band limit: an octave whose cell is under ~4 field texels cannot be
		// carried by a field sampled every FieldSpacing px -- it only aliases
		// into a coarser wobble that is not in the noise at all. Fade it out
		// between 4 and 2 texels (continuous while Scale is dragged) and stop
		// evaluating it: at Scale 64 / Detail 5 that is the finest octave.
		float cellTexels = 2.0 * Scale / ( freq * FieldSpacing );// kCellsPerScale = 0.5
		float weight     = clamp( Detail - float( k ), 0.0, 1.0 ) * clamp( 0.5 * cellTexels - 1.0, 0.0, 1.0 );
		if( weight <= 0.0 )
			break;
		// The per-octave offsets decorrelate the octaves; integers keep the
		// lattice period intact.
		vec4 n = NoiseD( vec3( xw * freq + vec2( float( k ) * 13.0, float( k ) * 29.0 ), Phase + float( k ) * 7.0 ) );
		g += weight * amp * freq * n.yz;
		freq *= 2.0;
		amp *= 0.25;
	}
	return g + W * ( g.x * q1.yz + g.y * q2.yz );
}

// RMS of the gradient's share of each octave, summed in quadrature, so that
// adding Detail adds texture but not strength.
float GradientNorm()
{
	float s = 0.0;
	float g = 1.0;
	for( int k = 0; k < 5; ++k )
	{
		float weight = clamp( Detail - float( k ), 0.0, 1.0 );
		s += weight * weight * g * g;
		g *= 0.5;
	}
	return sqrt( max( s, 1e-6 ) );
}

// ---------------------------------------------------------------------------
// Luma: a cubic B-spline sample of one mip level (4 bilinear taps; Sigg &
// Hadwiger, GPU Gems 2 ch. 20). A bilinear sample's gradient is piecewise
// constant and would show as creases in the warped picture.
// ---------------------------------------------------------------------------
vec4 CubicWeights( float v )
{
	vec4  n = vec4( 1.0, 2.0, 3.0, 4.0 ) - v;
	vec4  s = n * n * n;
	float x = s.x;
	float y = s.y - 4.0 * s.x;
	float z = s.z - 4.0 * s.y + 6.0 * s.x;
	float w = 6.0 - x - y - z;
	return vec4( x, y, z, w ) * ( 1.0 / 6.0 );
}

float LumaAtLevel( vec2 q, int level )
{
	vec2 size = vec2( textureSize( LumaTexture, level ) );
	vec2 inv  = 1.0 / size;
	vec2 t    = q * size - 0.5;
	vec2 fxy  = fract( t );
	t -= fxy;
	vec4 xc = CubicWeights( fxy.x );
	vec4 yc = CubicWeights( fxy.y );
	vec4 c  = t.xxyy + vec2( -0.5, 1.5 ).xyxy;
	vec4 s  = vec4( xc.xz + xc.yw, yc.xz + yc.yw );
	vec4 o  = ( c + vec4( xc.yw, yc.yw ) / s ) * inv.xxyy;
	float s0 = textureLod( LumaTexture, o.xz, float( level ) ).r;
	float s1 = textureLod( LumaTexture, o.yz, float( level ) ).r;
	float s2 = textureLod( LumaTexture, o.xw, float( level ) ).r;
	float s3 = textureLod( LumaTexture, o.yw, float( level ) ).r;
	float sx = s.x / ( s.x + s.y );
	float sy = s.z / ( s.z + s.w );
	return mix( mix( s3, s2, sx ), mix( s1, s0, sx ), sy );
}

// Two levels blended by the fraction of LumaLod, so dragging Scale changes
// the smoothing continuously instead of in octave jumps.
float Luma( vec2 q )
{
	float lo = floor( LumaLod );
	float a  = LumaAtLevel( q, int( lo ) );
	float b  = LumaAtLevel( q, int( lo ) + 1 );
	return mix( a, b, LumaLod - lo );
}

void main()
{
	vec2 p = uv * PictureSize;// px, GL orientation (y up)
	vec2 g;                   // dimensionless gradient: ~1 is "full strength"

	if( Source == 1 )
	{
		// Central difference over a quarter of Scale. g = slope * Scale, so a
		// black-to-white ramp across Scale pixels gives |g| = 1.
		float h  = 0.25 * Scale;
		vec2  dx = vec2( h, 0.0 ) / PictureSize;
		vec2  dy = vec2( 0.0, h ) / PictureSize;
		g = vec2( Luma( uv + dx ) - Luma( uv - dx ), Luma( uv + dy ) - Luma( uv - dy ) ) / ( 2.0 * h ) * Scale;
	}
	else
	{
		// Lattice coordinates centred on the picture, so Scale zooms around
		// the middle. Subtracting the drift moves the pattern along Direction.
		vec2 x = ( p - 0.5 * PictureSize ) / Scale * kCellsPerScale - DriftOffset;
		g      = PotentialGradient( x );
		// Calibrated by tools/test_displace.cpp: with this factor the RMS
		// displacement is 0.4 * Amount, so the cap below (Amount) is reached
		// only by the occasional strong eddy, not clipped everywhere.
		g *= kNoiseGain / GradientNorm();
	}

	float c = cos( Angle );
	float s = sin( Angle );
	vec2  d = vec2( c * g.x - s * g.y, s * g.x + c * g.y ) * Amount;

	// Amount is the limit on the distance, in pixels, so the slider's number is
	// the worst case on screen whatever the source does. It is a SOFT limit:
	// linear up to half of Amount, then easing into Amount along a tanh. A hard
	// clamp made a pixel whose field swelled past the cap stop dead and start
	// again -- a kink in time that reads as sticking, not liquid (the test's
	// second-difference check caught it at exactly |d| = Amount). The tanh
	// knee is continuous through the second derivative.
	float len  = length( d );
	float knee = 0.5 * Amount;
	if( len > knee )
		d *= ( knee + ( Amount - knee ) * tanh( ( len - knee ) / ( Amount - knee ) ) ) / len;

	fragColor = vec4( d, 0.0, 1.0 );
}
