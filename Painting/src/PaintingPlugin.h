#pragma once
#include <FFGLSDK.h>

#include <string>
#include <utility>
#include <vector>

// P6 Overlay Paint: the clip as a live oil painting -- flat brush strokes that lie
// along the edges of the picture and keep those edges hard.
//
// An anisotropic Kuwahara filter (Kyprianidis, Kang & Doellner 2009) with
// polynomial sector weights (Kyprianidis et al. 2010, as in Acerola's
// implementation), fed by a smoothed structure tensor, then a full-resolution
// finishing pass: edge-aware upsample, bristle streaks along the stroke
// direction, canvas weave, dark contour accents, saturation, Mix.
//
// Passes (all into our own RGBA16F targets, except the last):
//   1 prep      input -> work resolution (Quality: Full / Half / Quarter)
//   2 coarse    2x box-downsampled copies of prep, only as many as a large
//               Radius needs (the Kuwahara pass's taps read them)
//   3 tensor    Sobel structure tensor, at the FLOW resolution (half of work)
//   4 blur H    Gaussian, horizontal
//   5 blur V    Gaussian, vertical + eigen-analysis -> flow (direction, anisotropy)
//   6 kuwahara  8-sector anisotropic Kuwahara along the flow, work resolution
//   7 output    into the host's FBO at full resolution
//
// No animation and no time parameter: the brush and canvas textures are fixed
// in picture space. Reads nothing off disk except its own shaders and knows
// nothing about slices, so it works on a clip, a layer, a group or the
// composition.
class PaintingPlugin : public CFFGLPlugin
{
public:
	PaintingPlugin();
	~PaintingPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// Test hooks for tools/test_painting.cpp: the flow texture (to check the
	// orientation the tensor pass measured), the sizes, and how many times the
	// buffers were (re)built. Never used in Arena.
	GLuint FlowTextureForTests() const { return flow.texture; }
	int    FlowWidthForTests() const { return flow.width; }
	int    FlowHeightForTests() const { return flow.height; }
	int    WorkWidthForTests() const { return prep.width; }
	int    WorkHeightForTests() const { return prep.height; }
	int    AllocationsForTests() const { return allocations; }
	// Testni kavelj: vse lokacije uniform, ki so jih programi do zdaj poiskali
	// in shranili (Program::Location polni predpomnilnik ob prvi rabi imena).
	struct UniformForTests
	{
		const char* program;
		const char* name;
		GLint       location;
	};
	std::vector< UniformForTests > UniformLocationsForTests() const;

#ifdef PAINTING_PROFILE
	// GPU milliseconds of each pass of the last frame (prep, coarse, tensor,
	// blur H, blur V + flow, kuwahara, output). Compiled into the test build
	// only, and only measured while profilePasses is set: reading the queries
	// back stalls the pipeline, and GL_TIME_ELAPSED queries cannot nest inside
	// the harness's own whole-frame query. (GL_TIMESTAMP would avoid both, but
	// Apple's GL returns 0 for it.)
	static constexpr int kPasses = 7;
	bool                 profilePasses = false;
	double               passMs[ kPasses ] = {};
#endif

private:
	// A texture with its own FBO, attached once when it is made. Re-attaching
	// one shared FBO before every pass made the driver re-validate the
	// framebuffer five times a frame.
	struct Target
	{
		GLuint texture = 0;
		GLuint fbo     = 0;
		int    width   = 0;
		int    height  = 0;
	};

	// FFGLShader::Set looks every uniform up by name (glGetUniformLocation) on
	// every call; this caches the location per name. The names are string
	// literals, so the cache is keyed by pointer and never grows past the
	// number of uniforms in the shader.
	class Program
	{
	public:
		bool   Compile( const std::string& vert, const std::string& frag );
		void   Free();
		GLuint Id() const { return shader.GetGLID(); }
		void   Set( const char* name, int value );
		void   Set( const char* name, float value );
		void   Set( const char* name, float v1, float v2 );
		const std::vector< std::pair< const char*, GLint > >& CacheForTests() const { return cache; }

	private:
		GLint                                        Location( const char* name );
		ffglex::FFGLShader                           shader;
		std::vector< std::pair< const char*, GLint > > cache;
	};

	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	bool EnsureBuffers( int width, int height, int divisor );
	void ReleaseBuffers();
	static Target MakeTarget( int width, int height );
	static void   ReleaseTarget( Target& target );
	void Draw( const Target& target );// binds its FBO and viewport, draws the quad
	void Stamp( int index );// PAINTING_PROFILE only; a no-op otherwise

	Program                prepProgram;    // input -> work resolution (and the Mix 0 copy)
	Program                downProgram;    // 2x box downsample
	Program                tensorProgram;  // structure tensor
	Program                blurProgram;    // Gaussian (+ eigen-analysis on the second pass)
	Program                kuwaharaProgram;// the strokes
	Program                outputProgram;  // upsample + finish, into the host's FBO
	ffglex::FFGLScreenQuad quad;

	// RGBA16F throughout: the tensor's products are tiny (gx^2 of a soft
	// edge) and would round to 0 in 8 bits, and the doubled-angle flow field
	// is signed.
	static constexpr int kMaxCoarse = 3;// coarse[ i ] is prep / 2^( i + 1 ); = paintmath::kMaxSourceLevel
	Target prep, coarse[ kMaxCoarse ], tensor, blur, flow, paint;
	GLuint noiseTexture  = 0;// 256 x 256 RG8 static noise for the brush, made once at InitGL
	int    pictureWidth  = 0, pictureHeight = 0;// what the buffers were sized for
	int    bufferDivisor = 0;
	int    allocations   = 0;

	// -- Parameters, in real units --
	float radius     = 10.0f; // output px, 2..32
	float stretch    = 1.0f;  // 0..3, 1 = Kyprianidis' alpha = 1
	float sharpness  = 8.0f;  // q, 1..16
	float hardness   = 8.0f;  // 1..32
	float brush      = 40.0f; // %
	float canvas     = 15.0f; // %
	float edges      = 30.0f; // %
	float saturation = 115.0f;// %, 100 = unchanged
	int   quality    = 2;     // Full / Half / Quarter; Quarter by default (see CLAUDE.md, Performance)
	float mix        = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;

#ifdef PAINTING_PROFILE
	GLuint passQueries[ kPasses ] = {};
#endif
};
