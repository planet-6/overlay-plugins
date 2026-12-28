#include "Platform.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <dlfcn.h>
#include <memory>
#include <sys/stat.h>

namespace platform
{
std::string ModulePath()
{
	Dl_info info{};
	return dladdr( reinterpret_cast< const void* >( &ModulePath ), &info ) != 0 && info.dli_fname != nullptr ? info.dli_fname : std::string();
}

void KeepCodeLoaded()
{
	const std::string path = ModulePath();
	if( !path.empty() )
		dlopen( path.c_str(), RTLD_NOW | RTLD_NOLOAD );
}

std::uint64_t FileSignature( const std::string& path )
{
	struct stat s;
	if( path.empty() || stat( path.c_str(), &s ) != 0 )
		return 0;
	return static_cast< std::uint64_t >( s.st_mtimespec.tv_sec ) * 1000003u + static_cast< std::uint64_t >( s.st_mtimespec.tv_nsec ) + static_cast< std::uint64_t >( s.st_size ) * 31u + 1u;
}

bool ReadGreyPicture( const std::string& path, double maxPixels, const std::function< GreyCanvas( double, double ) >& fit, GreyCanvas& out, std::string& error )
{
	struct Release
	{
		void operator()( const void* p ) const { if( p ) CFRelease( p ); }
	};
	std::unique_ptr< const void, Release > url( CFURLCreateFromFileSystemRepresentation( nullptr, reinterpret_cast< const UInt8* >( path.data() ), static_cast< CFIndex >( path.size() ), false ) );
	std::unique_ptr< const void, Release > source( url ? CGImageSourceCreateWithURL( static_cast< CFURLRef >( url.get() ), nullptr ) : nullptr );
	std::unique_ptr< const void, Release > owner( source ? CGImageSourceCreateImageAtIndex( static_cast< CGImageSourceRef >( const_cast< void* >( source.get() ) ), 0, nullptr ) : nullptr );
	const CGImageRef                       image = static_cast< CGImageRef >( const_cast< void* >( owner.get() ) );
	if( image == nullptr )
	{
		error = "not a readable picture";
		return false;
	}
	// Do tu je prebrana samo glava, točke se razširijo šele ob risanju
	const double width = static_cast< double >( CGImageGetWidth( image ) ), height = static_cast< double >( CGImageGetHeight( image ) );
	if( width * height > maxPixels )
	{
		error = "the picture has more than 100 megapixels";
		return false;
	}
	out = fit( width, height );
	out.pixels.assign( static_cast< size_t >( out.width ) * out.height, 0 );
	CGColorSpaceRef space   = CGColorSpaceCreateDeviceGray();
	CGContextRef    context = CGBitmapContextCreate( out.pixels.data(), out.width, out.height, 8, out.width, space, kCGImageAlphaNone );
	CGColorSpaceRelease( space );
	if( context != nullptr )
	{
		CGContextSetInterpolationQuality( context, kCGInterpolationHigh );
		CGContextDrawImage( context, CGRectMake( 0, out.height - out.exactHeight, out.exactWidth, out.exactHeight ), image );
		CGContextRelease( context );
	}
	return true;
}
}// namespace platform
