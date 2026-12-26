###############################
## BUILD OPTIONS
###############################

TEMPLATE = app
TARGET = bae

# Shown in the About window; on Windows also in the .exe's Properties > Details
VERSION = 0.12.0
DEFINES += BAE_VERSION=\\\"$$VERSION\\\"
QMAKE_TARGET_PRODUCT = "B.A.E."
QMAKE_TARGET_DESCRIPTION = "Bethesda Archive Extractor"

QT += core gui widgets

# Builds with Qt 5.15 (Windows, AppImage) or Qt 6 (Flatpak); Qt 6 needs C++17
CONFIG += c++17 zlib lz4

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

# The icon as a PNG, for the About window and, on other platforms, the window icon
# (PNG support is built into Qt, so this needs no plugin either)
RESOURCES += res/bae.qrc

!win32 {
	HEADERS += lib/dxgi_compat.h
}

# Linux: "make install" adds BAE to the application menu, with its icon and a
# file association for .bsa/.ba2. Default prefix is ~/.local (no root needed):
#   qmake-qt5 && make -j && make install && update-mime-database ~/.local/share/mime
unix:!macx {
	isEmpty( PREFIX ): PREFIX = $$(HOME)/.local

	target.path = $$PREFIX/bin

	# The menu entry gets the full path to bae, so it works whatever the session's PATH is
	QMAKE_SUBSTITUTES += res/linux/bae.desktop.in
	desktop.path = $$PREFIX/share/applications
	desktop.files = $$OUT_PWD/res/linux/bae.desktop

	icon.path = $$PREFIX/share/icons/hicolor/256x256/apps
	icon.files = res/bae.png

	mime.path = $$PREFIX/share/mime/packages
	mime.files = res/linux/bae-mime.xml

	INSTALLS += target desktop icon mime
}

# Linux: KDE's Dolphin and Plasma desktop show a Copy/Move/Link menu for every file dropped
# on them. Dragging out of BAE avoids it the way Ark does, over D-Bus (QtDBus is part of qtbase)
unix:!macx:qtHaveModule( dbus ) {
	QT += dbus
	DEFINES += BAE_KDE_DRAG
	HEADERS += src/kdedrag.h
	SOURCES += src/kdedrag.cpp
}


###############################
## DEPENDENCY SCOPES
###############################

zlib {
	INCLUDEPATH += lib/zlib

	# zlib's gz*.c (reading and writing .gz files) are left out: BAE doesn't use them, and with
	# no configure step they call read()/lseek()/close() undeclared, which GCC 14 and later reject
	HEADERS += \
		lib/zlib/crc32.h \
		lib/zlib/deflate.h \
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
	QMAKE_CXXFLAGS_RELEASE *= -O3

	#  The only C files are the bundled libraries (zlib, LZ4). zlib's old-style C floods the
	#  build log with warnings, hiding anything useful; errors are still reported.
	QMAKE_CFLAGS_WARN_ON = -w

	#  Extension flags (x86 only; they don't exist on ARM)
	contains( QT_ARCH, x86_64 )|contains( QT_ARCH, i386 ) {
		QMAKE_CXXFLAGS_RELEASE *= -mfpmath=sse -msse2 -msse
	}
}
