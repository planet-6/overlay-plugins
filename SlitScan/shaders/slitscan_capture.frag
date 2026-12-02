// Capture pass: the input, as it is, into one layer of the history (drawn at
// the history's own Quality-scaled size). The input may be a padded hardware
// texture, so it is read through MaxUV; the layer is not padded, so the
// output pass samples it with plain 0..1 uv. No flip: the layer keeps the
// input's own orientation (Delayer's rule).
uniform sampler2D InputTexture;
uniform vec2 MaxUV;

in vec2 uv;
out vec4 fragColor;

void main()
{
	fragColor = texture( InputTexture, uv * MaxUV );
}
