// Kar je za celo vrsto stekla enako. Bereta oba shaderja: glass_geometry.frag (oblika, izračuna se
// samo ob spremembi nastavitev) in glass.frag (vsako sličico).
uniform int   Glass;
uniform float Frost;       // 0 do 1, doda motnost kateremukoli steklu

struct GlassType
{
	float bevel;    // širina posnetega roba
	float depth;    // kako močno rob premakne sliko
	float sigma;    // motnost: polmer zameglitve
	float scatter;  // delež mehke svetlobe v telesu
	float rainbow;  // barvni razklon
	float mirror;   // moč odseva
	float gloss;    // mehkost odseva: ukrivljena površina z ostrim odsevom bi risala tanke črte
	vec3  tint;
};

const GlassType kTypes[ 10 ] = GlassType[ 10 ](
	GlassType( 0.060, 0.100, 0.0,    0.07, 0.35, 1.0, 0.0,  vec3( 0.95, 0.99, 0.97 ) ), // Clear
	GlassType( 0.070, 0.090, 0.0,    0.07, 1.60, 1.0, 0.0,  vec3( 1.0 ) ),              // Prism
	GlassType( 0.050, 0.075, 0.0,    0.07, 0.35, 1.0, 0.07, vec3( 1.0 ) ),              // Wide Ribs
	GlassType( 0.030, 0.075, 0.0,    0.07, 0.35, 1.0, 0.07, vec3( 1.0 ) ),              // Fine Ribs
	GlassType( 0.030, 0.075, 0.0,    0.07, 0.35, 1.0, 0.22, vec3( 1.0 ) ),              // Cross Ribs
	GlassType( 0.050, 0.075, 0.0,    0.07, 0.35, 1.7, 0.30, vec3( 1.0 ) ),              // Water
	GlassType( 0.050, 0.075, 0.0022, 0.07, 0.35, 1.2, 0.12, vec3( 1.0 ) ),              // Glass Block
	GlassType( 0.050, 0.075, 0.0095, 0.16, 0.35, 1.0, 0.0,  vec3( 1.0 ) ),              // Soft Frost
	GlassType( 0.050, 0.075, 0.042,  0.25, 0.35, 1.0, 0.0,  vec3( 1.0 ) ),              // Heavy Frost
	GlassType( 0.055, 0.090, 0.0,    0.04, 0.35, 1.9, 0.0,  vec3( 0.30, 0.31, 0.35 ) )  // Smoked
);

GlassType CurrentGlass()
{
	GlassType g = kTypes[ clamp( Glass, 0, 9 ) ];
	g.sigma += Frost * Frost * 0.06;
	g.scatter = min( g.scatter + Frost * 0.15, 0.45 );
	return g;
}
