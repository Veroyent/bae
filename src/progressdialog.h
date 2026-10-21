#ifndef PROGRESSDIALOG_H
#define PROGRESSDIALOG_H

#include <QDialog>

namespace Ui {
class ProgressDialog;
}

class ProgressDialog : public QDialog
{
	Q_OBJECT

public:
	explicit ProgressDialog( QWidget * parent = nullptr );
	~ProgressDialog();

	//! Resets the progress and error log, and shows the dialog
	void start( int totalFiles );
	void setNumFiles( int );
	void setTotalFiles( int );
	bool finished();

	//! Adds a line to the error log, which is shown once there is anything in it
	void addError( const QString & message );
	int errorCount() const { return errors; }

	//! Hides the dialog, or, if anything failed, keeps it open with a summary and a Close button
	void finish( int extracted, int total, bool cancelled );

signals:
	void cancel();

protected:
	//! Closing the window (Esc or the title bar) while extracting cancels the extraction
	void reject() override;

private:
	Ui::ProgressDialog * ui;

	bool running = false;
	int errors = 0;
};

#endif // PROGRESSDIALOG_H
