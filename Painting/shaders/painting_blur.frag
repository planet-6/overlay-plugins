// Passes 3 and 4: separable Gaussian smoothing of the structure tensor, then
// (in the second, vertical pass, Finish = 1) its eigen-analysis into the flow
// field the Kuwahara and output passes read.
//
// Flow texture layout (RGBA16F):
//   xy  the stroke direction as a DOUBLED angle: ( cos 2t, sin 2t )
//   z   anisotropy A = ( l1 - l2 ) / ( l1 + l2 ), 0 = no direction, 1 = a clean edge
//   w   sqrt( l1 ), the smoothed gradient strength
//
// Why a doubled angle and not the tangent vector itself: an orientation has
// no sign -- t and -t are the same stroke. A tangent vector flips sign at
// some angle, and wherever two neighbouring texels hold t and -t, linear
// filtering (the output pass samples this texture between texels) averages
// them to zero. The doubled angle is continuous, so it filters cleanly.
//
// The tangent's doubled angle falls straight out of the tensor: the gradient's
// doubled angle is atan( 2F, E - G ), and the tangent is 90 degrees from it,
// i.e. 180 degrees in doubled-angle space: ( cos 2t, sin 2t ) = -( E - G, 2F ) / norm,
// and norm = sqrt( ( E - G )^2 + 4 F^2 ) = l1 - l2.
uniform sampler2D SourceTexture;
uniform vec2 Direction;// one work texel along the blur axis, in uv
uniform float Sigma;   // work px
uniform int Taps;      // half-width, PaintMath::BlurTaps
uniform int Finish;    // 1 = also do the eigen-analysis
uniform vec2 WorkSize; // work px, for the flat-area fallback angle

in vec2 uv;
out vec4 fragColor;

float Hash( vec2 p )
{
	p = fract( p * vec2( 0.1031, 0.1030 ) );
	p += dot( p, p.yx + 33.33 );
	return fract( ( p.x + p.y ) * p.x );
}

// Smooth value noise, for the direction strokes take where the picture has
// none (a flat colour). Without it every flat area would get one identical
// fallback direction and read as ruled lines.
float ValueNoise( vec2 p )
{
	vec2 i = floor( p );
	vec2 f = fract( p );
	f      = f * f * ( 3.0 - 2.0 * f );
	return mix( mix( Hash( i ), Hash( i + vec2( 1.0, 0.0 ) ), f.x ),
	            mix( Hash( i + vec2( 0.0, 1.0 ) ), Hash( i + vec2( 1.0, 1.0 ) ), f.x ), f.y );
}

void main()
{
	vec4  sum    = vec4( 0.0 );
	float weight = 0.0;
	float k      = Sigma > 0.0 ? 0.5 / ( Sigma * Sigma ) : 0.0;
	for( int i = -Taps; i <= Taps; ++i )
	{
		float w = exp( -float( i * i ) * k );
		sum += w * texture( SourceTexture, uv + float( i ) * Direction );
		weight += w;
	}
	vec4 tensor = sum / weight;
	if( Finish == 0 )
	{
		fragColor = tensor;
		return;
	}

	float E = tensor.x, G = tensor.y, F = tensor.z;
	float diff  = sqrt( ( E - G ) * ( E - G ) + 4.0 * F * F );// l1 - l2
	float l1    = 0.5 * ( E + G + diff );
	float trace = E + G;
	float A     = trace > 1e-8 ? diff / trace : 0.0;

	// Where the picture has no real direction -- a flat sky, a wall -- the
	// tensor is either ~0 or the direction of compression noise, which turns
	// strokes into swirls. So the measured direction is trusted only where
	// it is both strong and anisotropic (A of a real edge is ~0.9, of noise
	// 0.1-0.3 after smoothing); elsewhere strokes follow a gentle fallback
	// field: near-horizontal (+-50 degrees), turning slowly across the frame,
	// as a painter lays a sky. Defined in picture-relative uv, so it is the
	// same field at every Quality and resolution.
	vec2  cellUV     = uv * vec2( WorkSize.x / WorkSize.y, 1.0 ) * 6.0;// ~6 turns per picture height
	float realAngle  = ( ValueNoise( cellUV ) - 0.5 ) * 1.75;          // +-50 degrees
	vec2  fallback   = vec2( cos( 2.0 * realAngle ), sin( 2.0 * realAngle ) );// doubled, like the rest
	vec2  measured   = diff > 1e-10 ? -vec2( E - G, 2.0 * F ) / diff : fallback;
	float trust      = smoothstep( 0.0, 2e-5, diff ) * smoothstep( 0.15, 0.5, A );
	vec2  doubled    = normalize( mix( fallback, measured, trust ) + vec2( 1e-6, 0.0 ) );

	fragColor = vec4( doubled, A, sqrt( max( l1, 0.0 ) ) );
}
