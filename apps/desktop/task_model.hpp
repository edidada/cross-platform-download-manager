#pragma once

#include <QAbstractTableModel>
#include <QJsonArray>
#include <QJsonObject>

class TaskModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        StateColumn = 0,
        NameColumn,
        SizeColumn,
        ProgressColumn,
        SpeedColumn,
        EtaColumn,
        PriorityColumn,
        ColumnCount
    };

    explicit TaskModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

    void setTasks(const QJsonArray &tasks);
    QJsonObject taskAt(int row) const;

private:
    QJsonArray tasks_;
};
