// What the host sees: the warped input (Smear off) or the smear history
// (Smear on), blended with the untouched input by Mix.
//
// Textures are premultiplied and every path only moves and averages whole
// premultiplied texels, so colour and alpha travel together: a cut-out shape
// wobbles as a shape, with no fringe.
uniform sampler2D InputTexture;  // padded: read through MaxUV
uniform sampler2D FieldTexture;  // px, quarter resolution
uniform sampler2D HistoryTexture;// our own float buffer
uniform vec2 MaxUV;
uniform int UseHistory;          // 1 when Smear is on
uniform float Mix;               // 0..1

in vec2 uv;
out vec4 fragColor;

void main()
{
	if( Mix <= 0.0 )
	{
		// Exactly the input, not "mix by 0": a host that parks Mix at 0 to
		// bypass gets its own pixels back. The plugin's bypass (Amount 0, no
		// smear) draws through here too.
		fragColor = texture( InputTexture, uv * MaxUV );
		return;
	}

	vec4 result;
	if( UseHistory == 1 )
	{
		result = texture( HistoryTexture, uv );
	}
	else
	{
		vec2 d = texture( FieldTexture, uv ).xy;
		result = texture( InputTexture, KeepOnPicture( uv + d * TexelSize ) * MaxUV );
	}
	// The untouched input is only read when it is mixed in: at Mix 100 (the
	// default) that saves a full-frame texture read.
	fragColor = Mix >= 1.0 ? result : mix( texture( InputTexture, uv * MaxUV ), result, Mix );
}
