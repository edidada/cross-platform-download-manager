#include "main_window.hpp"

#include "rpc_client.hpp"
#include "task_model.hpp"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTableView>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

MainWindow::MainWindow(const QString &endpoint, const QString &token, QWidget *parent)
    : QMainWindow(parent), settings_(QSettings::IniFormat, QSettings::UserScope,
                                    QStringLiteral("CPDM"), QStringLiteral("desktop")) {
    setWindowTitle(QStringLiteral("CPDM Download Manager"));
    resize(1000, 620);

    rpc_ = new RpcClient(this);
    QString rpc_url = endpoint;
    if (rpc_url.isEmpty()) {
        rpc_url = settings_.value("rpcUrl", QStringLiteral("http://127.0.0.1:6800/jsonrpc"))
                      .toString();
    }
    QString rpc_token = token;
    if (rpc_token.isEmpty()) {
        rpc_token = settings_.value("token").toString();
    }
    rpc_->setEndpoint(rpc_url, rpc_token);

    auto *toolbar = addToolBar(QStringLiteral("Tasks"));
    toolbar->setMovable(false);
    QAction *add_action = toolbar->addAction(QStringLiteral("Add"));
    QAction *pause_action = toolbar->addAction(QStringLiteral("Pause"));
    QAction *resume_action = toolbar->addAction(QStringLiteral("Resume"));
    QAction *cancel_action = toolbar->addAction(QStringLiteral("Cancel"));
    QAction *remove_action = toolbar->addAction(QStringLiteral("Remove"));
    toolbar->addSeparator();
    QAction *settings_action = toolbar->addAction(QStringLiteral("Settings"));
    connect(add_action, &QAction::triggered, this, &MainWindow::addTask);
    connect(pause_action, &QAction::triggered, this, &MainWindow::pauseTask);
    connect(resume_action, &QAction::triggered, this, &MainWindow::resumeTask);
    connect(cancel_action, &QAction::triggered, this, &MainWindow::cancelTask);
    connect(remove_action, &QAction::triggered, this, &MainWindow::removeTask);
    connect(settings_action, &QAction::triggered, this, &MainWindow::openSettings);

    model_ = new TaskModel(this);
    table_ = new QTableView(this);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setDefaultSectionSize(24);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::NameColumn,
                                                     QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::StateColumn,
                                                     QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::SizeColumn,
                                                     QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::ProgressColumn,
                                                     QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::SpeedColumn,
                                                     QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::EtaColumn,
                                                     QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(TaskModel::PriorityColumn,
                                                     QHeaderView::ResizeToContents);

    details_ = new QTextEdit(this);
    details_->setReadOnly(true);
    details_->setPlaceholderText(QStringLiteral("Select a task to inspect its snapshot."));

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(table_);
    splitter->addWidget(details_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    setCentralWidget(splitter);

    status_ = new QLabel(this);
    statusBar()->addPermanentWidget(status_, 1);

    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &MainWindow::updateDetails);

    timer_ = new QTimer(this);
    timer_->setInterval(settings_.value("refreshMs", 1000).toInt());
    connect(timer_, &QTimer::timeout, this, &MainWindow::refresh);
    timer_->start();
    refresh();
}

QString MainWindow::selectedTaskId() const {
    const QModelIndex index = table_->currentIndex();
    if (!index.isValid()) {
        return {};
    }
    const QJsonObject task = model_->taskAt(index.row());
    return task.value("taskId").toString();
}

void MainWindow::setBusy(const QString &message) { status_->setText(message); }

void MainWindow::refresh() {
    rpc_->call(QStringLiteral("cpdm.list"), QJsonObject{{"limit", 500}},
               [this](bool ok, const QJsonValue &result, const QString &error) {
                   if (!ok) {
                       setBusy(QStringLiteral("RPC error: ") + error);
                       return;
                   }
                   const QJsonObject object = result.toObject();
                   model_->setTasks(object.value("items").toArray());
                   rpc_->call(QStringLiteral("cpdm.getGlobalStats"), QJsonObject(),
                              [this](bool stats_ok, const QJsonValue &stats,
                                     const QString &) {
                                  if (!stats_ok) {
                                      return;
                                  }
                                  const QJsonObject value = stats.toObject();
                                  setBusy(QStringLiteral("Tasks: %1   Active: %2   "
                                                         "Speed: %3 B/s")
                                              .arg(value.value("tasks").toInt())
                                              .arg(value.value("activeTasks").toInt())
                                              .arg(value.value("speedBps").toDouble(), 0,
                                                   'f', 0));
                              });
               });
}

void MainWindow::updateDetails() {
    const QModelIndex index = table_->currentIndex();
    if (!index.isValid()) {
        details_->clear();
        return;
    }
    const QJsonObject task = model_->taskAt(index.row());
    details_->setPlainText(
        QString::fromUtf8(QJsonDocument(task).toJson(QJsonDocument::Indented)));
}

void MainWindow::invokeTask(const QString &method) {
    const QString id = selectedTaskId();
    if (id.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("CPDM"),
                                 QStringLiteral("Select a task first."));
        return;
    }
    QJsonObject params{{"taskId", id}};
    if (method == QStringLiteral("cpdm.remove")) {
        params["deleteFiles"] = false;
    }
    rpc_->call(method, params, [this, method](bool ok, const QJsonValue &,
                                             const QString &error) {
        if (!ok) {
            QMessageBox::warning(this, QStringLiteral("CPDM"),
                                 method + QStringLiteral(" failed: ") + error);
        }
        refresh();
    });
}

void MainWindow::pauseTask() { invokeTask(QStringLiteral("cpdm.pause")); }
void MainWindow::resumeTask() { invokeTask(QStringLiteral("cpdm.resume")); }
void MainWindow::cancelTask() { invokeTask(QStringLiteral("cpdm.cancel")); }
void MainWindow::removeTask() { invokeTask(QStringLiteral("cpdm.remove")); }

void MainWindow::addTask() {
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Add download"));
    auto *layout = new QFormLayout(&dialog);
    auto *url = new QLineEdit(&dialog);
    url->setPlaceholderText(QStringLiteral("https://example.com/file.zip"));
    auto *torrent = new QLineEdit(&dialog);
    auto *browse = new QPushButton(QStringLiteral("Browse..."), &dialog);
    auto *torrent_row = new QWidget(&dialog);
    auto *torrent_layout = new QHBoxLayout(torrent_row);
    torrent_layout->setContentsMargins(0, 0, 0, 0);
    torrent_layout->addWidget(torrent);
    torrent_layout->addWidget(browse);
    auto *output = new QLineEdit(&dialog);
    auto *filename = new QLineEdit(&dialog);
    auto *segments = new QSpinBox(&dialog);
    segments->setRange(0, 64);
    segments->setSpecialValueText(QStringLiteral("engine default"));
    auto *speed = new QLineEdit(&dialog);
    speed->setPlaceholderText(QStringLiteral("bytes/sec, 0 = unlimited"));
    auto *priority = new QSpinBox(&dialog);
    priority->setRange(-100, 100);
    auto *overwrite = new QCheckBox(QStringLiteral("Overwrite existing file"), &dialog);

    layout->addRow(QStringLiteral("URL"), url);
    layout->addRow(QStringLiteral(".torrent"), torrent_row);
    layout->addRow(QStringLiteral("Output directory"), output);
    layout->addRow(QStringLiteral("File name"), filename);
    layout->addRow(QStringLiteral("Max segments"), segments);
    layout->addRow(QStringLiteral("Speed limit"), speed);
    layout->addRow(QStringLiteral("Priority"), priority);
    layout->addRow(QString(), overwrite);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(
            &dialog, QStringLiteral("Select torrent"), QString(),
            QStringLiteral("Torrent files (*.torrent);;All files (*)"));
        if (!path.isEmpty()) {
            torrent->setText(path);
        }
    });

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    QJsonObject options;
    if (!output->text().trimmed().isEmpty()) {
        options["outputDir"] = output->text().trimmed();
    }
    if (!filename->text().trimmed().isEmpty()) {
        options["filename"] = filename->text().trimmed();
    }
    if (segments->value() > 0) {
        options["maxSegments"] = segments->value();
    }
    if (!speed->text().trimmed().isEmpty()) {
        options["speedLimitBps"] = speed->text().trimmed().toDouble();
    }
    if (priority->value() != 0) {
        options["priority"] = priority->value();
    }
    if (overwrite->isChecked()) {
        options["overwrite"] = true;
    }

    QJsonObject params;
    if (!torrent->text().trimmed().isEmpty()) {
        params["torrentPath"] = torrent->text().trimmed();
        params["options"] = options;
    } else {
        if (url->text().trimmed().isEmpty()) {
            QMessageBox::information(this, QStringLiteral("CPDM"),
                                     QStringLiteral("Enter a URL or choose a .torrent file."));
            return;
        }
        params["url"] = url->text().trimmed();
        params["options"] = options;
    }

    rpc_->call(QStringLiteral("cpdm.add"), params,
               [this](bool ok, const QJsonValue &, const QString &error) {
                   if (!ok) {
                       QMessageBox::warning(this, QStringLiteral("CPDM"),
                                            QStringLiteral("Add failed: ") + error);
                   }
                   refresh();
               });
}

void MainWindow::openSettings() {
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Settings"));
    auto *layout = new QFormLayout(&dialog);
    auto *endpoint = new QLineEdit(rpc_->endpoint(), &dialog);
    auto *token = new QLineEdit(rpc_->token(), &dialog);
    token->setEchoMode(QLineEdit::Password);
    auto *limit = new QLineEdit(&dialog);
    limit->setText(QString::number(
        settings_.value("globalLimitBps", 0).toLongLong()));
    auto *refresh_interval = new QSpinBox(&dialog);
    refresh_interval->setRange(250, 10000);
    refresh_interval->setSingleStep(250);
    refresh_interval->setSuffix(QStringLiteral(" ms"));
    refresh_interval->setValue(settings_.value("refreshMs", 1000).toInt());

    layout->addRow(QStringLiteral("JSON-RPC endpoint"), endpoint);
    layout->addRow(QStringLiteral("Bearer token"), token);
    layout->addRow(QStringLiteral("Global limit (B/s)"), limit);
    layout->addRow(QStringLiteral("Refresh interval"), refresh_interval);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    rpc_->setEndpoint(endpoint->text().trimmed(), token->text());
    timer_->setInterval(refresh_interval->value());
    settings_.setValue("rpcUrl", endpoint->text().trimmed());
    settings_.setValue("token", token->text());
    settings_.setValue("globalLimitBps", limit->text().trimmed().toLongLong());
    settings_.setValue("refreshMs", refresh_interval->value());
    settings_.sync();
    rpc_->call(QStringLiteral("cpdm.setGlobalOptions"),
               QJsonObject{{"globalLimitBps", limit->text().trimmed().toLongLong()}},
               [](bool, const QJsonValue &, const QString &) {});
    refresh();
}
