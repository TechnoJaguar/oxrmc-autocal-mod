#include "main_window.h"
#include "../shared/updater.h"

#include <QApplication>
#include <QFileIconProvider>
#include <QFileInfo>

int main(int argc, char** argv) {
	QApplication app(argc, argv);
	QApplication::setApplicationName(QStringLiteral("OVRMC Desktop App"));
	// The icon embedded in the exe (ovrmc.ico, resource IDI_ICON1) for every window and the task bar.
	const QIcon icon = QFileIconProvider().icon(QFileInfo(QCoreApplication::applicationFilePath()));
	if (!icon.isNull()) QApplication::setWindowIcon(icon);
	const bool openXr = QCoreApplication::arguments().contains(QStringLiteral("--openxr"));
	if (openXr) ovrmc::updater::setProduct(QStringLiteral("OXRMC-AutoCal"));
	MainWindow window(openXr);
	window.show();
	return app.exec();
}
