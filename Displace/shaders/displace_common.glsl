// Shared by displace_flow.frag and displace_output.frag (prepended at InitGL,
// after the #version line): how a displaced coordinate is kept on the picture.
//
// A displaced lookup lands outside the picture all the time near the edges.
// Arena's input is a padded hardware texture, so anything past the picture is
// whatever the padding holds (black, garbage, another clip) -- it must never
// be sampled. Mirror folds the coordinate back into the picture, so liquid
// motion at the border looks like more of the same picture; Clamp holds the
// edge pixel, the classic smeared-edge look.
uniform int EdgeMode;   // 0 Mirror, 1 Clamp
uniform vec2 TexelSize; // 1 / picture size

vec2 KeepOnPicture( vec2 q )
{
	if( EdgeMode == 0 )
	{
		// Mirror-repeat. Written so a coordinate already inside [0, 1] comes
		// back bit-identical (mod( q, 2 ) == q there, and the branch is not
		// taken): Amount 0 must be an exact passthrough, and 1 - ( 1 - q ) is
		// not always q in float.
		q = mod( q, 2.0 );
		q.x = q.x > 1.0 ? 2.0 - q.x : q.x;
		q.y = q.y > 1.0 ? 2.0 - q.y : q.y;
	}
	// Both modes end clamped half a texel inside, so bilinear filtering can
	// never reach the row of padding beyond the last picture texel.
	return clamp( q, 0.5 * TexelSize, vec2( 1.0 ) - 0.5 * TexelSize );
}
