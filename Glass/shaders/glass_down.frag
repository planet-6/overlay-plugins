// Prva stopnja piramide zameglitve: pol manjša slika s 13 odvzemi (Jimenez, 2014), ki pri
// premikanju ne utripa kot navadno povprečje 2x2. Manjše stopnje iz nje naredi glGenerateMipmap
// (en ukaz namesto prehoda na stopnjo). Vhod (gamma) pretvori v približno linearno svetlobo
// (kvadrat), da se svetle luči v motnem steklu razlijejo kot prava svetloba in ne posivijo.
uniform sampler2D Source;
uniform vec2  MaxUV;     // del teksture s sliko (vhod iz Arene ima lahko prazen rob)
uniform vec2  SrcTexel;  // 1 / velikost izvorne slike v pikslih

in vec2 uv;
out vec4 fragColor;

vec3 S( vec2 o )
{
	vec2 q = clamp( uv + o * SrcTexel, SrcTexel * 0.5, 1.0 - SrcTexel * 0.5 ) * MaxUV;
	vec3 c = textureLod( Source, q, 0.0 ).rgb;
	return c * c;
}

void main()
{
	vec3 a = S( vec2( -2, 2 ) ), b = S( vec2( 0, 2 ) ), c = S( vec2( 2, 2 ) );
	vec3 d = S( vec2( -2, 0 ) ), e = S( vec2( 0, 0 ) ), f = S( vec2( 2, 0 ) );
	vec3 g = S( vec2( -2, -2 ) ), h = S( vec2( 0, -2 ) ), i = S( vec2( 2, -2 ) );
	vec3 j = S( vec2( -1, 1 ) ), k = S( vec2( 1, 1 ) ), l = S( vec2( -1, -1 ) ), m = S( vec2( 1, -1 ) );
	vec3 r = e * 0.125 + ( a + c + g + i ) * 0.03125 + ( b + d + f + h ) * 0.0625 + ( j + k + l + m ) * 0.125;
	fragColor = vec4( r, 1.0 );
}
