// Izhodni prehod: poleg položaja izračuna še barvo prostora, enkrat za celo sliko namesto na piksel.
// Povprečje slike osvetli prostor: odsevi dobijo malo barve videa in pri črnem videu ugasnejo,
// zato gre stena ob fade-outu res v črno.
layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;

uniform sampler2D BlurTexture;
uniform float BlurLevels;

out vec2 uv;
flat out vec3 roomColour;

void main()
{
	gl_Position = vPosition;
	uv = vUV;
	vec3 avg = vec3( 0 );
	for( int y = 0; y < 4; ++y )
		for( int x = 0; x < 8; ++x )
			avg += textureLod( BlurTexture, vec2( ( float( x ) + 0.5 ) / 8.0, ( float( y ) + 0.5 ) / 4.0 ), BlurLevels - 1.0 ).rgb;
	avg /= 32.0;
	float lum = dot( avg, vec3( 0.2126, 0.7152, 0.0722 ) );
	roomColour = mix( vec3( 1 ), avg / max( lum, 1e-4 ), 0.45 ) * clamp( sqrt( lum ) * 2.2, 0.0, 1.0 );
}
