// Copies the host's input into our previous-frame buffer. The input may be a
// padded hardware texture, so it is read through MaxUV; the buffer is not.
uniform sampler2D InputTexture;
uniform vec2 MaxUV;

in vec2 uv;
out vec4 fragColor;

void main()
{
	fragColor = texture( InputTexture, uv * MaxUV );
}
