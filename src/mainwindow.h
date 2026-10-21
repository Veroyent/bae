#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QTimer>
#include <QTreeView>

#include <QStandardItemModel>
#include <QSortFilterProxyModel>

#include <functional>


class BSA;
class BSAModel;
class BSAProxyModel;
class ProgressDialog;

namespace Ui {
class MainWindow;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT
    
public:
    explicit MainWindow( QWidget * parent = nullptr );
    ~MainWindow();

	void openFile( const QString & filepath );
	void appendFile( const QString & filepath );
	void cancelExtract();

protected slots:
    void openDlg();
	void extract();
	void itemChanged( QStandardItem * item );

	//! Applies the filter box text (wildcards allowed) to the tree
	void applyFilter();

	//! Ticks only the files that match the patterns in the given filter lists (.txt)
	void applyFilterLists( const QStringList & lists );

	//! Version, supported games, credits and third-party licences
	void showAbout();

protected:
	//! Accepts .bsa and .ba2 files dragged onto the window
	void dragEnterEvent( QDragEnterEvent * event ) override;
	//! Opens the dropped archives, replacing the current ones like File > Open
	void dropEvent( QDropEvent * event ) override;

private:
	void recurseModel( QStandardItem * item, QList<QStandardItem *> & itemList );
	//! Expands every match while filtering, or just the archive rows otherwise
	void expandForFilter();
	//! "<first archive>", or "<first archive> and N other files"
	void updateTitle();
	//! Ticks the files keep() accepts, unticks the rest, and updates folder rows; returns the number ticked
	int setFileChecks( const std::function<bool( QStandardItem * )> & keep );

	//! Keeps each open archive alive; deleting a handler closes its archive
	QList<class ArchiveHandler *> handlers;
	//! Paths of the open archives, in the order they were opened
	QStringList openedArchives;

	QTimer * filterTimer;

    Ui::MainWindow * ui;
    
    QTreeView * archiveView;
    
    BSAModel * archiveModel;
    BSAProxyModel * archiveProxyModel;

	QStandardItemModel * emptyModel;
	
	QHash<QString, BSA *> bsaHash;
	
	ProgressDialog * progDlg;
	
	bool process = false;
};

#endif // MAINWINDOW_H
