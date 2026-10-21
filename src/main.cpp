#include "mainwindow.h"

#include <QApplication>
#include <QFileInfo>
#include <QIcon>
#include <QRegularExpression>
#include <QStack>
#include <QCommandLineParser>

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);

#ifndef Q_OS_WIN
	// Windows takes the icon from the executable (RC_ICONS). Elsewhere it is set here, and the
	// desktop entry is named so Wayland compositors (e.g. KDE Plasma) can show its icon too
	a.setWindowIcon( QIcon( ":/bae.png" ) );
	// In a Flatpak the desktop file is named after the app ID
	a.setDesktopFileName( qEnvironmentVariable( "FLATPAK_ID", "bae" ) );
#endif

	QStack<QString> files;

	// Command Line setup
	QCommandLineParser parser;
	// Process options
	parser.process( a );

	int incorrectFiles = 0;
	// Files were passed
	for ( const QString & arg : parser.positionalArguments() ) {
		QFileInfo finfo( arg );

		QRegularExpression ext( "^(bsa|ba2)$", QRegularExpression::CaseInsensitiveOption );
		if ( finfo.exists() && finfo.suffix().contains( ext ) ) {
			files.push( arg );
		} else {
			incorrectFiles++;
		}
	}

    MainWindow w;

	a.setApplicationName( "Bethesda Archive Extractor" );
	a.setApplicationDisplayName( "B.A.E." );
#ifdef BAE_VERSION
	a.setApplicationVersion( BAE_VERSION );
#endif

    w.show();

	if ( files.count() && !incorrectFiles ) {
		w.openFile( files.pop() );

		while ( !files.isEmpty()  ) {
			w.appendFile( files.pop() );
		}
	} else if ( incorrectFiles ) {
		// Incorrect files passed
		return 0;
	}

    return a.exec();
}
