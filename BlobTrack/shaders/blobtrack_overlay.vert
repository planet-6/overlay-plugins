// Every mark of the overlay -- box edges, corner brackets, connection lines,
// rings, label glyphs, box fills -- is one instance of a 4-vertex strip. The
// CPU (BlobMath::BuildOverlay) writes 8 floats per instance; this shader turns
// them into the smallest quad that holds the mark:
//
//   segment: an oriented rectangle around p0-p1, widened by half the line
//            width + 1 px for the anti-aliased edge (macOS core profile has no
//            wide GL lines, so a line IS two triangles)
//   ring   : the square around the circle, same margin
//   glyph, fill: the rectangle itself, on whole pixels
//
// Coordinates are output pixels, y up.
layout( location = 0 ) in vec4 InstA;
layout( location = 1 ) in vec4 InstB;// half width, strength, kind, glyph code

uniform vec2 ViewportPx;

out vec2 vPos;
flat out vec4 vA;
flat out vec4 vB;

void main()
{
	int  kind   = int( InstB.z + 0.5 );
	vec2 corner = vec2( ( gl_VertexID & 1 ) != 0 ? 1.0 : -1.0, ( gl_VertexID & 2 ) != 0 ? 1.0 : -1.0 );
	float reach = max( InstB.x, 0.5 ) + 1.0;

	vec2 p;
	if( kind == 0 )
	{
		vec2  d   = InstA.zw - InstA.xy;
		float len = length( d );
		vec2  t   = len > 1e-4 ? d / len : vec2( 1.0, 0.0 );
		vec2  n   = vec2( -t.y, t.x );
		p         = ( InstA.xy + InstA.zw ) * 0.5 + t * corner.x * ( len * 0.5 + reach ) + n * corner.y * reach;
	}
	else if( kind == 1 )
		p = InstA.xy + corner * ( InstA.z + reach );
	else
		p = mix( InstA.xy, InstA.zw, corner * 0.5 + 0.5 );

	vPos        = p;
	vA          = InstA;
	vB          = InstB;
	gl_Position = vec4( p / ViewportPx * 2.0 - 1.0, 0.0, 1.0 );
}
