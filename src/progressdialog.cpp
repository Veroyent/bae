#include "progressdialog.h"
#include "ui_progressdialog.h"

#include <QPushButton>

ProgressDialog::ProgressDialog( QWidget *parent )
	: QDialog( parent ), ui( new Ui::ProgressDialog )
{
	ui->setupUi( this );

	ui->progressBar->setMinimum( 0 );

	// Block the main window while extracting: opening other archives would close the ones being read
	setWindowModality( Qt::ApplicationModal );

	ui->lblSummary->hide();
	ui->txtErrors->hide();

	connect( ui->btnCancel, &QPushButton::clicked, [this]() {
		if ( running )
			emit cancel();
		else
			hide();
	} );
}

ProgressDialog::~ProgressDialog()
{
	delete ui;
}

void ProgressDialog::start( int totalFiles )
{
	running = true;
	errors = 0;

	ui->txtErrors->clear();
	ui->txtErrors->hide();
	ui->lblSummary->hide();
	ui->btnCancel->setText( tr( "Cancel" ) );

	setWindowTitle( tr( "Extracting..." ) );
	setTotalFiles( totalFiles );
	setNumFiles( 0 );

	adjustSize();
	show();
}

void ProgressDialog::setNumFiles( int num )
{
	ui->lblNumFiles->setText( QString::number( num ) );

	ui->progressBar->setValue( num );
}

void ProgressDialog::setTotalFiles( int num )
{
	ui->lblTotalFiles->setText( QString::number( num ) );

	ui->progressBar->setMaximum( num );
}

bool ProgressDialog::finished()
{
	return ui->progressBar->value() == ui->progressBar->maximum();
}

void ProgressDialog::addError( const QString & message )
{
	errors++;
	ui->txtErrors->appendPlainText( message );

	if ( ui->txtErrors->isHidden() ) {
		ui->lblSummary->setText( tr( "Some files could not be extracted:" ) );
		ui->lblSummary->show();
		ui->txtErrors->show();
		resize( qMax( width(), 560 ), sizeHint().height() );
	}
}

void ProgressDialog::finish( int extracted, int total, bool cancelled )
{
	running = false;

	if ( errors == 0 ) {
		hide();
		return;
	}

	// Leave the log open so it can be read or copied
	QString summary = tr( "Extracted %1 of %2 files; %3 could not be extracted:" ).arg( extracted ).arg( total ).arg( errors );
	if ( cancelled )
		summary = tr( "Cancelled after extracting %1 of %2 files; %3 could not be extracted:" ).arg( extracted ).arg( total ).arg( errors );

	setWindowTitle( tr( "Extraction finished with errors" ) );
	ui->lblSummary->setText( summary );
	ui->btnCancel->setText( tr( "Close" ) );
	show();
	raise();
}

void ProgressDialog::reject()
{
	if ( running )
		emit cancel();

	QDialog::reject();
}
