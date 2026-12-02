// Shared by every Film fragment shader; FilmPlugin prepends it after the
// #version line (one file on disk, so the highlight definition cannot drift
// between the trail, the glow and the output pass).

// Rec. 709 luma: what "bright" means for Threshold and for the grain response.
float Luma( vec3 c )
{
	return dot( c, vec3( 0.2126, 0.7152, 0.0722 ) );
}

// How much of a pixel counts as highlight, 0..1, judged on its straight
// (un-premultiplied) colour so a half-transparent white edge is still white.
// Soft knee of +-Knee around Threshold, so animating Threshold never pops.
float HighlightMask( vec4 premultiplied, float threshold, float knee )
{
	vec3 straight = premultiplied.rgb / max( premultiplied.a, 1e-4 );
	return smoothstep( threshold - knee, threshold + knee, Luma( straight ) );
}
