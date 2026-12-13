#pragma once
#include <FFGLSDK.h>

#include <functional>
#include <string>

// P6 Overlay Sort: pixel sorting, Kim Asendorf style.
//
// Each row or column (or line at any Angle) is cut into spans: runs of pixels
// whose Mask By channel lies inside the Low..High band, at most Length long.
// Inside every span the pixels are sorted by the Sort By key, so bright parts
// are pulled into streaks. Two modes:
//
//   Sort        -- the exact sort, recomputed every frame from the current
//                  picture (a merge sort on a span-aware composite key, no state).
//   Progressive -- odd-even transposition sort, a few phases per frame: the
//                  streaks grow over Settle (frames / seconds / beats) and the
//                  sorted order is carried from frame to frame.
//
// Reads nothing off disk except its own shaders and knows nothing about
// slices, so it works on a clip, a layer, a group or the composition.
class PixelSortPlugin : public CFFGLPlugin
{
public:
	PixelSortPlugin();
	~PixelSortPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof: FF_FAIL from any setter makes the
	// SDK delete the instance before InitGL ever runs, with nothing logged.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// Test hooks for tools/test_pixelsort.cpp. Never used in Arena.
	void SetClockForTests( std::function< double() > clock );
	long long PhasesForTests() const { return totalPhases; }  // odd-even phases run so far
	int       PhasesLastFrameForTests() const { return phasesLastFrame; }
	int       AllocationsForTests() const { return allocations; }
	bool        ParamVisibleForTests( unsigned int index );
	std::string ParamLabelForTests( unsigned int index );
	// Testni kavelj: lokacija uniforme (indeks imena v kUniformNames), ki jo je
	// program shranil ob InitGL. Programi po vrsti: 0 key, 1 walls, 2 init,
	// 3 merge, 4 reseed, 5 step, 6 output, 7 copy. -2 za neveljaven indeks.
	static constexpr int kProgramsForTests = 8;
	GLint                UniformLocationForTests( int program, int uniform ) const;
	static const char*   UniformNameForTests( int uniform );// nullptr za indeksom zadnje

	static constexpr int kPasses = 7;// pass groups, for PIXELSORT_PROFILE

#ifdef PIXELSORT_PROFILE
	// GPU milliseconds of each pass group of the last frame (key, walls,
	// init, merges, reseed, steps, output). Test build only, and only while
	// profilePasses is set: reading the queries back stalls the pipeline, and
	// GL_TIME_ELAPSED queries cannot nest inside the harness's own frame query.
	bool                 profilePasses     = false;
	double               passMs[ kPasses ] = {};
#endif

	static constexpr int kMaxPhasesPerFrame = 32;// see CLAUDE.md, Performance
	static constexpr int kPhasesPerPass     = 8; // pixelsort_step.frag's window allows up to 8

private:
	// A texture with its own FBO, attached once when it is made. One shared
	// FBO re-attached before every pass makes the driver re-validate it.
	struct Target
	{
		GLuint texture = 0;
		GLuint fbo     = 0;
	};
	enum Uniform
	{
		U_PICTURE_SIZE,
		U_WORK_CENTER,
		U_DIR,
		U_ACROSS,
		U_WORK_WIDTH,
		U_WORK_HEIGHT,
		U_CELL_LENGTH,
		U_RANDOMNESS,
		U_LOW,
		U_HIGH,
		U_MASK_BY,
		U_SORT_BY,
		U_REVERSE,
		U_JITTER,
		U_RESET,
		U_PARITY,
		U_PHASES,
		U_RUN_LENGTH,
		U_FINAL,
		U_FEATHER,
		U_MIX,
		U_COUNT
	};

	// FFGLShader::Set( name ) calls glGetUniformLocation on every call; every
	// location is looked up once, at Compile, instead.
	class Program
	{
	public:
		bool   Compile( const std::string& vert, const std::string& frag );
		void   Free();
		GLuint Id() const { return shader.GetGLID(); }
		GLint  Location( Uniform u ) const { return location[ u ]; }// za testni kavelj
		void   Sampler( const char* name, int unit );// only at InitGL
		void   Set( Uniform u, int value ) const { glUniform1i( location[ u ], value ); }
		void   Set( Uniform u, float value ) const { glUniform1f( location[ u ], value ); }
		void   Set( Uniform u, float a, float b ) const { glUniform2f( location[ u ], a, b ); }

	private:
		ffglex::FFGLShader shader;
		GLint              location[ U_COUNT ] = {};
	};

	void   AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void   UpdateSettleDisplay();
	double NowSeconds() const;

	bool       EnsureBuffers( int width, int height );
	void       ReleaseBuffers();
	Target     MakeTarget( int width, GLint internalFormat, GLenum format, GLenum type );
	void       Draw( GLuint fbo, int width );// binds the FBO and a work-sized viewport, draws the quad
	int        ExactSort( int cell );
	void       Stamp( int pass );// PIXELSORT_PROFILE only: pass group `pass` starts (kPasses = frame end)

	Program keyProgram;   // input -> packed keys
	Program wallsProgram; // keys -> wall bitmask
	Program initProgram;  // runs of 8 sorted (Sort)
	Program mergeProgram; // one merge pass (Sort)
	Program reseedProgram;// last frame's permutation -> this frame (Progressive)
	Program stepProgram;  // up to 8 odd-even phases (Progressive)
	Program outputProgram;// into the host's FBO
	Program copyProgram;  // Mix 0
	ffglex::FFGLScreenQuad quad;

	// Four pixels of a line per texel, sized for the largest work space any
	// Angle needs (texWidth x texHeight texels; walls: one texel per 32).
	// keys: RGBA16F. packed[]: RGBA32UI, the merge sort's ping-pong and
	// Progressive's state (formats in pixelsort_common.glsl).
	Target     keys, walls, packed[ 2 ];
	int        stateCurrent  = 0;// which packed[] holds Progressive's state
	int        pictureWidth  = 0, pictureHeight = 0;
	int        texWidth      = 0, texHeight = 0, wallWidth = 0;
	int        workGroupsNow = 1, workHeight = 1;// this frame's work space: texels per line, lines
	int        allocations   = 0;

	// Progressive bookkeeping, render thread only.
	bool      needReset       = true;
	int       lastMode        = -1;
	double    lastSeconds     = -1.0;
	double    phaseCarry      = 0.0;
	long long totalPhases     = 0;
	int       phaseParity     = 0;// odd-even parity of the next phase, 0 after a reset
	int       phasesLastFrame = 0;

	std::function< double() > testClock;

	// -- Parameters, in real units --
	float low        = 0.30f;  // band on the Mask By channel
	float high       = 1.0f;
	int   maskBy     = 0;      // Luma / Hue / Saturation
	int   sortBy     = 0;      // Luma / Hue / Saturation
	float angle      = 90.0f;  // degrees, clockwise on screen from right; 90 = down
	bool  reverse    = false;
	float length     = 256.0f; // px, the cell length
	float randomness = 50.0f;  // %
	float feather    = 0.0f;   // px
	int   mode       = 0;      // Sort / Progressive
	float settle     = 2.0f;   // in `unitIndex` units
	int   unitIndex  = 1;      // Frames / Seconds / Beats
	float mix        = 100.0f; // %

#ifdef PIXELSORT_PROFILE
	GLuint passQueries[ kPasses ] = {};
	int    openPass               = -1;
	int    begun                  = 0;// bit per pass group begun this frame
#endif

	int  instanceId         = 0;
	bool loggedProcessEntry = false;
	bool loggedFirstRender  = false;
};
