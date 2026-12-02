// The cloud, with no vertex data at all: one instance per point
// (gl_InstanceID picks the grid cell), four vertices per instance
// (gl_VertexID picks the corner of a GL_TRIANGLE_STRIP quad). Changing Density
// is therefore a uniform and an instance count, never a buffer rebuild on the
// host's parameter thread.
//
// Each point is a camera-facing quad expanded in SCREEN space around its
// projected centre, not a GL_POINTS sprite: gl_PointSize is capped by the
// driver (and the cap differs between GPUs), and a quad lets the fragment
// shader draw an exact anti-aliased disc from a pixel offset.
uniform sampler2D PointMap;// Cols x Rows, average premultiplied colour per cell
uniform int Cols;
uniform int Rows;
uniform int ColumnsMajor;  // draw order, far points first (PointMath::FarFirst)
uniform int FlipX;
uniform int FlipY;
uniform float Depth;       // Depth / 100: a white point comes this fraction of the frame height forward
uniform vec2 TiltCS;       // cos, sin of the (orbited) tilt
uniform vec2 YawCS;        // cos, sin of the (orbited) rotate
uniform float Aspect;      // viewport width / height
uniform float Focal;       // 1 / tan( fov / 2 ) = camera distance
uniform float NearW;       // points nearer than this are dropped
uniform vec2 DepthRange;   // w mapped to depth -1..1 (Blend = Solid)
uniform float Zoom;
uniform vec2 ViewportPx;
uniform float PointSize;   // px at the picture's plane, Zoom 100
uniform float SizeByLuma;  // 0..1
uniform float Threshold;   // 0..1: drive below this drops the point
uniform float Jitter;      // 0..1 of the grid spacing
uniform int Invert;
uniform int ColorMode;     // 0 Source, 1 White, 2 Tint, 3 Luma
uniform vec4 Tint;         // premultiplied
uniform int Shape;         // 0 Round, 1 Square, 2 Soft

noperspective out vec2 vOffset;
flat out vec4 vColor;
flat out float vRadius;
flat out float vFade;

const vec3 kLuma = vec3( 0.2126, 0.7152, 0.0722 );// Rec. 709

// A fixed pseudo-random offset per point (Dave Hoskins' "hash without sine",
// MIT licence, shadertoy.com/view/4djSRW): the same every frame, so Jitter
// breaks up the grid without making it crawl.
vec3 Hash32( vec2 p )
{
	vec3 p3 = fract( vec3( p.xyx ) * vec3( 0.1031, 0.1030, 0.0973 ) );
	p3 += dot( p3, p3.yxz + 33.33 );
	return fract( ( p3.xxy + p3.yzz ) * p3.zyx );
}

void Drop()
{
	// All four corners on one point outside the clip volume: a zero-area quad
	// the rasteriser throws away before any fragment runs.
	gl_Position = vec4( 2.0, 2.0, 2.0, 1.0 );
	vOffset     = vec2( 0.0 );
	vColor      = vec4( 0.0 );
	vRadius     = 0.5;
	vFade       = 0.0;
}

void main()
{
	int minor = ColumnsMajor == 1 ? Rows : Cols;
	int a     = gl_InstanceID / minor;
	int b     = gl_InstanceID - a * minor;
	int col   = ColumnsMajor == 1 ? a : b;
	int row   = ColumnsMajor == 1 ? b : a;
	if( FlipX == 1 )
		col = Cols - 1 - col;
	if( FlipY == 1 )
		row = Rows - 1 - row;

	vec4  m     = texelFetch( PointMap, ivec2( col, row ), 0 );
	float luma  = dot( m.rgb, kLuma );
	// Inverted against the alpha, not against 1: a transparent part of the
	// clip has neither luma nor darkness and stays dropped either way.
	float drive = Invert == 1 ? max( m.a - luma, 0.0 ) : luma;
	if( m.a < 1.0 / 255.0 || drive < Threshold )
	{
		Drop();
		return;
	}

	// ---- Place the point: CPU twin is pointmath::Project() ----
	float u = ( float( col ) + 0.5 ) / float( Cols );
	float v = ( float( row ) + 0.5 ) / float( Rows );
	float x = ( u - 0.5 ) * 2.0 * Aspect;
	float y = ( v - 0.5 ) * 2.0;
	float z = drive * Depth * 2.0;
	if( Jitter > 0.0 )
	{
		vec3  h       = Hash32( vec2( float( col ), float( row ) ) ) - 0.5;
		float spacing = 2.0 / float( Rows );
		x += h.x * Jitter * spacing;
		y += h.y * Jitter * spacing;
		// Twice as much along depth: a scanner's noise is mostly in range.
		z += h.z * Jitter * spacing * 2.0;
	}

	float x1 = x * YawCS.x + z * YawCS.y;
	float z1 = -x * YawCS.y + z * YawCS.x;
	float y2 = y * TiltCS.x + z1 * TiltCS.y;
	float z2 = -y * TiltCS.y + z1 * TiltCS.x;

	float w = Focal - z2;
	if( w < NearW )
	{
		Drop();
		return;
	}

	// ---- Size: px at the plane, times perspective and zoom ----
	float diameter = PointSize * ( 1.0 + ( sqrt( drive ) - 1.0 ) * SizeByLuma ) * Focal / w * Zoom;
	float radius   = max( diameter, 1.0 ) * 0.5;
	// A Soft point's Gaussian runs out to twice its radius.
	float reach = ( Shape == 2 ? 2.0 * radius : radius ) + 1.0;

	int  k      = gl_VertexID;// strip: (-1,-1) (1,-1) (-1,1) (1,1)
	vec2 corner = vec2( ( k & 1 ) == 0 ? -1.0 : 1.0, k < 2 ? -1.0 : 1.0 );

	vec2 centre = vec2( x1 * Focal / Aspect * Zoom, y2 * Focal * Zoom ) / w;// NDC
	vec2 ndc    = centre + corner * reach / ( 0.5 * ViewportPx );
	// Linear depth in w: every corner of a quad shares its w, so there is no
	// perspective-correct interpolation to get wrong.
	float depth = clamp( ( w - DepthRange.x ) / ( DepthRange.y - DepthRange.x ), 0.0, 1.0 ) * 2.0 - 1.0;
	gl_Position = vec4( ndc * w, depth * w, w );

	vOffset = corner * reach;
	vRadius = radius;
	vFade   = min( diameter, 1.0 );

	if( ColorMode == 1 )
		vColor = vec4( 1.0 );
	else if( ColorMode == 2 )
		vColor = Tint;
	else if( ColorMode == 3 )
		vColor = vec4( vec3( luma ), luma );// white at the picture's brightness
	else
		vColor = m;// the clip's own (premultiplied) colour
}
