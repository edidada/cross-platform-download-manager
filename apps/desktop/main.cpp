#include "main_window.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QTimer>

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("CPDM"));
    QCoreApplication::setApplicationName(QStringLiteral("CPDM Desktop"));
    QApplication::setApplicationDisplayName(QStringLiteral("CPDM Download Manager"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("CPDM desktop client. It only talks to the engine over JSON-RPC."));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption url_option(QStringLiteral("url"),
                                  QStringLiteral("JSON-RPC endpoint"),
                                  QStringLiteral("url"));
    QCommandLineOption token_option(QStringLiteral("token"),
                                    QStringLiteral("Bearer token"),
                                    QStringLiteral("token"));
    QCommandLineOption self_test(QStringLiteral("self-test"),
                                 QStringLiteral("Start headlessly and exit"));
    parser.addOption(url_option);
    parser.addOption(token_option);
    parser.addOption(self_test);
    parser.process(application);

    MainWindow window(parser.value(url_option), parser.value(token_option));
    window.show();

    if (parser.isSet(self_test)) {
        QTimer::singleShot(500, &application, &QCoreApplication::quit);
    }
    return application.exec();
}
