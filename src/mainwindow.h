#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QTreeView>

#include <QStandardItemModel>
#include <QSortFilterProxyModel>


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

protected:
	//! Accepts .bsa and .ba2 files dragged onto the window
	void dragEnterEvent( QDragEnterEvent * event ) override;
	//! Opens the dropped archives, replacing the current ones like File > Open
	void dropEvent( QDropEvent * event ) override;

private:
	void recurseModel( QStandardItem * item, QList<QStandardItem *> & itemList );
    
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
