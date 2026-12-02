// Brightness, downsampled by Factor (4 or 2) with a smooth kernel: 4 x 4 taps
// Factor / 2 texels apart, weighted 1 3 3 1 in each axis. At Factor 4 each
// tap sits on the corner of four source texels (bilinear = their average), so
// one output texel is a tent-weighted 8 x 8 average; at Factor 2 the taps sit
// on texel centres and it is the classic [1 3 3 1] 2x downsample. A plain box
// was tried first: fine detail (a 4 px texture) aliased into patterns that did
// not move with the picture, and sub-pixel matching was off by 1-3 px.
//
// Run three times per frame, building the motion search's pyramid: input ->
// 1/4 (FromInput = 1, read through MaxUV because Arena's input is a padded
// hardware texture), 1/4 -> 1/8 and 1/8 -> 1/16 (our own R16F textures).
// Matching at full resolution would cost 16x the taps and be no better at the
// block sizes a datamosh uses.
uniform sampler2D SourceTexture;
uniform vec2 SourceSize;// the source picture in its own texels (input: picture px)
uniform vec2 MaxUV;     // texture coordinate of the picture's far corner
uniform int FromInput;  // 1: RGBA input -> luma; 0: already luma (R)
uniform float Factor;   // 4 or 2

out vec4 fragColor;

float Tap( vec2 texel )
{
	// Clamp half a texel inside the picture: a tap past the edge would read
	// Arena's padding, and the edge blocks would "move" forever.
	texel = clamp( texel, vec2( 0.5 ), SourceSize - vec2( 0.5 ) );
	vec4 c = texture( SourceTexture, texel / SourceSize * MaxUV );
	// Premultiplied input: a transparent pixel is dark, which is what it shows.
	return FromInput == 1 ? dot( c.rgb, vec3( 0.2126, 0.7152, 0.0722 ) ) : c.r;
}

void main()
{
	vec2        centre    = ( floor( gl_FragCoord.xy ) + 0.5 ) * Factor;
	const float weight[ 4 ] = float[ 4 ]( 1.0, 3.0, 3.0, 1.0 );
	float       l         = 0.0;
	for( int y = 0; y < 4; ++y )
		for( int x = 0; x < 4; ++x )
			l += weight[ x ] * weight[ y ] * Tap( centre + vec2( float( x ) - 1.5, float( y ) - 1.5 ) * ( Factor * 0.5 ) );
	fragColor = vec4( l / 64.0, 0.0, 0.0, 1.0 );
}
