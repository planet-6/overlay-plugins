// One step of the motion trail:
//
//   motion = clamp( ( |this frame - previous frame| - Threshold ) * Gain, 0, 1 )
//   trail  = max( motion, trail * Keep )
//
// per colour channel, in a float buffer. max() rather than a sum is the
// "max-blend feedback" of the TouchDesigner recipes: a pixel that keeps moving
// stays at full strength instead of piling up past white, and a pixel that
// stopped falls away smoothly. Keep is computed on the CPU (DiffMath) so the
// trail lasts Decay frames / seconds / beats whatever the frame rate.
//
// Softness averages the difference over a small disc before the threshold, so
// single-pixel shimmer (compression, sensor noise) cancels out while real
// movement, which is coherent over several pixels, survives.
uniform sampler2D InputTexture;   // this frame, padded: read through MaxUV
uniform sampler2D PreviousTexture;// last frame, our own buffer
uniform sampler2D TrailTexture;   // last trail, our own float buffer
uniform vec2 MaxUV;
uniform vec2 TexelSize;           // 1 / buffer size
uniform float Threshold;          // 0..0.5
uniform float Gain;               // 1..10
uniform float Softness;           // px
uniform float Keep;               // per-frame trail multiplier, 0..1

in vec2 uv;
layout( location = 0 ) out vec4 fragColor;  // the new trail
layout( location = 1 ) out vec4 previousOut;// this frame, kept as next frame's "previous"

vec3 DifferenceAt( vec2 p )
{
	// Clamp to the picture before reading either texture. The input is a
	// padded hardware texture: a Softness tap past the edge reads the padding
	// there, while our own buffer clamps to its last row -- so without this
	// every edge of the frame "moves" forever.
	p = clamp( p, TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 );
	vec3 now  = texture( InputTexture, p * MaxUV ).rgb;
	vec3 then = texture( PreviousTexture, p ).rgb;
	return abs( now - then );
}

void main()
{
	vec3 d = DifferenceAt( uv );
	if( Softness > 0.01 )
	{
		// 9 taps: centre, 4 at the radius, 4 diagonals at 0.7 of it.
		vec2 r = TexelSize * Softness;
		vec2 q = r * 0.7071;
		d = d * 0.2
		  + ( DifferenceAt( uv + vec2( r.x, 0.0 ) ) + DifferenceAt( uv - vec2( r.x, 0.0 ) )
		    + DifferenceAt( uv + vec2( 0.0, r.y ) ) + DifferenceAt( uv - vec2( 0.0, r.y ) ) ) * 0.1
		  + ( DifferenceAt( uv + q ) + DifferenceAt( uv - q )
		    + DifferenceAt( uv + vec2( q.x, -q.y ) ) + DifferenceAt( uv + vec2( -q.x, q.y ) ) ) * 0.1;
	}

	vec3 motion = clamp( ( d - vec3( Threshold ) ) * Gain, 0.0, 1.0 );
	// Decay 0 (Keep 0): sled * 0 je 0 in max( motion, 0 ) je motion, zato
	// prejšnje sledi (8 bajtov na piksel) sploh ne beremo. Isti rezultat.
	vec3 trail  = Keep > 0.0 ? texture( TrailTexture, uv ).rgb * Keep : vec3( 0.0 );
	fragColor   = vec4( max( motion, trail ), 1.0 );
	previousOut = texture( InputTexture, clamp( uv, TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 ) * MaxUV );
}
