#include "kdedrag.h"

#include <QApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QWidget>

// Ark's drag formats: the D-Bus name and object path that Dolphin and Plasma call back
static const QString serviceFormat = QStringLiteral( "application/x-kde-ark-dndextract-service" );
static const QString pathFormat = QStringLiteral( "application/x-kde-ark-dndextract-path" );

//! How many drags are remembered. The call normally comes straight after the drop, but a
//! slow one shouldn't find its files gone because another drag has started.
static const int keptDrags = 4;

static QString dragPath( int drag )
{
	return QStringLiteral( "/BAE/Drag/%1" ).arg( drag );
}

KdeDrag * KdeDrag::instance()
{
	static KdeDrag * drag = nullptr;
	if ( !drag ) {
		drag = new KdeDrag;
		drag->setParent( qApp );
	}
	return drag;
}

void KdeDrag::addTo( QMimeData * mime, const QStringList & files, QWidget * window )
{
	QDBusConnection bus = QDBusConnection::sessionBus();
	if ( !mime || files.isEmpty() || !bus.isConnected() )
		return;

	KdeDrag * self = instance();

	// Each drag gets its own object path, so a late call can't copy a newer drag's files
	const QString path = dragPath( ++self->dragCount );
	if ( !bus.registerObject( path, self, QDBusConnection::ExportScriptableSlots ) ) {
		qWarning() << "Could not register" << path << "on D-Bus; KDE will show its drop menu";
		return;
	}
	self->drags.insert( path, { files, window } );

	const QString old = dragPath( self->dragCount - keptDrags );
	if ( self->drags.remove( old ) )
		bus.unregisterObject( old );

	mime->setData( serviceFormat, bus.baseService().toUtf8() );
	mime->setData( pathFormat, path.toUtf8() );
}

void KdeDrag::extractSelectedFilesTo( const QString & path )
{
	if ( !calledFromDBus() )
		return;

	const auto drag = drags.constFind( message().path() );
	if ( drag == drags.constEnd() )
		return;

	// Dolphin waits for this call to return, so the files are copied afterwards: a question
	// about replacing a file would otherwise freeze Dolphin until it was answered
	const Drag dropped = *drag;
	QTimer::singleShot( 0, this, [this, dropped, path]() { copyFiles( dropped, path ); } );
}

//! The local folder that was dropped into, or an empty string if it isn't one
static QString localFolder( const QString & target )
{
	QString path;
	const QUrl url( target );

	if ( target.startsWith( '/' ) )
		path = target;
	else if ( url.isLocalFile() )
		path = url.toLocalFile();
	else if ( url.scheme() == QLatin1String( "desktop" ) )
		path = QStandardPaths::writableLocation( QStandardPaths::DesktopLocation ) + url.path();

	if ( path.isEmpty() )
		return {};

	const QFileInfo info( path );
	if ( info.isDir() )
		return info.absoluteFilePath();
	// Dropped onto a file, such as a program or launcher: put the files beside it
	if ( info.isFile() )
		return info.absolutePath();

	return {};
}

//! Copies a file, returning an empty string or why it failed
static QString copyFile( const QString & source, const QString & dest )
{
	QFile in( source );
	if ( !in.open( QIODevice::ReadOnly ) )
		return in.errorString();

	// QSaveFile writes to a temporary file and only replaces dest once all of it is written,
	// so a failed copy never leaves a half-written file or destroys the one being replaced
	QSaveFile out( dest );
	if ( !out.open( QIODevice::WriteOnly ) )
		return out.errorString();

	while ( !in.atEnd() ) {
		const QByteArray chunk = in.read( 1 << 20 );
		if ( chunk.isEmpty() )
			return in.errorString();
		if ( out.write( chunk ) != chunk.size() )
			return out.errorString();
	}

	if ( !out.commit() )
		return out.errorString();

	return {};
}

void KdeDrag::copyFiles( const Drag & drag, const QString & target )
{
	QWidget * window = drag.window;

	const QString folder = localFolder( target );
	if ( folder.isEmpty() ) {
		QMessageBox box( QMessageBox::Warning, tr( "Can't Drop Here" ),
			tr( "B.A.E. can only drop files into folders on this computer, not %1.\n\n"
				"Drop them into a local folder, or use Extract." ).arg( target ),
			QMessageBox::Ok, window );
		box.setTextFormat( Qt::PlainText );
		box.exec();
		return;
	}

	enum { Ask, ReplaceAll, SkipAll } existing = Ask;
	QStringList errors;

	QGuiApplication::setOverrideCursor( Qt::WaitCursor );

	for ( int i = 0; i < drag.files.size(); i++ ) {
		const QString & source = drag.files.at( i );
		const QString name = QFileInfo( source ).fileName();
		const QString dest = folder + "/" + name;
		const QFileInfo destInfo( dest );

		if ( destInfo.exists() ) {
			// Dropped back into the temporary folder the drag came from
			if ( destInfo.canonicalFilePath() == QFileInfo( source ).canonicalFilePath() )
				continue;

			if ( destInfo.isDir() ) {
				errors << tr( "%1: a folder with that name is already there" ).arg( name );
				continue;
			}

			if ( existing == SkipAll )
				continue;

			if ( existing == Ask ) {
				const bool more = i < drag.files.size() - 1;

				QMessageBox box( QMessageBox::Question, tr( "File Already Exists" ),
					tr( "%1 is already in %2.\n\nReplace it with the file from the archive?" )
						.arg( name, QDir::toNativeSeparators( folder ) ),
					QMessageBox::NoButton, window );
				box.setTextFormat( Qt::PlainText );
				QPushButton * replace = box.addButton( tr( "Replace" ), QMessageBox::AcceptRole );
				QPushButton * replaceAll = more ? box.addButton( tr( "Replace All" ), QMessageBox::AcceptRole ) : nullptr;
				QPushButton * skip = box.addButton( tr( "Skip" ), QMessageBox::RejectRole );
				QPushButton * skipAll = more ? box.addButton( tr( "Skip All" ), QMessageBox::RejectRole ) : nullptr;
				QPushButton * cancel = more ? box.addButton( QMessageBox::Cancel ) : nullptr;
				box.setDefaultButton( replace );
				box.setEscapeButton( cancel ? cancel : skip );

				// The drop happened in another program, so BAE's window may be behind it
				if ( window ) {
					window->raise();
					window->activateWindow();
				}

				QGuiApplication::restoreOverrideCursor();
				box.exec();
				QGuiApplication::setOverrideCursor( Qt::WaitCursor );

				QAbstractButton * answer = box.clickedButton();
				if ( !answer || answer == cancel )
					break;
				if ( answer == skip )
					continue;
				if ( answer == skipAll ) {
					existing = SkipAll;
					continue;
				}
				if ( answer == replaceAll )
					existing = ReplaceAll;
			}
		}

		const QString error = copyFile( source, dest );
		if ( !error.isEmpty() )
			errors << name + ": " + error;
	}

	QGuiApplication::restoreOverrideCursor();

	if ( !errors.isEmpty() ) {
		// A few errors are listed in the message; a long list goes under Show Details
		const int listed = 8;
		QString text = tr( "Could not copy to %1:" ).arg( QDir::toNativeSeparators( folder ) )
			+ "\n\n" + errors.mid( 0, listed ).join( '\n' );
		if ( errors.size() > listed )
			text += "\n" + tr( "...and %1 more" ).arg( errors.size() - listed );

		QMessageBox box( QMessageBox::Warning, tr( "Drop Failed" ), text, QMessageBox::Ok, window );
		box.setTextFormat( Qt::PlainText );
		if ( errors.size() > listed )
			box.setDetailedText( errors.join( '\n' ) );
		box.exec();
	}
}
