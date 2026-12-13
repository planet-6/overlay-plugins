// Full-resolution picture -> half resolution, ONE pass for everything that
// needs the picture's highlights (it replaced a full-res trail pass and a
// separate prefilter; full-res RGBA16F traffic was the largest cost):
//
//   location 0  Trail      = max( Current, previous Trail * Keep )
//   location 1  Afterimage = max( Trail - Current, 0 ), kjer je Current svetli
//                 del te sličice (input * HighlightMask): kar sled pokaže čez
//                 to sličico, zato izhod bere eno teksturo
//   location 2  Pyramid  = level 0 of the glow / halation pyramid:
//                 rgb  the highlight colour (this frame, or the afterimage
//                      where it is still above Threshold), for the glow
//                 a    a scalar highlight strength for the halation: luma x
//                      mask^2, so halation starts later than the glow (only
//                      hot sources make it)
//
// Izhod posvetli z Afterimage: le kar sled pokaže čez to, kar ta sličica že
// kaže. Zato je mirna slika točno nespremenjena (tam je Trail enak Current,
// razlika je 0), polovična ločljivost pa se nikoli ne pokaže kot zamegljena
// kopija svetlih delov same slike: zmehča se (s škatlo 4x4) le sled, ki je
// tako ali tako zamaz gibanja.
//
// Four bilinear taps at +-1 picture texel around a 2x2 block centre: each tap
// averages 2x2 pixels, so this is a 4x4 box -- no shimmer when a thin bright
// line moves by one pixel. Tap coordinates are clamped to the picture first
// (Difference's edge-clamp trap: the host texture is padded). Outputs whose
// attachment is not bound (Trails off, or Glow and Halation off) are dropped
// by glDrawBuffers.
uniform sampler2D InputTexture;// padded: read through MaxUV
uniform sampler2D TrailTexture;// previous Trail, half resolution, float
uniform vec2 MaxUV;
uniform vec2 TexelSize;        // 1 / picture size
uniform int UseTrails;
uniform float Keep;            // per-frame trail multiplier, 0..1
uniform float Threshold;
uniform float Knee;

in vec2 uv;
layout( location = 0 ) out vec4 TrailOut;
layout( location = 1 ) out vec4 AfterimageOut;
layout( location = 2 ) out vec4 PyramidOut;

void Tap( vec2 p, inout vec4 bright, inout float halo )
{
	p          = clamp( p, TexelSize * 0.5, vec2( 1.0 ) - TexelSize * 0.5 );
	vec4  c    = texture( InputTexture, p * MaxUV );
	float mask = HighlightMask( c, Threshold, Knee );
	bright += c * mask;// premultiplied stays premultiplied
	halo += Luma( c.rgb ) * mask * mask;
}

void main()
{
	vec4  current = vec4( 0.0 );
	float halo    = 0.0;
	Tap( uv + vec2( -TexelSize.x, -TexelSize.y ), current, halo );
	Tap( uv + vec2( TexelSize.x, -TexelSize.y ), current, halo );
	Tap( uv + vec2( -TexelSize.x, TexelSize.y ), current, halo );
	Tap( uv + vec2( TexelSize.x, TexelSize.y ), current, halo );
	current *= 0.25;
	halo *= 0.25;

	vec4 trail = current;
	vec3 glow  = current.rgb;
	if( UseTrails != 0 )
	{
		trail = max( current, texture( TrailTexture, uv ) * Keep );
		// The afterimage glows too, but only while it is itself above
		// Threshold: a faded trail stops glowing before it stops showing.
		// Judged on the premultiplied luma (as if over opaque black): the
		// trail's alpha fades with its colour, so un-premultiplying would
		// keep a fading trail at full brightness and glowing to the end.
		float trailMask = smoothstep( Threshold - Knee, Threshold + Knee, Luma( trail.rgb ) );
		vec3  excess    = max( trail.rgb * trailMask - current.rgb, 0.0 );
		glow += excess;
		halo += Luma( excess ) * trailMask;
	}

	TrailOut = trail;
	// Razlika v float32, preden se zaokroži v half: prej sta bili zaokroženi
	// obe teksturi in odštete šele v izhodu. Razlika je do 1/255 na zelo
	// redkih kanalih (izmerjeno), izhod pa bere eno polločljivostno teksturo manj.
	AfterimageOut = max( trail - current, 0.0 );
	PyramidOut = vec4( glow, halo );
}
