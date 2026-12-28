#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#ifdef _WIN32
#include <filesystem>
#endif

// Vse, kar je na Macu in na Windowsu drugače (PlatformMac.cpp, PlatformWin.cpp). Ostala koda je skupna.
namespace platform
{
#ifdef _WIN32
// Pot iz Arene (UTF-8, sicer kodna stran sistema) v obliko, ki odpre tudi imena s šumniki
std::filesystem::path NativePath( const std::string& path );
#else
inline const std::string& NativePath( const std::string& path ) { return path; }
#endif

// Pot do datoteke, v kateri je ta koda; prazno = neznana
std::string ModulePath();

// Koda ostane naložena do konca gostitelja, tudi če ta plugin odstrani (nit, ki še čaka na disk)
void KeepCodeLoaded();

// Čas spremembe in velikost datoteke v enem številu; 0 = ni je
std::uint64_t FileSignature( const std::string& path );

// Sivo platno (0 črno do 255 belo, vrstica 0 zgoraj, prosojno je črno), v katero se slika prilega
struct GreyCanvas
{
	int                          width = 0, height = 0;          // točk
	double                       exactWidth = 0, exactHeight = 0;// slika na platnu, natančno
	std::vector< unsigned char > pixels;
};

// Prebere sliko. fit dobi njeno velikost, še preden se razširi v pomnilnik, in vrne platno (brez točk).
// Vrne false in razlog v error, če datoteka ni slika ali ima več kot maxPixels točk.
bool ReadGreyPicture( const std::string& path, double maxPixels, const std::function< GreyCanvas( double width, double height ) >& fit, GreyCanvas& out, std::string& error );
}// namespace platform
