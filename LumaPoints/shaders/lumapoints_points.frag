// One point: a disc (or square, or soft Gaussian) of radius vRadius px, with a
// one-pixel anti-aliased rim. vOffset is this fragment's distance from the
// point's centre in output pixels, interpolated without perspective so the
// disc stays round on screen at any depth.
noperspective in vec2 vOffset;
flat in vec4 vColor;  // premultiplied
flat in float vRadius;// px, >= 0.5
flat in float vFade;  // min( diameter, 1 ): sub-pixel points fade instead of shimmering
uniform int Shape;    // 0 Round, 1 Square, 2 Soft

out vec4 fragColor;

void main()
{
	float coverage;
	if( Shape == 1 )
	{
		vec2 c   = clamp( vec2( vRadius + 0.5 ) - abs( vOffset ), 0.0, 1.0 );
		coverage = c.x * c.y;
	}
	else if( Shape == 2 )
	{
		// Gaussian with sigma = radius / 2: the same apparent size as a disc,
		// all rim. Sigma never below half a pixel, or it aliases to a dot.
		float sigma = max( vRadius * 0.5, 0.5 );
		coverage    = exp( -dot( vOffset, vOffset ) / ( 2.0 * sigma * sigma ) );
	}
	else
		coverage = clamp( vRadius + 0.5 - length( vOffset ), 0.0, 1.0 );

	coverage *= vFade;
	// The quad's corners lie outside the disc. With Blend = Solid they would
	// still write depth and punch square holes into the points behind.
	if( coverage <= 0.004 )
		discard;
	fragColor = vColor * coverage;
}
