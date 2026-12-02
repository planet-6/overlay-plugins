// Coverage of a line of half-width HalfWidth at vEdge px from its centre: a
// one-pixel linear ramp at each edge, which is all the anti-aliasing a thin
// bright line on black needs. Below 1 px the line stays one pixel wide and
// gets fainter instead (Thin), because a sub-pixel ramp only shimmers.
noperspective in float vEdge;
in vec4 vColor;
uniform float HalfWidth;
uniform float Thin;// min( Thickness, 1 )

out vec4 fragColor;

void main()
{
	float coverage = clamp( HalfWidth + 0.5 - abs( vEdge ), 0.0, 1.0 ) * Thin;
	fragColor      = vColor * coverage;// premultiplied
}
