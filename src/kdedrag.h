#ifndef KDEDRAG_H
#define KDEDRAG_H

#include <QDBusContext>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QStringList>

class QMimeData;
class QWidget;

/*! Drops into KDE's Dolphin and Plasma desktop without their Copy/Move/Link menu.
 *
 * KDE shows that menu for any dropped file it could copy, move or link, whatever actions
 * the drag offers. Ark avoids it with a D-Bus protocol of its own, which BAE speaks too:
 * the drag carries BAE's D-Bus address, and Dolphin or the desktop calls back to say where
 * the files were dropped. BAE then copies them there.
 *
 * Drags still carry the files' URLs, so other programs (browsers, GNOME Files, editors)
 * work as before. Inside a Flatpak nothing extra is needed: the sandbox's D-Bus proxy lets
 * other programs call BAE and lets BAE reply.
 */
class KdeDrag : public QObject, protected QDBusContext
{
	Q_OBJECT
	Q_CLASSINFO( "D-Bus Interface", "org.kde.ark.DndExtract" )

public:
	//! Adds KDE's drag formats to a drag of files already extracted to a temporary folder.
	//! window is where questions and errors are shown. Does nothing without a session bus.
	static void addTo( QMimeData * mime, const QStringList & files, QWidget * window );

public Q_SLOTS:
	//! Called over D-Bus by Dolphin or the Plasma desktop when the files are dropped.
	//! path is a local folder, or a URL such as desktop:/ for places that aren't one.
	Q_SCRIPTABLE void extractSelectedFilesTo( const QString & path );

private:
	KdeDrag() = default;
	static KdeDrag * instance();

	struct Drag
	{
		QStringList files;
		QPointer<QWidget> window;
	};

	//! Copies the dropped files into the folder, asking before replacing any
	void copyFiles( const Drag & drag, const QString & target );

	//! Recent drags, keyed by their D-Bus object path
	QHash<QString, Drag> drags;
	int dragCount = 0;
};

#endif // KDEDRAG_H
