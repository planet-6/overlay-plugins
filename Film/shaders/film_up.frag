// One step up the pyramid:
//
//   up_k = down_k + Spread * tent( up_k+1 )
//
// so up_0 = sum_k Spread^k * level_k, each coarser level a wider blur. Spread
// is per channel: rgb for the glow, a for the halation, so the two sizes are
// independent but share every pass. The 3x3 tent (1 2 1 / 2 4 2 / 1 2 1) on
// the coarser level hides its pixel grid when it is stretched to this size.
// The CPU divides the sum back by sum_k Spread^k (FilmMath).
uniform sampler2D DownTexture;  // this level, straight from the downsample
uniform sampler2D CoarseTexture;// the next coarser level, already summed
uniform vec2 CoarseTexel;       // 1 / coarser level size
uniform vec4 Spread;

in vec2 uv;
out vec4 fragColor;

void main()
{
	vec2 d    = CoarseTexel;
	vec4 tent = 4.0 * texture( CoarseTexture, uv )
	          + 2.0 * ( texture( CoarseTexture, uv + vec2( d.x, 0.0 ) ) + texture( CoarseTexture, uv - vec2( d.x, 0.0 ) )
	                  + texture( CoarseTexture, uv + vec2( 0.0, d.y ) ) + texture( CoarseTexture, uv - vec2( 0.0, d.y ) ) )
	          + texture( CoarseTexture, uv + vec2( d.x, d.y ) ) + texture( CoarseTexture, uv - vec2( d.x, d.y ) )
	          + texture( CoarseTexture, uv + vec2( d.x, -d.y ) ) + texture( CoarseTexture, uv + vec2( -d.x, d.y ) );
	fragColor = texture( DownTexture, uv ) + Spread * ( tent / 16.0 );
}
