#include "task_model.hpp"

#include <QFileInfo>
#include <QStringList>

namespace {

QString format_bytes(double value) {
    static const QStringList units = {QStringLiteral("B"), QStringLiteral("KiB"),
                                      QStringLiteral("MiB"), QStringLiteral("GiB"),
                                      QStringLiteral("TiB")};
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size()) {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', value < 10.0 ? 2 : 1) + " " + units[unit];
}

QString task_name(const QJsonObject &task) {
    const QString path = task.value("finalPath").toString();
    if (!path.isEmpty()) {
        const QString name = QFileInfo(path).fileName();
        if (!name.isEmpty()) {
            return name;
        }
    }
    return task.value("url").toString();
}

} // namespace

TaskModel::TaskModel(QObject *parent) : QAbstractTableModel(parent) {}

int TaskModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : tasks_.size();
}

int TaskModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant TaskModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= tasks_.size()) {
        return {};
    }
    const QJsonObject task = tasks_.at(index.row()).toObject();
    if (role == Qt::UserRole) {
        return task;
    }
    if (role == Qt::TextAlignmentRole) {
        if (index.column() == SizeColumn || index.column() == ProgressColumn ||
            index.column() == SpeedColumn || index.column() == EtaColumn ||
            index.column() == PriorityColumn) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole) {
        return {};
    }

    const double total = task.value("totalSize").isNull()
                             ? -1.0
                             : task.value("totalSize").toDouble(-1.0);
    const double written = task.value("writtenBytes").toDouble(0.0);
    const double speed = task.value("speedBps").toDouble(0.0);
    switch (index.column()) {
    case StateColumn:
        return task.value("state").toString();
    case NameColumn:
        return task_name(task);
    case SizeColumn:
        if (total >= 0) {
            return format_bytes(written) + " / " + format_bytes(total);
        }
        return format_bytes(written);
    case ProgressColumn: {
        if (total > 0) {
            return QString::number(written * 100.0 / total, 'f', 1) + "%";
        }
        return task.value("progress").toDouble(0.0) > 0
                   ? QString::number(task.value("progress").toDouble() * 100.0, 'f', 1) + "%"
                   : QStringLiteral("--");
    }
    case SpeedColumn:
        return speed > 0 ? format_bytes(speed) + "/s" : QStringLiteral("--");
    case EtaColumn: {
        if (speed <= 0 || total <= 0 || written >= total) {
            return QStringLiteral("--");
        }
        const double seconds = (total - written) / speed;
        if (seconds > 86400) {
            return QStringLiteral("> 1d");
        }
        const int total_seconds = static_cast<int>(seconds);
        const int hours = total_seconds / 3600;
        const int minutes = (total_seconds % 3600) / 60;
        const int secs = total_seconds % 60;
        if (hours > 0) {
            return QString("%1:%2:%3").arg(hours, 2, 10, QChar('0'))
                .arg(minutes, 2, 10, QChar('0')).arg(secs, 2, 10, QChar('0'));
        }
        return QString("%1:%2").arg(minutes, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'));
    }
    case PriorityColumn:
        return task.value("priority").toInt();
    default:
        return {};
    }
}

QVariant TaskModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole) {
        return {};
    }
    if (orientation == Qt::Vertical) {
        return section + 1;
    }
    switch (section) {
    case StateColumn:
        return QStringLiteral("State");
    case NameColumn:
        return QStringLiteral("Task");
    case SizeColumn:
        return QStringLiteral("Size");
    case ProgressColumn:
        return QStringLiteral("Progress");
    case SpeedColumn:
        return QStringLiteral("Speed");
    case EtaColumn:
        return QStringLiteral("ETA");
    case PriorityColumn:
        return QStringLiteral("Priority");
    default:
        return {};
    }
}

void TaskModel::setTasks(const QJsonArray &tasks) {
    beginResetModel();
    tasks_ = tasks;
    endResetModel();
}

QJsonObject TaskModel::taskAt(int row) const {
    if (row < 0 || row >= tasks_.size()) {
        return {};
    }
    return tasks_.at(row).toObject();
}
