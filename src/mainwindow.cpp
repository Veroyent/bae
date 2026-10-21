#include "mainwindow.h"
#include "ui_mainwindow.h"

#include "progressdialog.h"
#include "archive.h"
#include "bsa.h"

#include <QDebug>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
#include <QRegularExpression>
#include <QStatusBar>
#include <QUrl>

#include <functional>

//! The local files in a drag with one of the given extensions, in the order they were dragged
static QStringList filesInDrag( const QMimeData * mime, const QStringList & suffixes )
{
	QStringList files;
	if ( !mime || !mime->hasUrls() )
		return files;

	for ( const QUrl & url : mime->urls() ) {
		if ( !url.isLocalFile() )
			continue;

		QFileInfo info( url.toLocalFile() );
		if ( info.isFile() && suffixes.contains( info.suffix().toLower() ) )
			files.append( info.absoluteFilePath() );
	}

	return files;
}

static QStringList archivesInDrag( const QMimeData * mime )
{
	return filesInDrag( mime, { "bsa", "ba2" } );
}

//! Filter lists (.txt) in a drag
static QStringList filterListsInDrag( const QMimeData * mime )
{
	return filesInDrag( mime, { "txt" } );
}

//! The filter box's text as a case-insensitive pattern that can match any part of a name; * and ? are wildcards
static QRegularExpression filterBoxPattern( const QString & text )
{
	QString regex;
	for ( const QChar c : text ) {
		if ( c == '*' )
			regex += ".*";
		else if ( c == '?' )
			regex += '.';
		else
			regex += QRegularExpression::escape( QString( c ) );
	}
	return QRegularExpression( regex, QRegularExpression::CaseInsensitiveOption );
}

//! One line of a filter list
struct FileFilter
{
	QRegularExpression pattern;
	bool fullPath; //!< Matched against the whole path (the line contains a slash) rather than each name in it
};

/*! Reads a filter list: one pattern per line; blank lines and lines starting with # are ignored.
 * "*" matches anything, "^" and "$" anchor the start and end, and otherwise a pattern can match
 * any part of a name. A pattern is tried against the file name and each folder name in its path,
 * or against the whole path when it contains a slash (e.g. "textures/dlc01").
 */
static QList<FileFilter> readFilterList( const QString & path, QString * error )
{
	QList<FileFilter> filters;

	QFile f( path );
	if ( !f.open( QIODevice::ReadOnly ) ) {
		*error = f.errorString();
		return filters;
	}

	// UTF-8 (Notepad's default) or Windows-1252, the same rules as archive names
	QString text = decodeArchiveText( f.readAll() );
	if ( text.startsWith( QChar( 0xFEFF ) ) )
		text.remove( 0, 1 );

	for ( QString line : text.split( QRegularExpression( "[\r\n]" ) ) ) {
		line = line.trimmed();
		if ( line.isEmpty() || line.startsWith( '#' ) )
			continue;

		line.replace( '\\', '/' );

		bool start = line.startsWith( '^' );
		bool end = line.endsWith( '$' ) && line.length() > (start ? 1 : 0);
		QString body = line.mid( start ? 1 : 0 );
		body.chop( end ? 1 : 0 );
		if ( body.isEmpty() )
			continue;

		// Everything is literal except "*", which matches anything
		QStringList parts = body.split( '*' );
		for ( QString & part : parts )
			part = QRegularExpression::escape( part );
		QString regex = parts.join( ".*" );

		QString full = (start ? "^" : "") + regex + (end ? "$" : "");
		filters.append( { QRegularExpression( full, QRegularExpression::CaseInsensitiveOption ), body.contains( '/' ) } );
	}

	return filters;
}

//! Whether a file (its path inside the archive, e.g. "textures/dlc01/x.dds") matches any filter
static bool matchesFilters( const QString & path, const QList<FileFilter> & filters )
{
	const QStringList names = path.split( '/', Qt::SkipEmptyParts );
	const QString trimmedPath = names.join( '/' );

	for ( const FileFilter & filter : filters ) {
		if ( filter.fullPath ) {
			if ( filter.pattern.match( trimmedPath ).hasMatch() )
				return true;
		} else {
			for ( const QString & name : names ) {
				if ( filter.pattern.match( name ).hasMatch() )
					return true;
			}
		}
	}
	return false;
}

/*! Ticks the files for which keep() is true and unticks the rest, then gives each folder and archive
 * row the state its contents add up to. Returns that state; ticked is incremented per ticked file.
 */
static Qt::CheckState setChecks( QStandardItem * item, const std::function<bool( QStandardItem * )> & keep, int & ticked )
{
	if ( !item->hasChildren() ) {
		bool on = keep( item );
		ticked += on;
		item->setCheckState( on ? Qt::Checked : Qt::Unchecked );
		return item->checkState();
	}

	bool any = false, all = true;
	for ( int i = 0; i < item->rowCount(); i++ ) {
		Qt::CheckState state = setChecks( item->child( i, 0 ), keep, ticked );
		any |= state != Qt::Unchecked;
		all &= state == Qt::Checked;
	}

	Qt::CheckState state = all ? Qt::Checked : (any ? Qt::PartiallyChecked : Qt::Unchecked);
	if ( item->model() && item != item->model()->invisibleRootItem() )
		item->setCheckState( state );
	return state;
}

MainWindow::MainWindow( QWidget *parent )
	: QMainWindow( parent ), ui( new Ui::MainWindow )
{
	ui->setupUi( this );

	ui->mainToolBar->hide();

	// Archives can be dropped anywhere on the window
	setAcceptDrops( true );

	archiveView = ui->treeView;

	// Files can be dragged out of the tree; Ctrl/Shift-click to drag several.
	// The checkboxes are only for the Extract button.
	archiveView->setSelectionMode( QAbstractItemView::ExtendedSelection );
	archiveView->setDragDropMode( QAbstractItemView::DragOnly );
	archiveView->setDefaultDropAction( Qt::CopyAction );

	archiveModel = new BSAModel( this );
	archiveModel->setArchives( &bsaHash );
	archiveProxyModel = new BSAProxyModel( this );

	// Empty Model for swapping out before model fill
	emptyModel = new QStandardItemModel( this );

	// View
	// DO NOT SET THESE HERE
	//archiveView->setModel( archiveProxyModel );
	//archiveView->setSortingEnabled( true );

	progDlg = new ProgressDialog( this );

	connect( ui->aOpenFile, &QAction::triggered, this, &MainWindow::openDlg );

	connect( ui->btnExtract, &QPushButton::pressed, this, &MainWindow::extract );

	connect( ui->btnSelectAll, &QPushButton::pressed, [this]() {
		setFileChecks( []( QStandardItem * ) { return true; } );
	} );

	connect( ui->btnSelectNone, &QPushButton::pressed, [this]() {
		setFileChecks( []( QStandardItem * ) { return false; } );
	} );

	connect( ui->aAbout, &QAction::triggered, this, &MainWindow::showAbout );
	connect( ui->aAboutQt, &QAction::triggered, qApp, &QApplication::aboutQt );

	connect( ui->aSelectFromList, &QAction::triggered, [this]() {
		QString list = QFileDialog::getOpenFileName( this, tr( "Select Files from List" ), "", tr( "Filter lists (*.txt);;All files (*)" ) );
		if ( !list.isEmpty() )
			applyFilterLists( { list } );
	} );

	connect( progDlg, &ProgressDialog::cancel, this, &MainWindow::cancelExtract );

	// Filter: re-filter shortly after typing stops, so large archives don't re-filter on every key
	filterTimer = new QTimer( this );
	filterTimer->setSingleShot( true );
	filterTimer->setInterval( 250 );
	connect( ui->txtFilter, &QLineEdit::textChanged, filterTimer, static_cast<void (QTimer::*)()>( &QTimer::start ) );
	connect( filterTimer, &QTimer::timeout, this, &MainWindow::applyFilter );

	connect( ui->chkFilenameOnly, &QCheckBox::toggled, [this]( bool nameOnly ) {
		archiveProxyModel->setFilterByNameOnly( nameOnly );
		expandForFilter();
	} );

	updateTitle();
}

MainWindow::~MainWindow()
{
	qDeleteAll( handlers );
	delete ui;
}

void MainWindow::applyFilter()
{
	// Paths in the tree use forward slashes; accept backslashes too
	QString text = ui->txtFilter->text().trimmed();
	text.replace( "\\", "/" );

	archiveProxyModel->setFilterRegularExpression( text.isEmpty() ? QRegularExpression() : filterBoxPattern( text ) );

	expandForFilter();
}

void MainWindow::expandForFilter()
{
	// Show every match while filtering; otherwise just each archive's top-level folders
	if ( ui->txtFilter->text().trimmed().isEmpty() ) {
		archiveView->collapseAll();
		archiveView->expandToDepth( 0 );
	} else {
		archiveView->expandAll();
	}
}

void MainWindow::showAbout()
{
	QString version = QCoreApplication::applicationVersion();
	if ( version.endsWith( ".0" ) )
		version.chop( 2 );

	const QString text = tr(
		"<h3>B.A.E. &ndash; Bethesda Archive Extractor</h3>"
		"<p>Version %1 (unofficial build)</p>"
		"<p>Opens and extracts BSA and BA2 archives from Morrowind, Oblivion, Fallout 3, "
		"Fallout: New Vegas, Skyrim, Skyrim Special Edition, Fallout 4 (including the "
		"next-gen update), Fallout 76 and Starfield.</p>"
		"<p>Originally created by jonwd7 (hexabit).<br>"
		"Archive reading is based on <a href=\"https://github.com/niftools/nifskope\">NifSkope</a>, "
		"&copy; NIF File Format Library and Tools, BSD licence.</p>"
		"<p>Uses <a href=\"https://www.qt.io\">Qt</a> %2 (LGPL v3), "
		"<a href=\"https://zlib.net\">zlib</a> &copy; Jean-loup Gailly and Mark Adler, and "
		"<a href=\"https://lz4.org\">LZ4</a> &copy; Yann Collet (BSD licence).</p>"
	).arg( version.toHtmlEscaped(), QString( qVersion() ) );

	QMessageBox box( this );
	box.setWindowTitle( tr( "About B.A.E." ) );
	box.setTextFormat( Qt::RichText );
	box.setText( text );
	box.setIconPixmap( QPixmap( ":/bae.png" ).scaled( 64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
	box.exec();
}

void MainWindow::updateTitle()
{
	// The application name is appended by Qt, e.g. "Skyrim - Meshes0.bsa and 1 other file - B.A.E."
	if ( openedArchives.isEmpty() ) {
		setWindowTitle( QString() );
		return;
	}

	QString first = QFileInfo( openedArchives.first() ).fileName();
	int others = openedArchives.count() - 1;

	if ( others == 0 )
		setWindowTitle( first );
	else
		setWindowTitle( QString( "%1 and %2 other %3" ).arg( first ).arg( others ).arg( others == 1 ? "file" : "files" ) );
}

void MainWindow::openDlg()
{
	QStringList files = QFileDialog::getOpenFileNames( this, tr( "Open File" ), "", "All Files (*.bsa *.ba2);;BSA (*.bsa);;BA2 (*.ba2)" );
	if ( files.count() ) {

		openFile( files.takeFirst() );

		while ( files.count() > 0 ) {
			appendFile( files.takeFirst() );
		}
	}

}

void MainWindow::dragEnterEvent( QDragEnterEvent * event )
{
	// Archives to open, or filter lists (.txt) to select files with.
	// Always copy: accepting a "move" from Explorer could make it delete the original file.
	bool wanted = !archivesInDrag( event->mimeData() ).isEmpty() || !filterListsInDrag( event->mimeData() ).isEmpty();
	if ( (event->possibleActions() & Qt::CopyAction) && wanted ) {
		event->setDropAction( Qt::CopyAction );
		event->accept();
	}
}

void MainWindow::dropEvent( QDropEvent * event )
{
	QStringList files = archivesInDrag( event->mimeData() );
	QStringList lists = filterListsInDrag( event->mimeData() );
	if ( (files.isEmpty() && lists.isEmpty()) || !(event->possibleActions() & Qt::CopyAction) )
		return;

	event->setDropAction( Qt::CopyAction );
	event->accept();

	// Archives first, so a filter list dropped with them applies to them
	if ( !files.isEmpty() ) {
		openFile( files.takeFirst() );

		while ( files.count() > 0 ) {
			appendFile( files.takeFirst() );
		}
	}

	if ( !lists.isEmpty() )
		applyFilterLists( lists );
}

int MainWindow::setFileChecks( const std::function<bool( QStandardItem * )> & keep )
{
	// Changing check states one at a time makes itemChanged() cascade through every parent,
	// which is very slow on large archives. Set them all with signals off, then repaint.
	// Sorting and filtering don't depend on check states, so the proxy model needs no update.
	int ticked = 0;
	const bool wasBlocked = archiveModel->blockSignals( true );
	setChecks( archiveModel->invisibleRootItem(), keep, ticked );
	archiveModel->blockSignals( wasBlocked );
	archiveView->viewport()->update();
	return ticked;
}

void MainWindow::applyFilterLists( const QStringList & lists )
{
	QList<FileFilter> filters;
	for ( const QString & list : lists ) {
		QString error;
		filters += readFilterList( list, &error );
		if ( !error.isEmpty() ) {
			statusBar()->showMessage( tr( "Could not read %1: %2" ).arg( QFileInfo( list ).fileName(), error ), 10000 );
			return;
		}
	}

	const QString name = lists.count() == 1 ? QFileInfo( lists.first() ).fileName() : tr( "The filter lists" );

	if ( openedArchives.isEmpty() ) {
		statusBar()->showMessage( tr( "Open an archive first, then drop %1 on the window to select files." ).arg( name ), 10000 );
		return;
	}

	if ( filters.isEmpty() ) {
		statusBar()->showMessage( tr( "%1 has no patterns in it, so the selection wasn't changed." ).arg( name ), 10000 );
		return;
	}

	int total = 0;
	int ticked = setFileChecks( [&]( QStandardItem * file ) {
		total++;
		QString path = file->parent()->child( file->row(), 1 )->text();
		return matchesFilters( path, filters );
	} );

	statusBar()->showMessage( tr( "%1 selected %2 of %3 files." ).arg( name ).arg( ticked ).arg( total ), 10000 );
}

void MainWindow::recurseModel( QStandardItem * item, QList<QStandardItem *> & itemList )
{
	if ( !item->parent() || (item->hasChildren() && item->checkState() != Qt::Unchecked) ) {
		bool result = false;
		for ( int i = 0; i < item->rowCount(); i++ ) {
			auto child = item->child( i, 0 );
			if ( child->checkState() != Qt::Unchecked ) {
				if ( !child->hasChildren() ) {
					itemList.append( item->child( i, 1 ) );
					result |= true;
				} else {
					recurseModel( child, itemList );
				}
			}
		}
	}
}

void MainWindow::cancelExtract()
{
	process = false;
}

void MainWindow::extract()
{
	QList<QStandardItem *> itemList;
	recurseModel( archiveModel->invisibleRootItem(), itemList );

	if ( !itemList.count() )
		return;

	QString dir = QFileDialog::getExistingDirectory( this, tr( "Select Folder" ),
		"", QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
		);

	// Cancelled: without this, files were written to the root of the current drive
	if ( dir.isEmpty() )
		return;

	progDlg->start( itemList.count() );

	int done = 0;
	int extracted = 0;
	process = true;

	for ( auto i : itemList ) {
		if ( !process )
			break;

		auto file = i->index().data( Qt::EditRole ).toString();
		if ( file.startsWith( "/" ) )
			file.remove( 0, 1 );

		auto bsaPath = i->index().sibling( i->row(), 2 ).data( Qt::EditRole ).toString();
		const QString archiveName = QFileInfo( bsaPath ).fileName();

		// Each failure is logged and extraction carries on with the next file
		QString error;
		auto bsa = bsaHash.value( bsaPath );
		QByteArray data;

		if ( !bsa || !bsa->hasFile( file ) ) {
			error = tr( "not found in %1" ).arg( archiveName );
		} else if ( !bsa->fileContents( file, data ) ) {
			error = tr( "could not be read from %1 (the data may be damaged or in an unsupported format)" ).arg( archiveName );
		} else {
			QFile f( dir + "/" + file );
			QString folder = QFileInfo( f ).path();

			if ( !QDir().mkpath( folder ) ) {
				error = tr( "could not create the folder %1" ).arg( QDir::toNativeSeparators( folder ) );
			} else if ( !f.open( QIODevice::WriteOnly ) ) {
				error = tr( "could not be saved (%1)" ).arg( f.errorString() );
			} else if ( f.write( data ) != data.size() || !f.flush() ) {
				error = tr( "could not be saved (%1)" ).arg( f.errorString() );
				f.close();
				f.remove();  // Don't leave a truncated file behind
			} else {
				f.close();
				extracted++;
			}
		}

		if ( !error.isEmpty() )
			progDlg->addError( QDir::toNativeSeparators( file ) + ": " + error );

		progDlg->setNumFiles( ++done );
		qApp->processEvents();
	}

	progDlg->finish( extracted, itemList.count(), !process );
}

void MainWindow::openFile( const QString & file )
{
	// Clear models and connections
	archiveModel->clear();
	archiveProxyModel->setSourceModel( emptyModel );
	archiveView->setModel( emptyModel );
	archiveView->setSortingEnabled( false );
	disconnect( archiveModel, &BSAModel::itemChanged, this, &MainWindow::itemChanged );

	archiveModel->init();
	setWindowFilePath( file );

	// Close the previously opened archives (this also releases their files)
	bsaHash.clear();
	openedArchives.clear();
	qDeleteAll( handlers );
	handlers.clear();

	appendFile( file );
	updateTitle();
}

void MainWindow::appendFile( const QString & file )
{
	// Already open
	if ( bsaHash.contains( QFileInfo( file ).absoluteFilePath() ) )
		return;

	auto handler = ArchiveHandler::openArchive( file );
	auto bsa = handler ? handler->getArchive<BSA *>() : nullptr;
	if ( !bsa ) {
		qWarning() << "Could not open" << file;
		delete handler;
		return;
	}

	archiveProxyModel->setSourceModel( emptyModel );
	archiveView->setModel( emptyModel );
	archiveView->setSortingEnabled( false );
	disconnect( archiveModel, &BSAModel::itemChanged, this, &MainWindow::itemChanged );

	handlers.append( handler );
	bsaHash.insert( bsa->path(), bsa );
	openedArchives.append( bsa->path() );

	// Populate model from BSA: one top-level row for this archive
	bsa->fillModel( archiveModel );

	if ( archiveModel->rowCount() > 0 ) {
		// Set proxy and view only after filling source model
		archiveProxyModel->setSourceModel( archiveModel );
		archiveView->setModel( archiveProxyModel );
		archiveView->setSortingEnabled( true );

		connect( archiveModel, &BSAModel::itemChanged, this, &MainWindow::itemChanged );

		archiveView->hideColumn( 1 );
		archiveView->hideColumn( 2 );
		archiveView->setColumnWidth( 0, 300 );
		//archiveView->setColumnWidth( 2, 50 );

		// Sort proxy after model/view is populated, then apply any filter already typed
		archiveProxyModel->sort( 0, Qt::AscendingOrder );
		applyFilter();
	}

	updateTitle();
}

void MainWindow::itemChanged( QStandardItem * item )
{
	// TODO: This is absolutely terrible and I should write a custom model to handle this
	//	It causes an exponential explosion in time it takes based on row count

	auto p = item->parent();
	auto chk = item->checkState();

	// Propagate partial checks upwards
	if ( chk == Qt::PartiallyChecked && (p && p->checkState() != Qt::PartiallyChecked) ) {
		p->setCheckState( Qt::PartiallyChecked );
		return;
	}

	// Check parent if all children checked
	if ( chk == Qt::Checked && p && p->checkState() == Qt::PartiallyChecked ) {
		bool allChecked = true;
		for ( int i = 0; i < p->rowCount(); i++ ) {
			auto c = p->child( i, 0 );
			allChecked &= c->checkState() == Qt::Checked;
		}

		if ( allChecked ) {
			p->setCheckState( Qt::Checked );
			return;
		}
	}

	// Assure parent is at least partially checked
	if ( chk == Qt::Checked && p && p->checkState() == Qt::Unchecked ) {
		p->setCheckState( Qt::PartiallyChecked );
	}

	// Propagate selection downwards
	if ( chk != Qt::PartiallyChecked ) {
		//qDebug() << "Setting children";
		for ( int i = 0; i < item->rowCount(); i++ ) {
			auto c = item->child( i, 0 );
			c->setCheckState( chk );
		}
	}

	// Uncheck parent if all children unchecked
	if ( chk == Qt::Unchecked && p && p->checkState() != Qt::Unchecked ) {
		bool allUnchecked = true;
		for ( int i = 0; i < p->rowCount(); i++ ) {
			auto c = p->child( i, 0 );
			allUnchecked &= c->checkState() == Qt::Unchecked;
		}

		if ( allUnchecked ) {
			p->setCheckState( Qt::Unchecked );
		} else {
			p->setCheckState( Qt::PartiallyChecked );
		}
	}
}
