// Mix 0: izhod je vhod bit za bitom. Isti vzorec kot prva vrstica
// lumaheat_output.frag (vhod je lahko podložena tekstura, beremo skozi MaxUV),
// a brez svetlosti, palete in šuma. Veja Mix 0 v izhodnem shaderju bi
// privzeto pot upočasnila za okoli 2 %, zato je kopija svoj program.
uniform sampler2D InputTexture;
uniform vec2 MaxUV;

in vec2 uv;
out vec4 fragColor;

void main()
{
	fragColor = texture( InputTexture, uv * MaxUV );
}
