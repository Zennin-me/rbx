#pragma once
// Tester gate: prompts for a key and checks it against a plaintext list served
// over HTTPS. Selected by defining BEWST_KEY_AUTH; see AuthGate.hxx.
//
// The list is one key per line; '#' starts a comment line. Point kHost/kPath at
// wherever you keep it. Note what this does and does not do: it downloads the
// list and compares it locally. No machine identifier is uploaded, so a leaked
// list is a leaked gate - rotate it, do not publish the repository.
#include <windows.h>
#include <winhttp.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <string_view>

#pragma comment(lib, "Winhttp.lib")

namespace key_gate {

    inline constexpr wchar_t kHost[] = L"pastebin.com";
    inline constexpr wchar_t kPath[] = L"/raw/5x2Tdx25";

    inline std::string trim( std::string text ) {
        const auto first = text.find_first_not_of( " \t\r\n" );
        if ( first == std::string::npos )
            return {};
        const auto last = text.find_last_not_of( " \t\r\n" );
        return text.substr( first, last - first + 1 );
    }

    inline DWORD http_get( const wchar_t* host, const wchar_t* path,
                           DWORD& status, std::string& body ) {
        status = 0;
        body.clear( );

        HINTERNET session = WinHttpOpen( L"bewst.me/woofer",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0 );
        if ( !session )
            return GetLastError( );

        WinHttpSetTimeouts( session, 5000, 5000, 5000, 5000 );

        HINTERNET connect = WinHttpConnect( session, host, INTERNET_DEFAULT_HTTPS_PORT, 0 );
        if ( !connect ) {
            const DWORD error = GetLastError( );
            WinHttpCloseHandle( session );
            return error;
        }

        HINTERNET request = WinHttpOpenRequest( connect, L"GET", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE );
        if ( !request ) {
            const DWORD error = GetLastError( );
            WinHttpCloseHandle( connect );
            WinHttpCloseHandle( session );
            return error;
        }

        const wchar_t* headers = L"Cache-Control: no-cache, no-store\r\n";
        DWORD error = ERROR_SUCCESS;

        if ( !WinHttpSendRequest( request, headers, DWORD( -1 ),
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0 ) ||
             !WinHttpReceiveResponse( request, nullptr ) ) {
            error = GetLastError( );
        }

        if ( error == ERROR_SUCCESS ) {
            DWORD size = sizeof( status );
            if ( !WinHttpQueryHeaders( request,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                    WINHTTP_NO_HEADER_INDEX ) )
                error = GetLastError( );
        }

        if ( error == ERROR_SUCCESS ) {
            char buffer[ 4096 ];
            DWORD read = 0;
            while ( body.size( ) < 64 * 1024 &&
                    WinHttpReadData( request, buffer, sizeof( buffer ), &read ) && read )
                body.append( buffer, read );
        }

        WinHttpCloseHandle( request );
        WinHttpCloseHandle( connect );
        WinHttpCloseHandle( session );
        return error;
    }

    inline bool list_contains( const std::string& list, const std::string& key ) {
        std::size_t start = 0;
        while ( start <= list.size( ) ) {
            const auto end = list.find( '\n', start );
            const auto raw = list.substr( start,
                end == std::string::npos ? std::string::npos : end - start );
            const auto line = trim( raw );
            if ( !line.empty( ) && line[ 0 ] != '#' && line == key )
                return true;
            if ( end == std::string::npos )
                break;
            start = end + 1;
        }
        return false;
    }

    inline bool read_key( std::string& key ) {
        key.clear( );
        const HANDLE input = GetStdHandle( STD_INPUT_HANDLE );
        DWORD mode = 0;
        const bool console = GetConsoleMode( input, &mode ) != FALSE;
        if ( console )
            SetConsoleMode( input, ( mode | ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT ) &
                ~ENABLE_ECHO_INPUT );

        wchar_t buffer[ 128 ]{};
        DWORD read = 0;
        bool ok = false;
        if ( console && ReadConsoleW( input, buffer, 127, &read, nullptr ) && read ) {
            for ( DWORD i = 0; i < read; ++i ) {
                if ( buffer[ i ] == L'\r' || buffer[ i ] == L'\n' )
                    break;
                if ( buffer[ i ] < 0x80 )
                    key.push_back( static_cast< char >( buffer[ i ] ) );
            }
            ok = !key.empty( );
        }

        if ( console )
            SetConsoleMode( input, mode );

        std::puts( "" );
        return ok;
    }

    inline bool require( ) {
        SetConsoleTitleW( L"bewst.me" );

        std::puts( "bewst.me | woofer  test build" );
        std::puts( "enter the testing key you were given." );
        std::puts( "" );

        for ( int attempt = 0; attempt < 3; ++attempt ) {
            std::printf( "  key: " );
            std::fflush( stdout );

            std::string key;
            if ( !read_key( key ) ) {
                std::puts( "no key entered." );
                return false;
            }

            key = trim( key );
            if ( key.empty( ) )
                continue;

            wchar_t path[ 64 ]{};
            std::swprintf( path, 64, L"%s?t=%llu", kPath,
                static_cast< unsigned long long >( GetTickCount64( ) ) );

            DWORD status = 0;
            std::string list;
            const DWORD net = http_get( kHost, path, status, list );

            if ( net != ERROR_SUCCESS || status != 200 ) {
                std::puts( "could not read the test key list. check your connection." );
                return false;
            }

            if ( list_contains( list, key ) ) {
                std::puts( "key accepted." );
                std::puts( "" );
                return true;
            }

            std::puts( "that key is not on the test list." );
            std::puts( "" );
        }

        std::puts( "too many rejected keys." );
        return false;
    }

}
