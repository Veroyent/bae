###############################
## BUILD OPTIONS
###############################

TEMPLATE = app
TARGET = bae

QT += core gui widgets

CONFIG += c++11 zlib lz4

INCLUDEPATH += src lib

CONFIG(debug, debug|release) {
	# Debug Options
	BUILD = debug
	CONFIG += console
}

###############################
## PROJECT SCOPES
###############################

SOURCES += \
	src/main.cpp \
	src/mainwindow.cpp \
	src/archive.cpp \
	src/bsa.cpp \
	src/progressdialog.cpp

HEADERS += \
	src/mainwindow.h \
	src/archive.h \
	src/bsa.h \
	src/progressdialog.h \
	lib/dds.h

FORMS += ui/mainwindow.ui \
	ui/progressdialog.ui

# Windows executable icon. Qt also uses it for the title bar and taskbar,
# so no image format plugin is needed at runtime.
RC_ICONS = res/bae.ico


###############################
## DEPENDENCY SCOPES
###############################

zlib {
	INCLUDEPATH += lib/zlib

	HEADERS += \
		lib/zlib/crc32.h \
		lib/zlib/deflate.h \
		lib/zlib/gzguts.h \
		lib/zlib/inffast.h \
		lib/zlib/inffixed.h \
		lib/zlib/inflate.h \
		lib/zlib/inftrees.h \
		lib/zlib/trees.h \
		lib/zlib/zconf.h \
		lib/zlib/zlib.h \
		lib/zlib/zutil.h

	SOURCES += \
		lib/zlib/adler32.c \
		lib/zlib/compress.c \
		lib/zlib/crc32.c \
		lib/zlib/deflate.c \
		lib/zlib/gzclose.c \
		lib/zlib/gzlib.c \
		lib/zlib/gzread.c \
		lib/zlib/gzwrite.c \
		lib/zlib/infback.c \
		lib/zlib/inffast.c \
		lib/zlib/inflate.c \
		lib/zlib/inftrees.c \
		lib/zlib/trees.c \
		lib/zlib/uncompr.c \
		lib/zlib/zutil.c
}

lz4 {
	# Starfield v3 BA2s use LZ4 blocks; Skyrim SE BSAs use LZ4 frames.
	# LZ4 is compiled through src/lz4_all.c: qmake drops .c files that other sources
	# #include, so listing LZ4's own .c files here would leave symbols unresolved.
	HEADERS += \
		lib/lz4/lib/lz4.h \
		lib/lz4/lib/lz4frame.h

	SOURCES += \
		src/lz4_all.c
}

###############################
## COMPILER SCOPES
###############################

*msvc* {
	# So VCProj Filters do not flatten headers/source
	CONFIG -= flat

	# COMPILER FLAGS

	#  Optimization flags
	#QMAKE_CXXFLAGS_RELEASE *= -O2
	#  Multithreaded compiling for Visual Studio
	#QMAKE_CXXFLAGS += -MP
}

*-g++ {

	# COMPILER FLAGS

	#  Optimization flags
	QMAKE_CXXFLAGS_DEBUG -= -O0 -g
	QMAKE_CXXFLAGS_DEBUG *= -Og -g3
	QMAKE_CXXFLAGS_RELEASE *= -O3 -mfpmath=sse

	# C++11 Support
	QMAKE_CXXFLAGS_RELEASE *= -std=c++11

	#  Extension flags
	QMAKE_CXXFLAGS_RELEASE *= -msse2 -msse
}
