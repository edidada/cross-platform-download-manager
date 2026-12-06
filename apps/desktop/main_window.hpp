#pragma once

#include <QMainWindow>
#include <QSettings>
#include <QString>

class QLabel;
class QTableView;
class QTextEdit;
class QTimer;
class RpcClient;
class TaskModel;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    MainWindow(const QString &endpoint, const QString &token, QWidget *parent = nullptr);

public slots:
    void refresh();

private slots:
    void addTask();
    void pauseTask();
    void resumeTask();
    void cancelTask();
    void removeTask();
    void openSettings();
    void updateDetails();

private:
    QString selectedTaskId() const;
    void invokeTask(const QString &method);
    void setBusy(const QString &message);

    RpcClient *rpc_ = nullptr;
    TaskModel *model_ = nullptr;
    QTableView *table_ = nullptr;
    QTimer *timer_ = nullptr;
    QLabel *status_ = nullptr;
    QTextEdit *details_ = nullptr;
    QSettings settings_;
};
