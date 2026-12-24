#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// Oblike šip iz datoteke: SVG ali PNG (belo na črnem) -> polje razdalj za glass_geometry.frag.
// Brez OpenGL-a in brez stanja, zato teče na ozadni niti in se testira samostojno.
//
// Vsaka ločena oblika je svoja šipa: v SVG vsak element posebej (tudi če se dotikata), znotraj
// elementa pa še vsak nepovezan kos. Luknje ostanejo luknje. Barve niso pomembne; oblika, ki
// prekrije celo risalno površino, je ozadje in se preskoči, če je v datoteki še kaj drugega.
struct ShapeField
{
	int width = 0, height = 0;    // teksli, z robom kMargin na vsaki strani
	float artWidth = 0, artHeight = 0;// risalna površina v tekslih, natančno (ni nujno celo število)
	float bottom = 0;                 // koliko je spodnji rob risalne površine nad spodnjim robom teksture

	// Na teksel: razdalja do roba (enota = višina risalne površine, znotraj negativna) in številka
	// šipe (0 = med šipami, šipe od 1 naprej). Vrstica 0 je spodaj, kot v GL.
	std::vector< float > field;

	// Na šipo 8 števil: središče x, y, polovična širina, višina, polmer največjega včrtanega kroga, 3 x 0
	std::vector< float > boxes;
	int                  panes = 0;

	std::string error;// prazno = uspelo
	bool        limited = false;// datoteka ima več kosov kot kMaxPanes, odvečnih ni

	static constexpr int kMargin   = 3;
	static constexpr int kMaxPanes = 2000;
};

// stop: kliče se iz ozadne niti; ko postane true (efekt odstranjujejo), nalaganje takoj odneha
ShapeField LoadShapeFile( const std::string& path, const std::atomic< bool >* stop = nullptr );

// Čas spremembe in velikost datoteke; 0 = ni je. Za ponovno nalaganje, ko jo shraniš v Illustratorju.
std::uint64_t ShapeFileSignature( const std::string& path );
