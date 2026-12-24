#pragma once
#include <cstdint>
#include <vector>

// Luč po oknih v taktu: ura v dobah, vzorci in svetlost vsake šipe. Brez OpenGL-a in brez stanja
// razen ure, zato se testira samostojno. Steklo se pri tem NE računa znova.

// Izbire parametra Chase. Seznam se samo podaljšuje.
enum ChasePattern : int
{
	CP_OFF = 0,
	CP_RUN,        // okno za oknom, od leve proti desni
	CP_PINGPONG,
	CP_RINGS,      // sredina, notranji par, zunanji par in nazaj
	CP_CENTRE_OUT, // iz sredine navzven in takoj spet od sredine
	CP_ODD_EVEN,
	CP_RANDOM,
	CP_STROBE,     // vsa okna na vsak korak
	CP_IMPACT,     // vsa okna na vsak četrti korak
	CP_WAVE,       // val po oknih, vsako okno ima svojo svetlost
	CP_WAVE_OUT,   // enako, iz sredine navzven
	CP_TWINKLE,    // vsako okno diha po svoje
	CP_BREATHE,    // vsa okna dihajo skupaj
	CP_SWEEP,      // svetel pas potuje čez steno     \ te tri računa glass.frag za vsak piksel,
	CP_FLOW,       // mehak val teče čez steno         } zato svetloba teče tudi znotraj okna
	CP_RIPPLE,     // krogi iz sredine                /
	CP_COUNT
};
constexpr bool ChasePerPixel( int pattern ) { return pattern >= CP_SWEEP; }

// Položaj v dobah od začetka. Šteje BPM in se ob vsakem premiku faze takta od gostitelja poravna z
// njo (sprememba tempa, resync). Skok premakne položaj, nikoli ne nadomešča zamujenih korakov.
class BeatClock
{
public:
	static constexpr double kBeatsPerBar = 4.0;
	double Advance( double seconds, float bpm, float barPhase );
	double Beats() const { return beats; }
	double Bpm() const { return tempo; }
	int    PhaseMoves() const { return moves; }// kolikokrat se je faza premaknila

private:
	double position  = 0.0;
	double beats     = 0.0;// enako, a brez drobnih korakov nazaj
	double tempo     = 120.0;
	float  lastPhase = -1.0f;
	int    moves     = 0;
};

// Vrstni red šip. rank: stolpec od leve (šipe ena nad drugo ga delijo), -1 = številka ni v rabi.
struct PaneOrder
{
	std::vector< int > rank;
	int                columns = 1;
	bool               nested  = false;// Portal: stolpci so že obroči, 0 je zunanji
};
constexpr int kMaxChaseColumns = 16;
constexpr int kChaseTableSize  = 2048;
PaneOrder     BuiltInOrder( int layout, float aspect );
PaneOrder     ShapeOrder( const std::vector< float >& boxes, int panes );// ShapeField::boxes

struct ChaseSettings
{
	int    pattern = CP_OFF;
	double fadeIn  = 0.0;// v korakih, 0 do 1; vrh je vedno na udarcu, prižiganje se začne prej
	double decay   = 1.0;// v korakih, 0 = okno sveti cel korak in ugasne naenkrat
	double waves   = 1.0;// koliko valov je hkrati na steni
	bool   reverse = false;
	double frame   = 0.0;// v korakih: ena sličica; polni sij traja vsaj dve, da ga izpuščena ne požre
};

// En udarec: d v korakih od vrha, whole = cela stena (brez pojemanja sveti le pol koraka)
double ChaseEnvelope( double d, const ChaseSettings& s, bool whole );
double WaveRise( const ChaseSettings& s );// delež vala, ki narašča
double WaveShape( double phase, double rise );// 0 do 1, vrh pri celi fazi
// step = položaj v korakih. out dobi za vsako številko šipe 0 do 1 (za prikaz, ne linearno)
void ChaseLevels( const PaneOrder& order, const ChaseSettings& s, double step, std::vector< float >& out );
