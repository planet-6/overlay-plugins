#include "Chase.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace
{
constexpr double kPi = 3.14159265358979323846;

std::uint32_t Hash( std::uint64_t v )
{
	v = ( v ^ ( v >> 30 ) ) * 0xbf58476d1ce4e5b9ull;
	v = ( v ^ ( v >> 27 ) ) * 0x94d049bb133111ebull;
	return static_cast< std::uint32_t >( ( v ^ ( v >> 31 ) ) >> 16 );
}
std::int64_t Mod( std::int64_t a, std::int64_t n ) { return ( a % n + n ) % n; }
double       Fract( double v ) { return v - std::floor( v ); }

// Naključno: šipe premešamo in jih po vrsti prižigamo, da pride vsaka enako pogosto na vrsto
std::vector< int > Shuffled( int count, std::int64_t block )
{
	std::vector< int > list( static_cast< size_t >( count ) );
	std::iota( list.begin(), list.end(), 0 );
	for( int i = count - 1; i > 0; --i )
		std::swap( list[ i ], list[ Hash( static_cast< std::uint64_t >( block ) * 8191u + static_cast< std::uint64_t >( i ) + 77u ) % static_cast< std::uint32_t >( i + 1 ) ] );
	return list;
}

int RingOf( const PaneOrder& order, int rank )
{
	if( order.nested )
		return order.columns - 1 - rank;
	return static_cast< int >( std::fabs( rank - ( order.columns - 1 ) * 0.5 ) );
}
int RingCount( const PaneOrder& order ) { return order.nested ? order.columns : ( order.columns + 1 ) / 2; }
}// namespace

double BeatClock::Advance( double seconds, float bpm, float barPhase )
{
	if( std::isfinite( bpm ) && bpm > 0.0f )
		tempo = std::min( std::max( static_cast< double >( bpm ), 1.0 ), 999.0 );
	position += std::max( seconds, 0.0 ) * tempo / 60.0;
	// Fazo, ki se ne premakne (gostitelj je ne pošilja, jo pošilja redkeje od sličic ali jo je
	// ustavil), preskočimo: BPM teče naprej
	if( std::isfinite( barPhase ) )
	{
		if( lastPhase >= 0.0f && std::fabs( barPhase - lastPhase ) > 1e-6f )
		{
			++moves;
			// Najbližji položaj z dano fazo: pokrije konec takta, spremembo tempa in resync
			const double off = barPhase * kBeatsPerBar - position;
			position += off - kBeatsPerBar * std::floor( off / kBeatsPerBar + 0.5 );
		}
		lastPhase = barPhase;
	}
	// Drobec nazaj (BPM je med dvema fazama prehitel) raje počaka na mestu, da luč ne zatrepeta
	if( position >= beats || beats - position > 0.1 )
		beats = position;
	return beats;
}

PaneOrder BuiltInOrder( int layout, float aspect )
{
	PaneOrder o;
	auto      row = [ &o ]( int n ) {
		o.columns = n;
		o.rank.resize( static_cast< size_t >( n ) );
		std::iota( o.rank.begin(), o.rank.end(), 0 );
	};
	switch( layout )
	{
	case 1: row( 5 ); break;
	case 2: row( 8 ); break;
	case 3:// spredaj tri, zadaj štiri: izmenično od leve
		o.columns = 7;
		o.rank    = { 1, 3, 5, 0, 2, 4, 6 };
		break;
	case 4: row( 15 ); break;
	case 5: row( 6 ); break;
	case 6:// sedem plošč in leča pred srednjo
		row( 7 );
		o.rank.push_back( 3 );
		break;
	case 7:
		row( 6 );
		o.nested = true;
		break;
	case 8:// celice iz ShardsAt: številka = stolpec * 8 + vrstica
	{
		o.columns = std::min( std::max( static_cast< int >( aspect / 0.52f + 3.7f ) - 2, 1 ), kMaxChaseColumns );
		o.rank.assign( 64 * 8, -1 );
		for( int x = 2; x <= std::min( static_cast< int >( aspect / 0.52f + 3.7f ) + 1, 63 ); ++x )
			for( int y = 0; y < 5; ++y )
				o.rank[ static_cast< size_t >( x * 8 + y ) ] = std::min( std::max( x - 3, 0 ), o.columns - 1 );
		break;
	}
	case 9:// štiri vrste po tri pasove, številka = vrsta * 8 + pas
		o.columns = 3;
		o.rank.assign( 32, -1 );
		for( int r = 0; r < 4; ++r )
			for( int i = 0; i < 3; ++i )
				o.rank[ static_cast< size_t >( r * 8 + i ) ] = i;
		break;
	case 10: row( 6 ); break;
	case 11: row( 5 ); break;
	default: row( 1 ); break;
	}
	return o;
}

PaneOrder ShapeOrder( const std::vector< float >& boxes, int panes )
{
	PaneOrder o;
	o.rank.assign( static_cast< size_t >( panes ) + 1, -1 );
	if( panes <= 0 )
		return BuiltInOrder( 0, 1.0f );
	std::vector< int > list( static_cast< size_t >( panes ) );
	std::iota( list.begin(), list.end(), 1 );
	auto x = [ &boxes ]( int id ) { return boxes[ static_cast< size_t >( id ) * 8 ]; };
	std::stable_sort( list.begin(), list.end(), [ &x ]( int a, int b ) { return x( a ) < x( b ); } );
	// Šipe ena nad drugo so isti stolpec: središči sta bliže od polovice povprečne polovične širine
	double half = 0.0;
	for( int id : list )
		half += boxes[ static_cast< size_t >( id ) * 8 + 2 ];
	half *= 0.5 / panes;
	int   column = 0;
	float start  = x( list[ 0 ] );
	for( int id : list )
	{
		if( x( id ) - start > half )
		{
			++column;
			start = x( id );
		}
		o.rank[ static_cast< size_t >( id ) ] = column;
	}
	o.columns = column + 1;
	if( o.columns > kMaxChaseColumns )
	{
		for( int id : list )
		{
			int& r = o.rank[ static_cast< size_t >( id ) ];
			r      = r * kMaxChaseColumns / o.columns;
		}
		o.columns = kMaxChaseColumns;
	}
	return o;
}

double ChaseEnvelope( double d, const ChaseSettings& s, bool whole )
{
	if( d < 0.0 )
	{
		if( s.fadeIn <= 0.0 || d <= -s.fadeIn )
			return 0.0;
		const double u = 1.0 + d / s.fadeIn;
		return u * u * ( 3.0 - 2.0 * u );
	}
	// Blisk cele stene mora pred naslednjim ugasniti, sicer hiter strobe ne utripa: polni sij vzame
	// največ tretjino koraka (pri počasni sliki eno sličico), pojemanje pri Decay 100 pa se konča s korakom
	const double least = whole ? std::max( std::min( 2.0 * s.frame, 0.35 ), std::min( 1.1 * s.frame, 0.55 ) ) : 2.0 * s.frame;
	const double hold  = std::max( ( whole ? 0.5 : 1.0 ) * std::max( 0.0, 1.0 - s.decay ), least );
	if( d < hold )
		return 1.0;
	const double fall = whole ? s.decay * ( 1.0 - hold ) : s.decay;
	const double u    = fall > 0.0 ? ( d - hold ) / fall : 1.0;
	return u < 1.0 ? std::pow( 1.0 - u, 1.5 ) : 0.0;
}

double WaveRise( const ChaseSettings& s )
{
	const double sum = s.fadeIn + s.decay;
	return sum > 0.0 ? 0.25 + 0.5 * s.fadeIn / sum : 0.5;
}

double WaveShape( double phase, double rise )
{
	const double f = Fract( phase );
	return f < 1.0 - rise ? 0.5 + 0.5 * std::cos( kPi * f / ( 1.0 - rise ) ) : 0.5 - 0.5 * std::cos( kPi * ( f - 1.0 + rise ) / rise );
}

void ChaseLevels( const PaneOrder& order, const ChaseSettings& s, double step, std::vector< float >& out )
{
	const size_t count = order.rank.size();
	out.assign( count, 0.0f );
	if( s.pattern <= CP_OFF || ChasePerPixel( s.pattern ) || s.pattern >= CP_COUNT )
		return;
	const int n = order.columns, rings = RingCount( order );

	if( s.pattern == CP_WAVE || s.pattern == CP_WAVE_OUT || s.pattern == CP_TWINKLE || s.pattern == CP_BREATHE )
	{
		const double rise = WaveRise( s );
		for( size_t i = 0; i < count; ++i )
		{
			if( order.rank[ i ] < 0 )
				continue;
			double late = 0.0;// koliko vala pride okno za prvim
			if( s.pattern == CP_WAVE )
				late = ( s.reverse ? n - 1 - order.rank[ i ] : order.rank[ i ] ) * s.waves / n;
			else if( s.pattern == CP_WAVE_OUT )
				late = ( s.reverse ? rings - 1 - RingOf( order, order.rank[ i ] ) : RingOf( order, order.rank[ i ] ) ) * s.waves / rings;
			else if( s.pattern == CP_TWINKLE )
				late = ( Hash( i * 31u + 5u ) % 8u ) / 8.0;// osmine: vrhovi ostanejo v ritmu
			out[ i ] = static_cast< float >( WaveShape( step / 4.0 - late, rise ) );
		}
		return;
	}

	std::vector< int > members;
	int                groups = 1, together = 1;
	if( s.pattern == CP_RANDOM )
	{
		for( size_t i = 0; i < count; ++i )
			if( order.rank[ i ] >= 0 )
				members.push_back( static_cast< int >( i ) );
		together = std::max( 1, static_cast< int >( members.size() ) / 6 );
		groups   = std::max( 1, static_cast< int >( members.size() ) / together );
	}
	const bool         whole = s.pattern == CP_STROBE || s.pattern == CP_IMPACT;
	const std::int64_t now   = static_cast< std::int64_t >( std::floor( step ) );
	const int          back  = 1 + static_cast< int >( std::ceil( std::max( s.decay, 0.0 ) + 2.0 * s.frame ) );
	for( std::int64_t k = now - back; k <= now + 1; ++k )
	{
		const double e = ChaseEnvelope( step - static_cast< double >( k ), s, whole );
		if( e <= 0.0 )
			continue;
		if( s.pattern == CP_RANDOM )
		{
			const std::int64_t block = ( k - Mod( k, groups ) ) / groups;
			std::vector< int > list  = Shuffled( static_cast< int >( members.size() ), block );
			// Isto okno nikoli dvakrat zapored, tudi čez mejo premešanja
			if( members.size() > 2 && together == 1 && list.front() == Shuffled( static_cast< int >( members.size() ), block - 1 ).back() )
				std::swap( list[ 0 ], list[ 1 ] );
			for( int i = 0; i < together; ++i )
			{
				float& level = out[ static_cast< size_t >( members[ static_cast< size_t >( list[ static_cast< size_t >( Mod( k, groups ) * together + i ) ] ) ] ) ];
				level        = std::max( level, static_cast< float >( e ) );
			}
			continue;
		}
		for( size_t i = 0; i < count; ++i )
		{
			if( order.rank[ i ] < 0 )
				continue;
			const int rank = s.reverse ? n - 1 - order.rank[ i ] : order.rank[ i ];
			const int ring = s.reverse ? rings - 1 - RingOf( order, order.rank[ i ] ) : RingOf( order, order.rank[ i ] );
			bool      lit  = true;
			switch( s.pattern )
			{
			case CP_RUN: lit = rank == Mod( k, n ); break;
			case CP_PINGPONG:
			{
				const std::int64_t m = Mod( k, std::max( 1, 2 * n - 2 ) );
				lit                  = rank == ( m < n ? m : 2 * n - 2 - m );
				break;
			}
			case CP_RINGS:
			{
				const std::int64_t m = Mod( k, std::max( 1, 2 * rings - 2 ) );
				lit                  = ring == ( m < rings ? m : 2 * rings - 2 - m );
				break;
			}
			case CP_CENTRE_OUT: lit = ring == Mod( k, rings ); break;
			case CP_ODD_EVEN: lit = ( Mod( k, 2 ) == 0 ) == ( rank % 2 == 0 ); break;
			case CP_IMPACT: lit = Mod( k, 4 ) == 0; break;
			default: break;
			}
			if( lit )
				out[ i ] = std::max( out[ i ], static_cast< float >( e ) );
		}
	}
}
