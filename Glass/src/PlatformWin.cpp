#include "Platform.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <wincodec.h>
#include <wrl/client.h>

namespace platform
{
namespace
{
std::wstring Widen( const std::string& text, UINT codePage, DWORD flags )
{
	const int    length = static_cast< int >( text.size() );
	const int    count  = length > 0 ? MultiByteToWideChar( codePage, flags, text.data(), length, nullptr, 0 ) : 0;
	std::wstring wide( static_cast< size_t >( count > 0 ? count : 0 ), L'\0' );
	if( count > 0 )
		MultiByteToWideChar( codePage, flags, text.data(), length, &wide[ 0 ], count );
	return wide;
}

HMODULE ThisModule( DWORD flags )
{
	HMODULE module = nullptr;
	GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | flags, reinterpret_cast< LPCWSTR >( &ThisModule ), &module );
	return module;
}

// COM za čas branja; nit gostitelja ga ima lahko že po svoje, kar nas ne moti
struct Com
{
	const HRESULT result = CoInitializeEx( nullptr, COINIT_MULTITHREADED );
	~Com()
	{
		if( SUCCEEDED( result ) )
			CoUninitialize();
	}
};
}// namespace

std::filesystem::path NativePath( const std::string& path )
{
	const std::wstring utf8 = Widen( path, CP_UTF8, MB_ERR_INVALID_CHARS );
	if( !utf8.empty() && GetFileAttributesW( utf8.c_str() ) != INVALID_FILE_ATTRIBUTES )
		return utf8;
	const std::wstring local = Widen( path, CP_ACP, 0 );
	if( !local.empty() && GetFileAttributesW( local.c_str() ) != INVALID_FILE_ATTRIBUTES )
		return local;
	return utf8.empty() ? local : utf8;
}

std::string ModulePath()
{
	wchar_t     wide[ 1024 ];
	const DWORD length = GetModuleFileNameW( ThisModule( GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT ), wide, 1024 );
	if( length == 0 || length >= 1024 )
		return std::string();
	char      text[ 4096 ];
	const int count = WideCharToMultiByte( CP_UTF8, 0, wide, static_cast< int >( length ), text, sizeof( text ), nullptr, nullptr );
	return std::string( text, static_cast< size_t >( count > 0 ? count : 0 ) );
}

void KeepCodeLoaded()
{
	ThisModule( GET_MODULE_HANDLE_EX_FLAG_PIN );
}

std::uint64_t FileSignature( const std::string& path )
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if( path.empty() || !GetFileAttributesExW( NativePath( path ).c_str(), GetFileExInfoStandard, &data ) )
		return 0;
	const std::uint64_t time = static_cast< std::uint64_t >( data.ftLastWriteTime.dwHighDateTime ) << 32 | data.ftLastWriteTime.dwLowDateTime;
	const std::uint64_t size = static_cast< std::uint64_t >( data.nFileSizeHigh ) << 32 | data.nFileSizeLow;
	return time * 1000003u + size * 31u + 1u;
}

bool ReadGreyPicture( const std::string& path, double maxPixels, const std::function< GreyCanvas( double, double ) >& fit, GreyCanvas& out, std::string& error )
{
	using Microsoft::WRL::ComPtr;
	const Com                       com;// prvi, da se sprosti zadnji
	ComPtr< IWICImagingFactory >    factory;
	ComPtr< IWICBitmapDecoder >     decoder;
	ComPtr< IWICBitmapFrameDecode > frame;
	UINT                            width = 0, height = 0;
	if( FAILED( CoCreateInstance( CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS( &factory ) ) ) )
	{
		error = "Windows cannot read pictures";
		return false;
	}
	if( FAILED( factory->CreateDecoderFromFilename( NativePath( path ).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder ) ) ||
	    FAILED( decoder->GetFrame( 0, &frame ) ) || FAILED( frame->GetSize( &width, &height ) ) || width == 0 || height == 0 )
	{
		error = "not a readable picture";
		return false;
	}
	// Do tu je prebrana samo glava, točke se berejo šele v CopyPixels
	if( static_cast< double >( width ) * height > maxPixels )
	{
		error = "the picture has more than 100 megapixels";
		return false;
	}
	out = fit( width, height );
	// Barve so pomnožene s prosojnostjo, zato je prosojno črno
	ComPtr< IWICFormatConverter > colour;
	ComPtr< IWICBitmapScaler >    scaled;
	std::vector< unsigned char >  bgra( static_cast< size_t >( out.width ) * out.height * 4, 0 );
	if( FAILED( factory->CreateFormatConverter( &colour ) ) ||
	    FAILED( colour->Initialize( frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom ) ) ||
	    FAILED( factory->CreateBitmapScaler( &scaled ) ) ||
	    FAILED( scaled->Initialize( colour.Get(), static_cast< UINT >( out.width ), static_cast< UINT >( out.height ), WICBitmapInterpolationModeFant ) ) ||
	    FAILED( scaled->CopyPixels( nullptr, static_cast< UINT >( out.width ) * 4, static_cast< UINT >( bgra.size() ), bgra.data() ) ) )
	{
		error = "not a readable picture";
		return false;
	}
	out.pixels.resize( bgra.size() / 4 );
	for( size_t i = 0; i < out.pixels.size(); ++i )
		out.pixels[ i ] = static_cast< unsigned char >( ( bgra[ i * 4 ] * 19 + bgra[ i * 4 + 1 ] * 183 + bgra[ i * 4 + 2 ] * 54 + 128 ) >> 8 );
	return true;
}
}// namespace platform
