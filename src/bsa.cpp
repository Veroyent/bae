/*
 * Parts of this file are derived from NifSkope's BSA code (lib/fsengine/bsa.cpp and bsa.h,
 * https://github.com/niftools/nifskope), which is distributed under the licence below.
 */

/***** BEGIN LICENSE BLOCK *****

BSD License

Copyright (c) 2005-2015, NIF File Format Library and Tools
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the NIF File Format Library and Tools project may not be
   used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

***** END LICENCE BLOCK *****/

#include "bsa.h"
#include "dds.h"
#ifdef BAE_KDE_DRAG
#include "kdedrag.h"
#include <QWidget>
#endif
#include "zlib/zlib.h"
#include "lz4/lib/lz4.h"
#include "lz4/lib/lz4frame.h"

#include <QByteArray>
#include <QCursor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>

#include <cstddef>
#include <cstring>

static_assert( sizeof( OBBSAFolderInfo ) == 16, "OBBSAFolderInfo must be 16 bytes" );
static_assert( sizeof( SSEBSAFolderInfo ) == 24, "SSEBSAFolderInfo must be 24 bytes" );
static_assert( offsetof( OBBSAFolderInfo, fileCount ) == offsetof( SSEBSAFolderInfo, fileCount ), "folder file count offsets differ" );
static_assert( sizeof( F4BSAHeader ) == 16, "F4BSAHeader must be 16 bytes" );
static_assert( sizeof( F4GeneralInfo ) == 36, "F4GeneralInfo must be 36 bytes" );
static_assert( sizeof( F4TexInfo ) == 24, "F4TexInfo must be 24 bytes" );
static_assert( sizeof( F4TexChunk ) == 24, "F4TexChunk must be 24 bytes" );

//! Whether the bytes are well-formed UTF-8 (no overlong forms, surrogates or values past U+10FFFF)
static bool isValidUtf8( const unsigned char * p, int size )
{
	int i = 0;
	while ( i < size ) {
		quint32 c = p[i];
		if ( c < 0x80 ) {
			i++;
			continue;
		}

		int length;
		quint32 minimum;
		if ( (c & 0xE0) == 0xC0 ) {
			length = 2; minimum = 0x80; c &= 0x1F;
		} else if ( (c & 0xF0) == 0xE0 ) {
			length = 3; minimum = 0x800; c &= 0x0F;
		} else if ( (c & 0xF8) == 0xF0 ) {
			length = 4; minimum = 0x10000; c &= 0x07;
		} else {
			return false;
		}

		if ( i + length > size )
			return false;

		for ( int k = 1; k < length; k++ ) {
			quint32 next = p[i + k];
			if ( (next & 0xC0) != 0x80 )
				return false;
			c = (c << 6) | (next & 0x3F);
		}

		if ( c < minimum || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF) )
			return false;

		i += length;
	}
	return true;
}

QString decodeArchiveText( const char * data, int size )
{
	const unsigned char * p = reinterpret_cast<const unsigned char *>( data );

	// Plain ASCII, by far the most common case
	bool ascii = true;
	for ( int i = 0; i < size && ascii; i++ )
		ascii = p[i] < 0x80;
	if ( ascii )
		return QString::fromLatin1( data, size );

	// Some third-party tools write UTF-8. Windows-1252 text is practically never valid UTF-8
	// (it would need sequences like "Ã©"), so valid UTF-8 is taken to be UTF-8.
	if ( isValidUtf8( p, size ) )
		return QString::fromUtf8( data, size );

	// Bethesda's tools write names in Windows-1252, e.g. "María_F.fuz" in Fallout 4.
	// It matches Latin-1 except for 0x80-0x9F; the 5 bytes it leaves undefined map to the
	// matching control characters, as Windows itself does.
	static const ushort cp1252[32] = {
		0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
		0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
		0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
		0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
	};

	QString text;
	text.reserve( size );
	for ( int i = 0; i < size; i++ ) {
		ushort c = p[i];
		text.append( QChar( (c >= 0x80 && c < 0xA0) ? cp1252[c - 0x80] : c ) );
	}
	return text;
}

QString decodeArchiveText( const QByteArray & bytes )
{
	return decodeArchiveText( bytes.constData(), bytes.size() );
}

//! Decodes a NUL-terminated name, reading no more than maxSize bytes
static QString decodeArchiveName( const char * data, int maxSize )
{
	return decodeArchiveText( data, int( qstrnlen( data, uint( maxSize ) ) ) );
}

//! Whether the given BA2 version is one we know how to read
static bool isBA2Version( quint32 version )
{
	switch ( version ) {
	case F4_BSAHEADER_VERSION:    // Fallout 4, Fallout 76
	case SF_BSAHEADER_VERSION2:   // Starfield
	case SF_BSAHEADER_VERSION3:   // Starfield
	case F4NG_BSAHEADER_VERSION7: // Fallout 4 Next-Gen
	case F4NG_BSAHEADER_VERSION8: // Fallout 4 Next-Gen
		return true;
	default:
		return false;
	}
}

//! Splits an archive path into its folder and file name
static void splitPath( QString path, QString & folderName, QString & fileName )
{
	path.replace( "\\", "/" );
	int slash = path.lastIndexOf( "/" );
	folderName = (slash >= 0) ? path.left( slash ) : QString();
	fileName = path.mid( slash + 1 );
}

//! Bytes per 4x4 block of a block-compressed DXGI format, or 0 if the format is not block-compressed
static quint32 dxgiBlockBytes( quint32 format )
{
	switch ( format ) {
	case DXGI_FORMAT_BC1_TYPELESS:
	case DXGI_FORMAT_BC1_UNORM:
	case DXGI_FORMAT_BC1_UNORM_SRGB:
	case DXGI_FORMAT_BC4_TYPELESS:
	case DXGI_FORMAT_BC4_UNORM:
	case DXGI_FORMAT_BC4_SNORM:
		return 8;

	case DXGI_FORMAT_BC2_TYPELESS:
	case DXGI_FORMAT_BC2_UNORM:
	case DXGI_FORMAT_BC2_UNORM_SRGB:
	case DXGI_FORMAT_BC3_TYPELESS:
	case DXGI_FORMAT_BC3_UNORM:
	case DXGI_FORMAT_BC3_UNORM_SRGB:
	case DXGI_FORMAT_BC5_TYPELESS:
	case DXGI_FORMAT_BC5_UNORM:
	case DXGI_FORMAT_BC5_SNORM:
	case DXGI_FORMAT_BC6H_TYPELESS:
	case DXGI_FORMAT_BC6H_UF16:
	case DXGI_FORMAT_BC6H_SF16:
	case DXGI_FORMAT_BC7_TYPELESS:
	case DXGI_FORMAT_BC7_UNORM:
	case DXGI_FORMAT_BC7_UNORM_SRGB:
		return 16;

	default:
		return 0;
	}
}

//! Bits per pixel of an uncompressed DXGI format, or 0 if unknown
static quint32 dxgiBitsPerPixel( quint32 format )
{
	switch ( format ) {
	case DXGI_FORMAT_R32G32B32A32_TYPELESS:
	case DXGI_FORMAT_R32G32B32A32_FLOAT:
	case DXGI_FORMAT_R32G32B32A32_UINT:
	case DXGI_FORMAT_R32G32B32A32_SINT:
		return 128;

	case DXGI_FORMAT_R32G32B32_TYPELESS:
	case DXGI_FORMAT_R32G32B32_FLOAT:
	case DXGI_FORMAT_R32G32B32_UINT:
	case DXGI_FORMAT_R32G32B32_SINT:
		return 96;

	case DXGI_FORMAT_R16G16B16A16_TYPELESS:
	case DXGI_FORMAT_R16G16B16A16_FLOAT:
	case DXGI_FORMAT_R16G16B16A16_UNORM:
	case DXGI_FORMAT_R16G16B16A16_UINT:
	case DXGI_FORMAT_R16G16B16A16_SNORM:
	case DXGI_FORMAT_R16G16B16A16_SINT:
	case DXGI_FORMAT_R32G32_TYPELESS:
	case DXGI_FORMAT_R32G32_FLOAT:
	case DXGI_FORMAT_R32G32_UINT:
	case DXGI_FORMAT_R32G32_SINT:
		return 64;

	case DXGI_FORMAT_R10G10B10A2_TYPELESS:
	case DXGI_FORMAT_R10G10B10A2_UNORM:
	case DXGI_FORMAT_R10G10B10A2_UINT:
	case DXGI_FORMAT_R11G11B10_FLOAT:
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_R8G8B8A8_UINT:
	case DXGI_FORMAT_R8G8B8A8_SNORM:
	case DXGI_FORMAT_R8G8B8A8_SINT:
	case DXGI_FORMAT_R16G16_TYPELESS:
	case DXGI_FORMAT_R16G16_FLOAT:
	case DXGI_FORMAT_R16G16_UNORM:
	case DXGI_FORMAT_R16G16_UINT:
	case DXGI_FORMAT_R16G16_SNORM:
	case DXGI_FORMAT_R16G16_SINT:
	case DXGI_FORMAT_R32_TYPELESS:
	case DXGI_FORMAT_R32_FLOAT:
	case DXGI_FORMAT_R32_UINT:
	case DXGI_FORMAT_R32_SINT:
	case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8X8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8X8_TYPELESS:
	case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
		return 32;

	case DXGI_FORMAT_R8G8_TYPELESS:
	case DXGI_FORMAT_R8G8_UNORM:
	case DXGI_FORMAT_R8G8_UINT:
	case DXGI_FORMAT_R8G8_SNORM:
	case DXGI_FORMAT_R8G8_SINT:
	case DXGI_FORMAT_R16_TYPELESS:
	case DXGI_FORMAT_R16_FLOAT:
	case DXGI_FORMAT_R16_UNORM:
	case DXGI_FORMAT_R16_UINT:
	case DXGI_FORMAT_R16_SNORM:
	case DXGI_FORMAT_R16_SINT:
	case DXGI_FORMAT_B5G6R5_UNORM:
	case DXGI_FORMAT_B5G5R5A1_UNORM:
	case DXGI_FORMAT_B4G4R4A4_UNORM:
		return 16;

	case DXGI_FORMAT_R8_TYPELESS:
	case DXGI_FORMAT_R8_UNORM:
	case DXGI_FORMAT_R8_UINT:
	case DXGI_FORMAT_R8_SNORM:
	case DXGI_FORMAT_R8_SINT:
	case DXGI_FORMAT_A8_UNORM:
		return 8;

	default:
		return 0;
	}
}

//! Builds the DDS file header for a texture stored in a DX10 BA2
/*!
 * Formats Fallout 4 has always used keep their legacy (DX9-style) header so older tools can read them.
 * Everything else, e.g. BC7, BC6H and the sRGB formats Starfield uses, gets the "DX10" extended header.
 */
static QByteArray ba2DDSHeader( const F4TexInfo & tex )
{
	DDS_HEADER ddsHeader = {};
	DDS_HEADER_DXT10 dx10Header = {};
	bool useDX10 = false;

	const quint32 width = tex.width;
	const quint32 height = tex.height;
	const bool cubemap = tex.flags & BA2_DX10_FLAG_CUBEMAP;

	ddsHeader.dwSize = sizeof( ddsHeader );
	ddsHeader.dwHeaderFlags = DDS_HEADER_FLAGS_TEXTURE | DDS_HEADER_FLAGS_MIPMAP;
	ddsHeader.dwHeight = height;
	ddsHeader.dwWidth = width;
	ddsHeader.dwMipMapCount = tex.numMips;
	ddsHeader.ddspf.dwSize = sizeof( DDS_PIXELFORMAT );
	ddsHeader.dwSurfaceFlags = DDS_SURFACE_FLAGS_TEXTURE | DDS_SURFACE_FLAGS_MIPMAP;

	if ( cubemap ) {
		ddsHeader.dwSurfaceFlags |= DDS_SURFACE_FLAGS_CUBEMAP;
		ddsHeader.dwCubemapFlags = DDS_CUBEMAP_ALLFACES;
	}

	// Linear size (block-compressed) or row pitch (uncompressed) of the top mip
	if ( quint32 blockBytes = dxgiBlockBytes( tex.format ) ) {
		// No std::max: <windows.h> defines a max() macro under MSVC
		quint32 blocksWide = (width + 3) / 4;
		quint32 blocksHigh = (height + 3) / 4;
		if ( blocksWide == 0 ) blocksWide = 1;
		if ( blocksHigh == 0 ) blocksHigh = 1;

		ddsHeader.dwHeaderFlags |= DDS_HEADER_FLAGS_LINEARSIZE;
		ddsHeader.dwPitchOrLinearSize = blocksWide * blocksHigh * blockBytes;
	} else if ( quint32 bpp = dxgiBitsPerPixel( tex.format ) ) {
		ddsHeader.dwHeaderFlags |= DDS_HEADER_FLAGS_PITCH;
		ddsHeader.dwPitchOrLinearSize = (width * bpp + 7) / 8;
	}

	switch ( tex.format ) {
	case DXGI_FORMAT_BC1_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'D', 'X', 'T', '1' );
		break;

	case DXGI_FORMAT_BC2_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'D', 'X', 'T', '3' );
		break;

	case DXGI_FORMAT_BC3_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'D', 'X', 'T', '5' );
		break;

	case DXGI_FORMAT_BC4_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'A', 'T', 'I', '1' );
		break;

	case DXGI_FORMAT_BC5_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'A', 'T', 'I', '2' );
		break;

	case DXGI_FORMAT_B8G8R8A8_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_RGBA;
		ddsHeader.ddspf.dwRGBBitCount = 32;
		ddsHeader.ddspf.dwRBitMask = 0x00FF0000;
		ddsHeader.ddspf.dwGBitMask = 0x0000FF00;
		ddsHeader.ddspf.dwBBitMask = 0x000000FF;
		ddsHeader.ddspf.dwABitMask = 0xFF000000;
		break;

	case DXGI_FORMAT_R8_UNORM:
		ddsHeader.ddspf.dwFlags = DDS_RGB;
		ddsHeader.ddspf.dwRGBBitCount = 8;
		ddsHeader.ddspf.dwRBitMask = 0xFF;
		break;

	default:
		// No legacy equivalent: describe the format with the DX10 extended header
		useDX10 = true;
		ddsHeader.ddspf.dwFlags = DDS_FOURCC;
		ddsHeader.ddspf.dwFourCC = MAKEFOURCC( 'D', 'X', '1', '0' );
		dx10Header.dxgiFormat = tex.format;
		dx10Header.resourceDimension = DDS_DIMENSION_TEXTURE2D;
		dx10Header.miscFlag = cubemap ? DDS_RESOURCE_MISC_TEXTURECUBE : 0;
		dx10Header.arraySize = 1;
		break;
	}

	QByteArray header( "DDS ", 4 );
	header.append( reinterpret_cast<const char *>( &ddsHeader ), sizeof( ddsHeader ) );
	if ( useDX10 )
		header.append( reinterpret_cast<const char *>( &dx10Header ), sizeof( dx10Header ) );

	return header;
}


quint32 BSA::BSAFile::size() const
{
	if ( sizeFlags > 0 ) {
		// Skyrim and earlier
		return sizeFlags & OB_BSAFILE_SIZEMASK;
	}
	// TODO: Not correct for texture BA2s
	return (packedLength == 0) ? unpackedLength : packedLength;
}

bool BSA::BSAFile::compressed() const
{
	return sizeFlags & OB_BSAFILE_FLAG_COMPRESS;
}

//! Reads a foldername sized string (length + null-terminated string) from the BSA
static bool BSAReadSizedString( QFile & bsa, QString & s )
{
	//qDebug() << "BSA is at" << bsa.pos();
	quint8 len;
	if ( bsa.read( (char *)&len, 1 ) != 1 ) {
		//qDebug() << "bailout on" << __FILE__ << "line" << __LINE__;
		return false;
	}
	//qDebug() << "folder string length is" << len;

	QByteArray b( len, char( 0 ) );
	if ( bsa.read( b.data(), len ) == len ) {
		// The length includes the terminating NUL
		s = decodeArchiveName( b.constData(), b.size() );
		//qDebug() << "bailout on" << __FILE__ << "line" << __LINE__;
		return true;
	} else {
		//qDebug() << "bailout on" << __FILE__ << "line" << __LINE__;
		return false;
	}
}

QByteArray gUncompress( const QByteArray & data, const int size )
{
	if ( data.size() <= 4 ) {
		qWarning( "gUncompress: Input data is truncated" );
		return QByteArray();
	}

	QByteArray result;

	int ret;
	z_stream strm;
	static const int CHUNK_SIZE = 1024;
	char out[CHUNK_SIZE];

	/* allocate inflate state */
	strm.zalloc = Z_NULL;
	strm.zfree = Z_NULL;
	strm.opaque = Z_NULL;
	strm.avail_in = size;
	strm.next_in = (Bytef*)(data.data());

	ret = inflateInit2( &strm, 15 + 32 ); // gzip decoding
	Q_ASSERT( ret == Z_OK );
	if ( ret != Z_OK )
		return QByteArray();

	// run inflate()
	do {
		strm.avail_out = CHUNK_SIZE;
		strm.next_out = (Bytef*)(out);

		ret = inflate( &strm, Z_NO_FLUSH );
		Q_ASSERT( ret != Z_STREAM_ERROR );  // state not clobbered

		switch ( ret ) {
		case Z_NEED_DICT:
			ret = Z_DATA_ERROR;     // and fall through
		case Z_DATA_ERROR:
		case Z_MEM_ERROR:
			(void)inflateEnd( &strm );
			return QByteArray();
		}

		result.append( out, CHUNK_SIZE - strm.avail_out );
	} while ( strm.avail_out == 0 );

	// clean up and return
	inflateEnd( &strm );
	return result;
}

BSA::BSA( const QString & filename )
	: Archive(), bsa( filename ), bsaInfo( QFileInfo( filename ) ), status( "initialized" )
{
	bsaPath = bsaInfo.absoluteFilePath();
	bsaBase = bsaInfo.absolutePath();
	bsaName = bsaInfo.fileName();
}

BSA::~BSA()
{
	close();
}

bool BSA::canOpen( const QString & fn )
{
	QFile f( fn );
	if ( f.open( QIODevice::ReadOnly ) ) {
		quint32 magic, version;

		if ( f.read( (char *)&magic, sizeof( magic ) ) != 4 )
			return false;

		//qDebug() << "Magic:" << QString::number( magic, 16 );
		if ( magic == F4_BSAHEADER_FILEID ) {
			if ( f.read( (char *)&version, sizeof( version ) ) != 4 )
				return false;
			return isBA2Version( version );
		} else if ( magic == OB_BSAHEADER_FILEID ) {
			if ( f.read( (char *)&version, sizeof( version ) ) != 4 )
				return false;

			return (version == OB_BSAHEADER_VERSION || version == F3_BSAHEADER_VERSION || version == SSE_BSAHEADER_VERSION);
		} else {
			return magic == MW_BSAHEADER_FILEID;
		}

	}

	return false;
}

bool BSA::open()
{
	QMutexLocker lock( &bsaMutex );

	try {
		if ( !bsa.open( QIODevice::ReadOnly ) )
			throw QString( "file open" );

		quint32 magic, version;

		bsa.read( (char*)&magic, sizeof( magic ) );

		if ( magic == F4_BSAHEADER_FILEID ) {
			if ( bsa.read( (char*)&version, sizeof( version ) ) != sizeof( version ) )
				throw QString( "file version" );

			if ( !isBA2Version( version ) )
				throw QString( "file version" );

			isBA2 = true;

			F4BSAHeader header;
			if ( bsa.read( (char *)&header, sizeof( header ) ) != sizeof( header ) )
				throw QString( "header size" );

			// Starfield: v2 and v3 have 8 extra header bytes
			if ( version == SF_BSAHEADER_VERSION2 || version == SF_BSAHEADER_VERSION3 ) {
				quint64 unknown;
				if ( bsa.read( (char *)&unknown, sizeof( unknown ) ) != sizeof( unknown ) )
					throw QString( "header size" );
			}

			// Starfield: v3 adds the compression method used for every file in the archive
			ba2Compression = BA2_COMPRESSION_ZLIB;
			if ( version == SF_BSAHEADER_VERSION3 ) {
				quint32 compression;
				if ( bsa.read( (char *)&compression, sizeof( compression ) ) != sizeof( compression ) )
					throw QString( "header size" );

				if ( compression == BA2_COMPRESSION_LZ4 )
					ba2Compression = BA2_COMPRESSION_LZ4;
			}

			// File records start straight after the header, whose size depends on the version
			const qint64 recordsOffset = bsa.pos();

			numFiles = header.numFiles;

			// Name table: a 16-bit length then the path, for each file in record order
			QVector<QString> filepaths;
			if ( header.nameTableOffset ) {
				if ( !bsa.seek( header.nameTableOffset ) )
					throw QString( "name table seek" );

				filepaths.reserve( header.numFiles );
				for ( quint32 i = 0; i < header.numFiles; i++ ) {
					quint16 length;
					if ( bsa.read( (char*)&length, sizeof( length ) ) != sizeof( length ) )
						throw QString( "name table read" );

					QByteArray strdata = bsa.read( length );
					if ( strdata.size() != length )
						throw QString( "name table read" );

					filepaths.append( decodeArchiveText( strdata ) );
				}
			}

			// Archives without a name table get "<dir hash>/<name hash>.<ext>" so they can still be extracted
			auto pathForRecord = [&filepaths]( quint32 i, quint32 nameHash, const char * ext, quint32 dirHash ) -> QString {
				if ( i < quint32( filepaths.count() ) )
					return filepaths[i];

				QString path = QString( "%1/%2" )
					.arg( dirHash, 8, 16, QChar( '0' ) )
					.arg( nameHash, 8, 16, QChar( '0' ) );

				QString extension = QString::fromLatin1( ext, int( qstrnlen( ext, 4 ) ) );
				if ( !extension.isEmpty() )
					path += "." + extension;

				return path;
			};

			if ( !bsa.seek( recordsOffset ) )
				throw QString( "file record seek" );

			QString h = QString::fromLatin1( header.type, 4 );
			if ( h == "GNRL" ) {
				// General BA2 Format
				for ( quint32 i = 0; i < header.numFiles; i++ ) {
					F4GeneralInfo finfo;
					if ( bsa.read( (char*)&finfo, sizeof( finfo ) ) != sizeof( finfo ) )
						throw QString( "file record read" );

					QString folderName, fileName;
					splitPath( pathForRecord( i, finfo.nameHash, finfo.ext, finfo.dirHash ), folderName, fileName );

					BSAFolder * folder = insertFolder( folderName );

					insertFile( folder, fileName, finfo.packedSize, finfo.unpackedSize, finfo.offset );
				}
			} else if ( h == "DX10" ) {
				// Texture BA2 Format
				for ( quint32 i = 0; i < header.numFiles; i++ ) {
					F4Tex tex;
					if ( bsa.read( (char*)&tex.header, sizeof( tex.header ) ) != sizeof( tex.header ) )
						throw QString( "texture record read" );

					tex.chunks.reserve( tex.header.numChunks );
					for ( quint32 j = 0; j < tex.header.numChunks; j++ ) {
						F4TexChunk texChunk;
						if ( bsa.read( (char*)&texChunk, sizeof( texChunk ) ) != sizeof( texChunk ) )
							throw QString( "texture chunk read" );

						tex.chunks.append( texChunk );
					}

					if ( tex.chunks.isEmpty() )
						throw QString( "texture chunk count" );

					QString folderName, fileName;
					splitPath( pathForRecord( i, tex.header.nameHash, tex.header.ext, tex.header.dirHash ), folderName, fileName );

					BSAFolder * folder = insertFolder( folderName );

					const F4TexChunk & chunk = tex.chunks.first();

					insertFile( folder, fileName, chunk.packedSize, chunk.unpackedSize, chunk.offset, tex );
				}
			} else {
				// e.g. GNMF (PlayStation textures)
				throw QString( "unsupported BA2 type " ) + h;
			}
		}
		// From NifSkope
		else if ( magic == OB_BSAHEADER_FILEID ) {
			if ( bsa.read( (char*)&version, sizeof( version ) ) != sizeof( version ) )
				throw QString( "file version" );

			if ( version != OB_BSAHEADER_VERSION && version != F3_BSAHEADER_VERSION && version != SSE_BSAHEADER_VERSION )
				throw QString( "file version" );

			OBBSAHeader header;

			if ( bsa.read( (char *)&header, sizeof( header ) ) != sizeof( header ) )
				throw QString( "header size" );

			numFiles = header.FileCount;

			//qDebug() << bsaName << header;

			if ( (header.ArchiveFlags & OB_BSAARCHIVE_PATHNAMES) == 0 || (header.ArchiveFlags & OB_BSAARCHIVE_FILENAMES) == 0 )
				throw QString( "header flags" );

			compressToggle = header.ArchiveFlags & OB_BSAARCHIVE_COMPRESSFILES;

			// Fallout 3 onwards: flag 0x100 prefixes each file's data with its full path
			// (in Oblivion the same flag means something else)
			if ( version == F3_BSAHEADER_VERSION || version == SSE_BSAHEADER_VERSION ) {
				namePrefix = header.ArchiveFlags & F3_BSAARCHIVE_PREFIXFULLFILENAMES;
			}

			// Skyrim SE: LZ4 frames instead of zlib, and 24-byte folder records instead of 16
			lz4Frames = (version == SSE_BSAHEADER_VERSION);
			const qint64 folderRecordSize = (version == SSE_BSAHEADER_VERSION) ? sizeof( SSEBSAFolderInfo ) : sizeof( OBBSAFolderInfo );

			if ( !bsa.seek( header.FolderRecordOffset + header.FolderNameLength + header.FolderCount * (1 + folderRecordSize) + header.FileCount * sizeof( OBBSAFileInfo ) ) )
				throw QString( "file name seek" );

			QByteArray fileNames( header.FileNameLength, char( 0 ) );
			if ( bsa.read( fileNames.data(), header.FileNameLength ) != header.FileNameLength )
				throw QString( "file name read" );
			quint32 fileNameIndex = 0;

			//qDebug() << bsa.pos() - header.FileNameLength << fileNames;

			if ( !bsa.seek( header.FolderRecordOffset ) )
				throw QString( "folder info seek" );

			// Only the file count is needed from each folder record; the folder name and
			// file records follow the folder records in the same order
			QVector<quint32> folderFileCounts;
			folderFileCounts.reserve( header.FolderCount );
			for ( quint32 i = 0; i < header.FolderCount; i++ ) {
				QByteArray record = bsa.read( folderRecordSize );
				if ( record.size() != folderRecordSize )
					throw QString( "folder info read" );

				quint32 fileCount;
				memcpy( &fileCount, record.constData() + offsetof( OBBSAFolderInfo, fileCount ), sizeof( fileCount ) );
				folderFileCounts.append( fileCount );
			}

			quint32 totalFileCount = 0;

			for ( const quint32 folderFileCount : folderFileCounts ) {
				// useless?
				/*
				qDebug() << __LINE__ << "position" << bsa.pos() << "offset" << folderInfo.offset;
				if ( folderInfo.offset < header.FileNameLength || ! bsa.seek( folderInfo.offset - header.FileNameLength ) )
				throw QString( "folder content seek" );
				*/


				QString folderName;
				if ( !BSAReadSizedString( bsa, folderName ) || folderName.isEmpty() ) {
					//qDebug() << "folderName" << folderName;
					throw QString( "folder name read" );
				}


				BSAFolder * folder = insertFolder( folderName );

				quint32 fcnt = folderFileCount;
				totalFileCount += fcnt;
				QVector<OBBSAFileInfo> fileInfos( fcnt );
				if ( bsa.read( (char *)fileInfos.data(), fcnt * sizeof( OBBSAFileInfo ) ) != fcnt * sizeof( OBBSAFileInfo ) )
					throw QString( "file info read" );

				for ( const OBBSAFileInfo fileInfo : fileInfos ) {
					if ( fileNameIndex >= header.FileNameLength )
						throw QString( "file name size" );

					// Advance by the name's length in bytes: the decoded text can be a different length,
					// which used to shift every following name onto the wrong file
					const char * name = fileNames.constData() + fileNameIndex;
					const int nameBytes = int( qstrnlen( name, header.FileNameLength - fileNameIndex ) );
					QString fileName = decodeArchiveText( name, nameBytes );
					fileNameIndex += nameBytes + 1;

					insertFile( folder, fileName, fileInfo.sizeFlags, fileInfo.offset );
				}
			}

			if ( totalFileCount != header.FileCount )
				throw QString( "file count" );
		} else if ( magic == MW_BSAHEADER_FILEID ) {
			MWBSAHeader header;

			if ( bsa.read( (char *)&header, sizeof( header ) ) != sizeof( header ) )
				throw QString( "header" );

			numFiles = header.FileCount;
			compressToggle = false;
			namePrefix = false;

			// The size/offset, name offset and name tables must fit before the hash table, and that within the file
			if ( qint64( header.FileCount ) * 12 > header.HashOffset || 12 + qint64( header.HashOffset ) + qint64( header.FileCount ) * 8 > bsa.size() )
				throw QString( "header" );

			// header is 12 bytes, hash table is 8 bytes per entry
			quint32 dataOffset = 12 + header.HashOffset + header.FileCount * 8;

			// file size/offset table
			QVector<MWBSAFileSizeOffset> sizeOffset( header.FileCount );
			if ( bsa.read( (char *)sizeOffset.data(), header.FileCount * sizeof( MWBSAFileSizeOffset ) ) != header.FileCount * sizeof( MWBSAFileSizeOffset ) )
				throw QString( "file size/offset" );

			// filename offset table
			QVector<quint32> nameOffset( header.FileCount );
			if ( bsa.read( (char *)nameOffset.data(), header.FileCount * sizeof( quint32 ) ) != header.FileCount * sizeof( quint32 ) )
				throw QString( "file name offset" );

			// filenames. size is given by ( HashOffset - ( 8 * number of file/size offsets) - ( 4 * number of filenames) )
			// i.e. ( HashOffset - ( 12 * number of files ) )
			QByteArray fileNames;
			fileNames.resize( header.HashOffset - 12 * header.FileCount );
			if ( bsa.read( (char *)fileNames.data(), header.HashOffset - 12 * header.FileCount ) != header.HashOffset - 12 * header.FileCount )
				throw QString( "file names" );

			// table of 8 bytes of hash values follow, but we don't need to know what they are
			// file data follows that, which is fetched by fileContents

			for ( quint32 c = 0; c < header.FileCount; c++ ) {
				if ( nameOffset[c] >= quint32( fileNames.size() ) )
					throw QString( "file name offset" );

				QString fname = decodeArchiveName( fileNames.constData() + nameOffset[c], fileNames.size() - int( nameOffset[c] ) );
				QString dname;
				int x = fname.lastIndexOf( "\\" );
				if ( x > 0 ) {
					dname = fname.left( x );
					fname = fname.remove( 0, x + 1 );
				}

				// qDebug() << "inserting" << dname << fname;

				insertFile( insertFolder( dname ), fname, sizeOffset[c].size, dataOffset + sizeOffset[c].offset );
			}
		} else
			throw QString( "file magic" );
	}
	catch ( QString e ) {
		status = e;
		return false;
	}

	status = "loaded successful";

	return true;
}

void BSA::close()
{
	QMutexLocker lock( &bsaMutex );

	bsa.close();
	qDeleteAll( root.children );
	qDeleteAll( root.files );
	root.children.clear();
	root.files.clear();
	folders.clear();
}

qint64 BSA::fileCount() const
{
	return numFiles;
}

qint64 BSA::fileSize( const QString & fn ) const
{
	// note: lazy size count (not accurate for compressed files)
	if ( const BSAFile * file = getFile( fn ) ) {
		if ( file->sizeFlags > 0 )
			return file->size();

		qint64 size = file->unpackedLength;

		if ( file->tex.chunks.count() ) {
			for ( int i = 1; i < file->tex.chunks.count(); i++ ) {
				size += file->tex.chunks[i].unpackedSize;
			}
		}

		return size;
	}
	return 0;
}

//! Decompresses a complete LZ4 frame (Skyrim SE BSAs) of known decompressed size
static bool lz4FrameUncompress( const QByteArray & packed, quint32 unpackedSize, QByteArray & out )
{
	LZ4F_dctx * context = nullptr;
	if ( LZ4F_isError( LZ4F_createDecompressionContext( &context, LZ4F_VERSION ) ) )
		return false;

	out.resize( int( unpackedSize ) );

	const char * src = packed.constData();
	size_t srcLeft = size_t( packed.size() );
	char * dst = out.data();
	size_t dstLeft = unpackedSize;

	// LZ4F_decompress returns 0 once the end of the frame has been decoded
	size_t result = 1;
	while ( result != 0 && srcLeft > 0 ) {
		size_t srcUsed = srcLeft;
		size_t dstUsed = dstLeft;
		result = LZ4F_decompress( context, dst, &dstUsed, src, &srcUsed, nullptr );
		if ( LZ4F_isError( result ) || (srcUsed == 0 && dstUsed == 0) )
			break;

		src += srcUsed;
		srcLeft -= srcUsed;
		dst += dstUsed;
		dstLeft -= dstUsed;
	}

	LZ4F_freeDecompressionContext( context );

	if ( result != 0 || dstLeft != 0 ) {
		out.clear();
		return false;
	}

	return true;
}

bool BSA::fileContents( const QString & fn, QByteArray & content )
{
	//qDebug() << "entering fileContents for" << fn;
	const BSAFile * file = getFile( fn );
	if ( !file )
		return false;

	QMutexLocker lock( &bsaMutex );

	// Texture BA2: chunks are read individually and a DDS header is generated
	if ( file->tex.chunks.count() )
		return ba2TextureContents( file, content );

	if ( isBA2 ) {
		// General BA2 (zlib, or LZ4 in Starfield v3 archives)
		if ( !bsa.seek( file->offset ) )
			return false;

		content = bsa.read( file->size() );
		if ( quint32( content.size() ) != file->size() )
			return false;

		if ( file->packedLength > 0 ) {
			QByteArray unpacked;
			bool unpackedOk = ba2Uncompress( content, file->unpackedLength, unpacked );
			content = unpacked;

			if ( !unpackedOk ) {
				qCritical() << "Decompression failed for" << fn;
				return false;
			}
		}

		return true;
	}

	// BSA: Morrowind, Oblivion, Fallout 3/NV, Skyrim LE and SE
	qint64 offset = file->offset;
	qint64 size = file->size();

	// Fallout 3 onwards, with flag 0x100: the data starts with the file's path (1-byte length, then the path)
	if ( namePrefix ) {
		quint8 nameLength;
		if ( !bsa.seek( offset ) || bsa.read( (char *)&nameLength, 1 ) != 1 )
			return false;

		offset += 1 + nameLength;
		size -= 1 + nameLength;
	}

	if ( size < 0 || !bsa.seek( offset ) )
		return false;

	content = bsa.read( size );
	if ( content.size() != size )
		return false;

	// Each file's flag flips the archive's default compression
	if ( !(file->compressed() ^ compressToggle) )
		return true;

	// Compressed data: the 4-byte uncompressed size, then zlib (Oblivion to Skyrim LE) or an LZ4 frame (Skyrim SE)
	if ( content.size() < 4 )
		return false;

	quint32 unpackedSize;
	memcpy( &unpackedSize, content.constData(), sizeof( unpackedSize ) );
	const QByteArray packed = content.mid( 4 );

	bool ok;
	if ( lz4Frames ) {
		ok = lz4FrameUncompress( packed, unpackedSize, content );
	} else {
		content = gUncompress( packed, packed.size() );
		ok = quint32( content.size() ) == unpackedSize;
	}

	if ( !ok )
		qCritical() << "Decompression failed for" << fn;

	return ok;
}

bool BSA::ba2Uncompress( const QByteArray & packed, quint32 unpackedSize, QByteArray & out ) const
{
	if ( ba2Compression == BA2_COMPRESSION_LZ4 ) {
		// Starfield v3: raw LZ4 blocks with no frame header
		out.resize( int( unpackedSize ) );
		int written = LZ4_decompress_safe( packed.constData(), out.data(), packed.size(), int( unpackedSize ) );
		if ( written < 0 || quint32( written ) != unpackedSize ) {
			out.clear();
			return false;
		}
		return true;
	}

	out = gUncompress( packed, packed.size() );
	return quint32( out.size() ) == unpackedSize;
}

bool BSA::ba2TextureContents( const BSAFile * file, QByteArray & content )
{
	content = ba2DDSHeader( file->tex.header );

	for ( const F4TexChunk & chunk : file->tex.chunks ) {
		if ( !bsa.seek( chunk.offset ) ) {
			qCritical() << "Seek error at" << chunk.offset;
			return false;
		}

		QByteArray chunkData;
		if ( chunk.packedSize > 0 ) {
			QByteArray packed = bsa.read( chunk.packedSize );
			if ( quint32( packed.size() ) != chunk.packedSize || !ba2Uncompress( packed, chunk.unpackedSize, chunkData ) ) {
				qCritical() << "Chunk decompression failed at" << chunk.offset;
				return false;
			}
		} else {
			// Uncompressed chunk
			chunkData = bsa.read( chunk.unpackedSize );
			if ( quint32( chunkData.size() ) != chunk.unpackedSize ) {
				qCritical() << "Size does not match at" << chunk.offset;
				return false;
			}
		}

		content.append( chunkData );
	}

	return true;
}

QString BSA::getAbsoluteFilePath( const QString & fn ) const
{
	if ( hasFile( fn ) ) {
		return QFileInfo( this->bsaPath, fn ).absoluteFilePath();
	}
	return QString();
}

BSA::BSAFolder * BSA::insertFolder( QString name )
{
	if ( name.isEmpty() )
		return &root;

	name = name.replace( "\\", "/" );

	BSAFolder * folder = folders.value( name );
	if ( !folder ) {
		//qDebug() << "inserting" << name;

		folder = new BSAFolder;
		folders.insert( name, folder );

		int p = name.lastIndexOf( "/" );
		if ( p >= 0 ) {
			folder->parent = insertFolder( name.left( p ) );
			folder->parent->children.insert( name.right( name.length() - p - 1 ), folder );
		} else {
			folder->parent = &root;
			root.children.insert( name, folder );
		}
	}

	return folder;
}

BSA::BSAFile * BSA::insertFile( BSAFolder * folder, QString name, quint32 sizeFlags, quint64 offset )
{
	BSAFile * file = new BSAFile;
	file->sizeFlags = sizeFlags;
	file->offset = offset;

	folder->files.insert( name, file );
	return file;
}

BSA::BSAFile * BSA::insertFile( BSAFolder * folder, QString name, quint32 packed, quint32 unpacked, quint64 offset, F4Tex dds )
{
	BSAFile * file = new BSAFile;
	file->tex = dds;
	file->packedLength = packed;
	file->unpackedLength = unpacked;
	file->offset = offset;
	folder->files.insert( name, file );

	return file;
}

const BSA::BSAFolder * BSA::getFolder( QString fn ) const
{
	if ( fn.isEmpty() )
		return &root;
	else
		return folders.value( fn );
}

const BSA::BSAFile * BSA::getFile( QString fn ) const
{
	QString folderName;
	QString fileName = fn;
	int p = fn.lastIndexOf( "/" );
	if ( p >= 0 ) {
		folderName = fn.left( p );
		fileName = fn.right( fn.length() - p - 1 );
	}

	if ( const BSAFolder * folder = getFolder( folderName ) ) {
		return folder->files.value( fileName );
	} else {
		return nullptr;
	}
}

bool BSA::hasFile( const QString & fn ) const
{
	return getFile( fn );
}

bool BSA::hasFolder( const QString & fn ) const
{
	return getFolder( fn );
}

uint BSA::ownerId( const QString & ) const
{
	return bsaInfo.ownerId();
}

QString BSA::owner( const QString & ) const
{
	return bsaInfo.owner();
}

QDateTime BSA::fileTime( const QString & ) const
{
	// Creation time where the file system records it, otherwise the last change
	QDateTime created = bsaInfo.birthTime();
	return created.isValid() ? created : bsaInfo.lastModified();
}

bool BSA::scan( const BSA::BSAFolder * folder, QStandardItem * item, QString path )
{
	if ( !folder || folder->children.count() == 0 )
		return false;

	QHash<QString, BSA::BSAFolder *>::const_iterator i;
	for ( i = folder->children.begin(); i != folder->children.end(); i++ ) {

		auto files = i.value()->files;
		auto children = i.value()->children;

		if ( !files.count() && !children.count() )
			continue;

		auto folderItem = new QStandardItem( i.key() );
		auto pathDummy = new QStandardItem( "" );
		//auto sizeDummy = new QStandardItem( "" );
		auto bsaDummy = new QStandardItem( "" );

		item->appendRow( { folderItem, pathDummy, bsaDummy } );
		item->setCheckable( true );

		// Recurse through folders
		if ( children.count() ) {
			QString fullpath = ((path.isEmpty()) ? path : path + "/") + i.key();
			scan( i.value(), folderItem, fullpath );
		}

		// List files
		if ( files.count() ) {
			QHash<QString, BSA::BSAFile *>::const_iterator f;
			for ( f = files.begin(); f != files.end(); f++ ) {
				QString fullpath = path + "/" + i.key() + "/" + f.key();

				//int bytes = f.value()->size();
				//QString filesize = (bytes > 1024) ? QString::number( bytes / 1024 ) + "KB" : QString::number( bytes ) + "B";

				auto fileItem = new QStandardItem( f.key() );
				auto pathItem = new QStandardItem( fullpath );
				//auto sizeItem = new QStandardItem( "0" );
				auto bsaItem = new QStandardItem( bsaInfo.absoluteFilePath() );

				folderItem->appendRow( { fileItem, pathItem, bsaItem } );
				folderItem->setCheckable( true );
				folderItem->setCheckState( Qt::Checked );

				fileItem->setCheckable( true );
				fileItem->setCheckState( Qt::Checked );

				//emit progress( ++filesScanned );
			}
		}

		item->setCheckState( Qt::Checked );
	}

	return true;
}

bool BSA::fillModel( const BSAModel * bsaModel, const QString & folder )
{
	//filesScanned = 0;
	const BSAFolder * start = getFolder( folder );

	// One top-level row per archive, holding its folders and files
	auto archiveItem = new QStandardItem( bsaInfo.fileName() );
	archiveItem->setCheckable( true );
	archiveItem->setToolTip( bsaInfo.absoluteFilePath() );

	scan( start, archiveItem, folder );

	// Files that sit directly in the starting folder (e.g. a BA2 with no folders at all)
	if ( start && start->files.count() ) {
		QHash<QString, BSA::BSAFile *>::const_iterator f;
		for ( f = start->files.begin(); f != start->files.end(); f++ ) {
			auto fileItem = new QStandardItem( f.key() );
			auto pathItem = new QStandardItem( folder + "/" + f.key() );
			auto bsaItem = new QStandardItem( bsaInfo.absoluteFilePath() );

			fileItem->setCheckable( true );
			fileItem->setCheckState( Qt::Checked );

			archiveItem->appendRow( { fileItem, pathItem, bsaItem } );
		}
	}

	if ( archiveItem->rowCount() == 0 ) {
		delete archiveItem;
		return false;
	}

	archiveItem->setCheckState( Qt::Checked );
	bsaModel->invisibleRootItem()->appendRow( { archiveItem, new QStandardItem( "" ), new QStandardItem( bsaInfo.absoluteFilePath() ) } );

	return true;
}

BSAModel::BSAModel( QObject * parent )
	: QStandardItemModel( parent )
{

}

void BSAModel::init()
{
	setColumnCount( 3 );
	setHorizontalHeaderLabels( { "File", "Path", "BSA Path" } );
}

Qt::ItemFlags BSAModel::flags( const QModelIndex & index ) const
{
	return QStandardItemModel::flags( index ) ^ Qt::ItemIsEditable;
}

QString BSAModel::dragFolderBase()
{
	// In a Flatpak, /tmp is private to the sandbox, so files dragged out from there couldn't be
	// opened by the program they're dropped on. The app's cache folder, ~/.var/app/<id>/cache,
	// has the same path inside and outside the sandbox.
	if ( qEnvironmentVariableIsSet( "FLATPAK_ID" ) ) {
		QString cache = QStandardPaths::writableLocation( QStandardPaths::GenericCacheLocation );
		if ( !cache.isEmpty() && QDir().mkpath( cache ) )
			return cache;
	}

	return QDir::tempPath();
}

QMimeData * BSAModel::mimeData( const QModelIndexList & indexes ) const
{
	if ( !openArchives )
		return nullptr;

	if ( !dragDir )
		dragDir.reset( new QTemporaryDir( dragFolderBase() + "/bae-XXXXXX" ) );

	if ( !dragDir->isValid() ) {
		qWarning() << "Could not create a temporary folder for dragged files";
		return nullptr;
	}

	// A fresh subfolder per drag, so a file still open from an earlier drag is never overwritten
	const QString dir = dragDir->path() + "/" + QString::number( ++dragCount );

	QGuiApplication::setOverrideCursor( Qt::WaitCursor );

	QList<QUrl> urls;
	QStringList files;
	QSet<QString> done;
	for ( const QModelIndex & index : indexes ) {
		// Files only: folder rows have children, and dragging folders isn't supported
		if ( index.column() != 0 || hasChildren( index ) )
			continue;

		QString file = index.sibling( index.row(), 1 ).data().toString();
		const QString archivePath = index.sibling( index.row(), 2 ).data().toString();
		if ( file.startsWith( "/" ) )
			file.remove( 0, 1 );

		if ( done.contains( archivePath + "|" + file ) )
			continue;
		done.insert( archivePath + "|" + file );

		BSA * bsa = openArchives->value( archivePath );
		QByteArray data;
		if ( !bsa || !bsa->fileContents( file, data ) ) {
			qWarning() << "Could not extract" << file << "for dragging";
			continue;
		}

		const QString target = dir + "/" + file;
		QDir().mkpath( QFileInfo( target ).path() );

		QFile out( target );
		if ( out.open( QIODevice::WriteOnly ) && out.write( data ) == data.size() ) {
			urls.append( QUrl::fromLocalFile( target ) );
			files.append( target );
		} else
			qWarning() << "Could not write" << target;
	}

	QGuiApplication::restoreOverrideCursor();

	if ( urls.isEmpty() )
		return nullptr;

	auto mime = new QMimeData;
	mime->setUrls( urls );
#ifdef BAE_KDE_DRAG
	// Lets Dolphin and the Plasma desktop take the files without their Copy/Move/Link menu
	KdeDrag::addTo( mime, files, qobject_cast<QWidget *>( QObject::parent() ) );
#endif
	return mime;
}

QStringList BSAModel::mimeTypes() const
{
	return { "text/uri-list" };
}

Qt::DropActions BSAModel::supportedDragActions() const
{
	return Qt::CopyAction;
}


BSAProxyModel::BSAProxyModel( QObject * parent )
	: QSortFilterProxyModel( parent )
{

}

void BSAProxyModel::setFiletypes( QStringList types )
{
	filetypes = types;
}

void BSAProxyModel::setFilterByNameOnly( bool nameOnly )
{
	if ( filterByNameOnly == nameOnly )
		return;

	filterByNameOnly = nameOnly;

	invalidateFilter();
}

bool BSAProxyModel::filterAcceptsRow( int sourceRow, const QModelIndex & sourceParent ) const
{
	if ( !filterRegularExpression().pattern().isEmpty() ) {

		QModelIndex sourceIndex0 = sourceModel()->index( sourceRow, 0, sourceParent );
		QModelIndex sourceIndex1 = sourceModel()->index( sourceRow, 1, sourceParent );
		if ( sourceIndex0.isValid() ) {
			// Archive and folder rows are shown only when they contain a match, never for their own
			// name; otherwise "Filename Only" would still list folders whose names match, empty
			int c = sourceModel()->rowCount( sourceIndex0 );
			if ( c > 0 ) {
				for ( int i = 0; i < c; ++i ) {
					if ( filterAcceptsRow( i, sourceIndex0 ) )
						return true;
				}
				return false;
			}

			QString key0 = sourceModel()->data( sourceIndex0, filterRole() ).toString();
			QString key1 = sourceModel()->data( sourceIndex1, filterRole() ).toString();

			bool typeMatch = true;
			if ( filetypes.count() ) {
				typeMatch = false;
				for ( auto f : filetypes ) {
					typeMatch |= key1.endsWith( f );
				}
			}

			bool stringMatch = (filterByNameOnly) ? key0.contains( filterRegularExpression() ) : key1.contains( filterRegularExpression() );

			return typeMatch && stringMatch;
		}
	}

	return QSortFilterProxyModel::filterAcceptsRow( sourceRow, sourceParent );
}

bool BSAProxyModel::lessThan( const QModelIndex & left, const QModelIndex & right ) const
{
	QString leftString = sourceModel()->data( left ).toString();
	QString rightString = sourceModel()->data( right ).toString();

	// Folders (rows with children) sort before files
	QModelIndex leftChild = sourceModel()->index( 0, 0, left );
	QModelIndex rightChild = sourceModel()->index( 0, 0, right );

	if ( !leftChild.isValid() && rightChild.isValid() )
		return false;

	if ( leftChild.isValid() && !rightChild.isValid() )
		return true;

	return leftString < rightString;
}
