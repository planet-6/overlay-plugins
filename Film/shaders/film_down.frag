// One step down the pyramid (Bjorge's "dual filter", SIGGRAPH 2015): the
// centre tap averages the 2x2 source texels under this pixel, the four
// diagonal taps reach one source texel further. Weights 4:1:1:1:1 / 8. Cheap
// (five fetches) and smooth enough that the summed pyramid shows no blocks.
uniform sampler2D SourceTexture;// the finer level, our own texture (CLAMP_TO_EDGE)
uniform vec2 SourceTexel;       // 1 / finer level size

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec2 d = SourceTexel;
	fragColor = ( 4.0 * texture( SourceTexture, uv )
	            + texture( SourceTexture, uv + vec2( -d.x, -d.y ) )
	            + texture( SourceTexture, uv + vec2( d.x, -d.y ) )
	            + texture( SourceTexture, uv + vec2( -d.x, d.y ) )
	            + texture( SourceTexture, uv + vec2( d.x, d.y ) ) ) * 0.125;
}
