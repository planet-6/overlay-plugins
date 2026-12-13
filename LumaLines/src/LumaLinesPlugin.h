#pragma once
#include <FFGLSDK.h>

#include <vector>

// P6 Overlay Lines: the Rutt/Etra scan-processor look. The picture is redrawn as
// horizontal scan lines, each lifted up by the brightness under it, the whole
// raster seen tilted back in a slight perspective -- with the far lines hidden
// behind the near ridges, the way a plotted terrain reads.
//
// Real geometry, not a 2D shader trick: a vertex-ID mesh (no vertex data) of
// Lines rows x one vertex per two output pixels. A small "luma map" pass
// averages the input under every vertex first, so the vertex shader does one
// texelFetch per vertex. Lines are expanded into screen-space triangle quads
// (core profile has no wide GL lines), hidden-line removal is a depth-only
// "skirt" pass under each row, and an optional half-resolution Gaussian adds
// phosphor glow.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class LumaLinesPlugin : public CFFGLPlugin
{
public:
	LumaLinesPlugin();
	~LumaLinesPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// Testni kavelj za tools/test_lumalines.cpp: vse lokacije uniform,
	// shranjene ob InitGL (senclnik, ime, lokacija). V Areni se ne uporablja.
	struct UniformForTests
	{
		const char* shader;
		const char* name;
		GLint       location;
	};
	std::vector< UniformForTests > UniformLocationsForTests() const;
	// Testni kavelj: luma map vedno po splosni zanki (GeneralLoop = 1), da
	// test primerja razvite poti z njo; ter tekstura mape in njena velikost.
	bool   generalMapLoopForTests = false;
	GLuint LumaMapForTests() const { return lumaMap; }
	int    MapSamplesForTests() const { return mapSamples; }
	int    MapRowsForTests() const { return mapRows; }

#ifdef LUMALINES_PROFILE
	// Test-only GPU timing per pass (tools/run_tests.sh defines the macro; the
	// Release bundle never has it). Reading a query back stalls the CPU until
	// the GPU is done, which is fine in a test and unacceptable in Arena.
	enum ProfilePass
	{
		kProfileMap = 0,
		kProfileSkirts,
		kProfileLines,
		kProfileGlow,
		kProfileOutput,
		kProfilePassCount
	};
	bool   profilePasses                       = false;
	double passMs[ kProfilePassCount ]         = {};
	GLuint passQueries[ kProfilePassCount ]    = {};
	bool   passRan[ kProfilePassCount ]        = {};
#endif

private:
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	bool EnsureBuffers( int width, int height, int samples, int rows );
	void ReleaseBuffers();

	ffglex::FFGLShader     mapShader;   // input -> luma map
	ffglex::FFGLShader     linesShader; // the raster: skirts and lines
	ffglex::FFGLShader     blurShader;  // glow, one direction per pass
	ffglex::FFGLShader     outputShader;// lines + background + glow -> host
	ffglex::FFGLScreenQuad quad;

	// One FBO per target, attachments set once in EnsureBuffers. Re-attaching
	// textures to a single shared FBO every pass (Difference's pattern) makes
	// the driver revalidate the framebuffer four times a frame.
	GLuint mapFbo       = 0;
	GLuint linesFbo     = 0;
	// Isti linesTexture brez globinske priloge, za Hidden Lines = Show: tam se
	// globina ne uporablja, s prilogo pa bi jo gonilnik vsako sliko nalozil in
	// shranil (pri 4K 2 x 33 MB prenosa za nic).
	GLuint linesFboNoDepth = 0;
	GLuint glowFbo[ 2 ] = { 0, 0 };
	GLuint emptyVao     = 0;// core profile refuses glDrawArrays with no VAO bound, even with no attributes
	GLuint lumaMap      = 0;// samples x rows, RGBA16F
	GLuint linesTexture = 0;// viewport size, RGBA8 premultiplied
	GLuint depthBuffer  = 0;// viewport size, for hidden-line removal
	GLuint glow[ 2 ]    = { 0, 0 };// half size ping-pong
	int    bufferWidth = 0, bufferHeight = 0;
	int    mapSamples = 0, mapRows = 0;

	// Uniform locations, looked up once at InitGL. FFGLShader::Set calls
	// glGetUniformLocation on every call -- 37 string lookups a frame for
	// nothing. Indices are the U_* enums in LumaLinesPlugin.cpp.
	static constexpr int kMapUniforms    = 10;
	static constexpr int kLinesUniforms  = 18;
	static constexpr int kBlurUniforms   = 2;
	static constexpr int kOutputUniforms = 8;
	GLint mapLoc[ kMapUniforms ]       = {};
	GLint linesLoc[ kLinesUniforms ]   = {};
	GLint blurLoc[ kBlurUniforms ]     = {};
	GLint outputLoc[ kOutputUniforms ] = {};

	// -- Parameters, in real units --
	float lines       = 100.0f;// rows; a slider, rounded where used
	float heightPct   = 10.0f; // % of frame height a white pixel lifts
	float thickness   = 1.5f;  // px
	float tilt        = 30.0f; // degrees
	float rotate      = 0.0f;  // degrees
	float zoom        = 100.0f;// %
	float smoothing   = 2.0f;  // px along the line
	bool  invert      = false;
	int   hiddenLines = 0;     // Hide / Show
	int   colorMode   = 0;     // White / Source / Luma / Tint
	float tintH = 0.36f, tintS = 0.75f, tintB = 1.0f, tintA = 1.0f;// phosphor green
	float glowAmount  = 30.0f; // %
	int   background  = 0;     // Black / Clip / Transparent
	float clipLevel   = 30.0f; // %
	float mix         = 100.0f;// %

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;
};
