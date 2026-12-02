// Smear: one step of the feedback loop, into our own RGBA16F history.
//
//   warped  = input sampled at  p + field
//   carried = last history sampled at  p + field * AdvectGain - DriftStep
//   history = mix( warped, carried, Keep )
//
// "carried" is semi-Lagrangian advection: each frame the old picture is moved
// a little further along the same field that warps the input, so it streams
// away like ink in water, and Keep (from Smear, on the CPU) lets it fade back
// to the warped input. AdvectGain makes the average distance a smear travels
// before it fades equal to the field itself, so Amount keeps its meaning;
// DriftStep is the Drift current, in pixels this frame.
//
// Keep = 0 (Smear 0, or the first frame after a gap / resize) is exactly the
// plain warp, which is why turning Smear on and off never jumps.
uniform sampler2D InputTexture;  // padded: read through MaxUV
uniform sampler2D FieldTexture;  // px, quarter resolution
uniform sampler2D HistoryTexture;// our own float buffer, no padding
uniform vec2 MaxUV;
uniform float Keep;              // per-frame weight of the history, 0..1
uniform float AdvectGain;        // per-frame fraction of the field the history moves
uniform vec2 DriftStep;          // px the drift current moves the history this frame

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec2 d      = texture( FieldTexture, uv ).xy;
	vec4 warped = texture( InputTexture, KeepOnPicture( uv + d * TexelSize ) * MaxUV );
	if( Keep <= 0.0 )
	{
		fragColor = warped;
		return;
	}
	vec2 back    = uv + ( d * AdvectGain - DriftStep ) * TexelSize;
	vec4 carried = texture( HistoryTexture, KeepOnPicture( back ) );
	fragColor    = mix( warped, carried, Keep );
}
