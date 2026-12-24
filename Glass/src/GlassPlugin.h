#pragma once
#include <FFGLSDK.h>

#include "Chase.h"
#include "ShapeFile.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// Vrstni red na plošči = indeks: postavitev, videz stekla, na dnu zložljiva skupina Chase. Od prve
// izdaje se seznam samo podaljšuje, tudi izbire. Arena vrednosti shrani po imenu, zato imen ne spreminjaj.
enum GlassParam : unsigned int
{
	PT_GLASS = 0,
	PT_LAYOUT,
	PT_SHAPE_FILE,// besedilo, njegovo mesto med vrednostmi je prazno
	PT_WIDTH,
	PT_HEIGHT,
	PT_BETWEEN,
	PT_REFRACTION,
	PT_SIZE,
	PT_FROST,
	PT_RAINBOW,
	PT_EDGES,
	PT_REFLECTIONS,
	PT_DRIFT,
	PT_DARKEN,

	PT_CHASE,
	PT_STEP,
	PT_FADE_IN,
	PT_DECAY,
	PT_WAVE_SIZE,
	PT_REVERSE,
	PT_AMOUNT,
	PT_OFF_LEVEL,
	PT_FLASH,
	PT_COUNT
};

// P6 Overlay Glass: steklo nad poljubnim videom.
//
// V Areni ga daš v PRAZEN clip slot na zgornji plasti (Effect Clip). Takrat dobi sestavljeno
// sliko vseh plasti pod sabo in jo izriše, kot da teče za steklom: lom, rebra, motnost,
// posneti robovi in odsevi. Deluje tudi na skupini, plasti ali kompoziciji.
//
// Trije prehodi:
//   oblika stekla (glass_geometry.frag)  samo ob spremembi nastavitev ali velikosti slike
//   piramida zameglitve (glass_down.frag) in izris (glass.frag)  vsako sličico
// Z diska bere samo svoje shaderje, o slice-ih ne ve nič.
class GlassPlugin : public CFFGLPlugin
{
public:
	GlassPlugin();
	~GlassPlugin() override;

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	// Nikoli ne vrnejo FF_FAIL: SDK bi instanco tiho izbrisal še pred InitGL.
	FFResult SetFloatParameter( unsigned int index, float value ) override;
	float    GetFloatParameter( unsigned int index ) override;
	FFResult SetTextParameter( unsigned int index, const char* value ) override;
	char*    GetTextParameter( unsigned int index ) override;
	void     SetBeatInfo( float newBpm, float newBarPhase ) override;

	// Samo za teste: čas poganjamo ročno.
	void SetClockForTests( std::function< double() > clock ) { testClock = std::move( clock ); }

	// Samo za teste: kolikokrat se je oblika izračunala.
	int GeometryRuns() const { return geometryRuns; }

	int ShapePanes() const { return shapePanes; }

private:
	void   AddPercent( unsigned int index, const char* name, float hi );
	void   UpdateVisibility( bool raiseEvent );
	double NowSeconds() const;
	bool   EnsureBuffers( int width, int height );
	void   UpdateGeometry( const float* v );
	void   ReleaseBuffers();

	ffglex::FFGLShader     downShader;
	ffglex::FFGLShader     geometryShader;
	ffglex::FFGLShader     glassShader;
	ffglex::FFGLScreenQuad quad;
	GLint                  downUniforms[ 3 ]      = {};
	GLint                  geometryUniforms[ 13 ]  = {};
	GLint                  glassUniforms[ 21 ]    = {};

	GLuint fbo         = 0;
	GLuint blurTexture = 0;// RGBA16F, stopnja 0 je pol slike, zadnja ima krajšo stranico vsaj 4 px
	int    blurLevels  = 0;
	int    bufferWidth = 0, bufferHeight = 0;

	// Shranjena oblika stekla (glej glass_geometry.frag) in nastavitve, za katere velja
	static constexpr int kGeometryTextures = 4;
	static constexpr int kGeometryKeys     = 9;
	GLuint               geometryFbo       = 0;
	GLuint               geometry[ kGeometryTextures ] = {};
	float                geometryKey[ kGeometryKeys ]  = {};
	bool                 geometryValid     = false;
	int                  nextStrip         = 0;// naslednji pas končne kakovosti
	bool                 mirrorTwoLayers   = false, mirrorAllocated = false;

	// ---- Postavitev iz datoteke ----
	// Nalaga jo ozadna nit (nekaj desetink sekunde bi sicer zataknilo sliko); enkrat na sekundo
	// tudi pogleda, ali je datoteka na disku nova. Izrisna nit samo prevzame gotovo polje.
	void                          ShapeWorker();
	void                          TakeShape();
	std::thread                   shapeThread;
	std::mutex                    shapeMutex;// varuje naslednjih pet
	std::condition_variable       shapeWake;
	std::string                   shapePath;
	bool                          shapeRequested = false;
	bool                          shapeQuit      = false;
	std::unique_ptr< ShapeField > shapeReady;
	// Samo izrisna nit
	GLuint shapeTexture = 0, shapeBoxes = 0;
	float  shapeSize[ 4 ] = {};
	float  shapeBottom    = 0.0f;
	int    shapePanes     = 0;
	int    shapeSerial    = 0;// nova oblika = nov izris geometrije

	// ---- Luč po oknih, vse na izrisni niti ----
	struct ChaseFrame
	{
		int   mode     = 0;// 0 izklopljeno, 1 po oknih, 2 pas, 3 val, 4 krogi
		float phase    = 0.0f, waves = 1.0f, rise = 0.5f, front = 1.0f, back = 1.0f;
	};
	ChaseFrame           UpdateChase( const float* v, double seconds );
	BeatClock            clock;
	PaneOrder            order;
	PaneOrder            shapeOrder;
	int                  orderLayout = -1, orderSerial = -1;
	float                orderAspect = 0.0f;
	std::vector< float > levels, uploadedLevels;
	GLuint               levelTexture = 0;
	int                  lastPattern  = CP_OFF;
	double               lastLength   = 0.0;
	double               originBeats  = 0.0;// tu je vzorec začel pri prvem oknu
	std::atomic< bool >  beatInfoSeen{ false };
	double               chaseSeconds = 0.0;// za en sam zapis o taktu v dnevnik
	double               loggedBeats  = 0.0;
	int                  chaseFrames = 0, phaseMoves = 0;
	bool                 loggedClock  = false;

	std::function< double() > testClock;
	double                    lastSeconds = -1.0;
	double                    lightPhase  = 0.0;

	// Vrednosti v enotah plošče (izbire kot indeksi, drsniki v odstotkih)
	float values[ PT_COUNT ];

	int  geometryRuns      = 0;
	bool loggedFirstRender = false;
};
