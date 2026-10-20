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
#include <QMimeData>
#include <QUrl>

//! The local .bsa / .ba2 files in a drag, in the order they were dragged
static QStringList archivesInDrag( const QMimeData * mime )
{
	QStringList files;
	if ( !mime || !mime->hasUrls() )
		return files;

	for ( const QUrl & url : mime->urls() ) {
		if ( !url.isLocalFile() )
			continue;

		QFileInfo info( url.toLocalFile() );
		QString suffix = info.suffix().toLower();
		if ( info.isFile() && (suffix == "bsa" || suffix == "ba2") )
			files.append( info.absoluteFilePath() );
	}

	return files;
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
		auto c = archiveModel->rowCount();

		for ( int i = 0; i < c; i++ ) {
			archiveModel->item( i, 0 )->setCheckState( Qt::Checked );
		}
	} );

	connect( ui->btnSelectNone, &QPushButton::pressed, [this]() {
		auto c = archiveModel->rowCount();

		for ( int i = 0; i < c; i++ ) {
			archiveModel->item( i, 0 )->setCheckState( Qt::Unchecked );
		}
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

	archiveProxyModel->setFilterRegExp( text.isEmpty() ? QRegExp() : QRegExp( text, Qt::CaseInsensitive, QRegExp::Wildcard ) );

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
	// Always copy: accepting a "move" from Explorer could make it delete the original archive
	if ( (event->possibleActions() & Qt::CopyAction) && !archivesInDrag( event->mimeData() ).isEmpty() ) {
		event->setDropAction( Qt::CopyAction );
		event->accept();
	}
}

void MainWindow::dropEvent( QDropEvent * event )
{
	QStringList files = archivesInDrag( event->mimeData() );
	if ( files.isEmpty() || !(event->possibleActions() & Qt::CopyAction) )
		return;

	event->setDropAction( Qt::CopyAction );
	event->accept();

	openFile( files.takeFirst() );

	while ( files.count() > 0 ) {
		appendFile( files.takeFirst() );
	}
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

	progDlg->show();
	progDlg->setTotalFiles( itemList.count() );
	progDlg->setWindowTitle( "Extracting..." );

	int num = 1;
	process = true;

	for ( auto i : itemList ) {
		if ( !process ) {
			progDlg->hide();
			progDlg->setTotalFiles( 0 );
			progDlg->setNumFiles( 0 );
			break;
		}

		auto file = i->index().data( Qt::EditRole ).toString();
		if ( file.startsWith( "/" ) )
			file.remove( 0, 1 );

		auto bsaPath = i->index().sibling( i->row(), 2 ).data( Qt::EditRole ).toString();

		auto bsa = bsaHash.value( bsaPath );
		if ( bsa && bsa->hasFile( file ) ) {
			QByteArray data;

			bsa->fileContents( file, data );

			QFile f( dir + "/" + file );
			QFileInfo finfo( f );

			QDir d( finfo.path() );
			if ( !d.exists() )
				d.mkpath( finfo.path() );

			if ( f.open( QIODevice::WriteOnly ) ) {
				f.write( data );
				f.close();
			}

			qApp->processEvents();
			progDlg->setNumFiles( num++ );

			if ( progDlg->finished() ) {
				progDlg->hide();
			}

		} else {
			qCritical( "Filepath mismatch" );
		}
	}
}

void MainWindow::openFile( const QString & file )
{
	// Clear models and connections
	archiveModel->clear();
	archiveProxyModel->clear();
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
