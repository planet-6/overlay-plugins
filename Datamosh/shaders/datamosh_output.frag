// What the host sees: the mosh, blended with the untouched input by Mix. The
// history holds the mosh as a difference from this frame's input
// (datamosh_mosh.frag explains why), so the mosh is input + history, blended
// with the input by Mix. Both ends are premultiplied, so the blend stays
// valid. Mix 0 never reaches this shader with a mosh to blend (the plugin
// skips every other pass and binds the input twice) and returns the input
// texel exactly.
uniform sampler2D InputTexture;
uniform sampler2D HistoryTexture;
uniform vec2 MaxUV;
uniform float Mix;// 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec4 source = texture( InputTexture, uv * MaxUV );
	if( Mix <= 0.0 )
	{
		fragColor = source;
		return;
	}
	// The history is relative to the input as 8 bits hold it (Clip8 there).
	vec4 clean = floor( clamp( source, 0.0, 1.0 ) * 255.0 + 0.5 ) / 255.0;
	vec4 mosh  = clamp( clean + texture( HistoryTexture, uv ), 0.0, 1.0 );
	mosh.rgb  = min( mosh.rgb, vec3( mosh.a ) );
	fragColor = Mix >= 1.0 ? mosh : mix( source, mosh, Mix );
}
