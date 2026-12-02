// The Motion boost's heat: Difference's trail, on the blurred luminance.
//
//   moved = clamp( ( |luma now - luma before| - Threshold ) * Gain, 0, 1 )
//   heat  = max( moved, heat * Keep )
//
// max() rather than a sum is the "max-blend feedback" of the TouchDesigner
// frame-difference recipes: a part that keeps moving stays at full heat
// instead of piling up, and one that stopped cools smoothly. Keep comes from
// the CPU (HeatMath::DecayFactor) so the cooling takes Heat Decay frames /
// seconds / beats at any frame rate. Working on the blurred luminance means
// the blur already did Difference's Softness job: single-pixel shimmer is
// averaged away before it can count as movement.
uniform sampler2D LumaTexture;        // this frame, ( luma * a, a )
uniform sampler2D PreviousLumaTexture;// last frame, same layout
uniform sampler2D TrailTexture;       // last heat, R16F
uniform float Threshold;
uniform float Gain;
uniform float Keep;

in vec2 uv;
out vec4 fragColor;

float Luma( vec2 la )
{
	return la.y > 1e-4 ? la.x / la.y : 0.0;
}

void main()
{
	float now    = Luma( texture( LumaTexture, uv ).rg );
	float before = Luma( texture( PreviousLumaTexture, uv ).rg );
	float moved  = clamp( ( abs( now - before ) - Threshold ) * Gain, 0.0, 1.0 );
	float heat   = texture( TrailTexture, uv ).r * Keep;
	fragColor    = vec4( max( moved, heat ), 0.0, 0.0, 1.0 );
}
