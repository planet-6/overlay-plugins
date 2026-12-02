// One direction of a separable Gaussian, for Glow. Run twice at half
// resolution (across, then up), so 9 taps reach ~20 output px each way.
// (Copied from LumaLines' lumalines_blur.frag: the pack copies, never shares.)
uniform sampler2D Source;
uniform vec2 Step;// uv between taps

in vec2 uv;
out vec4 fragColor;

void main()
{
	// sigma = 2 taps
	const float w0 = 0.2042;
	const float w1 = 0.1802;
	const float w2 = 0.1238;
	const float w3 = 0.0663;
	const float w4 = 0.0276;
	vec4 c = texture( Source, uv ) * w0;
	c += ( texture( Source, uv + Step ) + texture( Source, uv - Step ) ) * w1;
	c += ( texture( Source, uv + Step * 2.0 ) + texture( Source, uv - Step * 2.0 ) ) * w2;
	c += ( texture( Source, uv + Step * 3.0 ) + texture( Source, uv - Step * 3.0 ) ) * w3;
	c += ( texture( Source, uv + Step * 4.0 ) + texture( Source, uv - Step * 4.0 ) ) * w4;
	fragColor = c;
}
