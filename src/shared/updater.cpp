#include "updater.h"

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#ifndef OVRMC_APP_VERSION
#define OVRMC_APP_VERSION "0.0.0-dev"
#endif

namespace ovrmc::updater {
namespace {

constexpr const char* kOxrmcProduct = "OXRMC-AutoCal";
constexpr qint64 kCheckEverySecs = 6 * 3600;
constexpr qint64 kMaxZipBytes = 512ll * 1024 * 1024;

std::atomic<bool> g_busy{false};
// Which package of a release is ours: "OVRMC-AutoCal" (SteamVR driver) or "OXRMC-AutoCal" (OpenXR layer).
QString g_product = QStringLiteral("OVRMC-AutoCal");
bool g_productSet = false;

// Each package has its own repository. A program installed from the OpenXR package (it sits next to the layer's
// folder) belongs to that one even if nobody told it so (ovrmc-screen is shipped with both).
const QString& product() {
	if (!g_productSet) {
		g_productSet = true;
		const QString manifest = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../layer/XR_APILAYER_NOVENDOR_oxrmc_autocal.json"));
		if (QFileInfo::exists(manifest)) g_product = QString::fromLatin1(kOxrmcProduct);
	}
	return g_product;
}
QString repository() { return product() == QLatin1String(kOxrmcProduct) ? QStringLiteral("oxrmc-autocal-mod") : QStringLiteral("ovrmc-autocal-mod"); }
std::wstring releasesUrl() { return (QStringLiteral("https://api.github.com/repos/TechnoJaguar/") + repository() + QStringLiteral("/releases?per_page=15")).toStdWString(); }
QString releasesPage() { return QStringLiteral("https://github.com/TechnoJaguar/") + repository() + QStringLiteral("/releases"); }

QSettings settings() { return QSettings(QStringLiteral("OVRMC"), QStringLiteral("AutoCal")); }

struct Release {
	QString tag, name, notes, page, zipName, zipUrl, zipSha256;
	qint64 zipSize = 0;
};

// ---------- HTTP (WinHTTP: system proxy and TLS, nothing to ship) ----------

using Sink = std::function<bool(const char* data, DWORD size)>;                // false = stop
using Progress = std::function<bool(qint64 done, qint64 total)>;              // false = cancel

struct HInet {
	HINTERNET h = nullptr;
	~HInet() { if (h) WinHttpCloseHandle(h); }
};

bool httpGet(const std::wstring& url, const wchar_t* accept, const Sink& sink, const Progress& progress, QString& error) {
	URL_COMPONENTS uc{};
	uc.dwStructSize = sizeof(uc);
	wchar_t host[256]{}, path[4096]{};
	uc.lpszHostName = host;
	uc.dwHostNameLength = 256;
	uc.lpszUrlPath = path;
	uc.dwUrlPathLength = 4096;
	if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
		error = QStringLiteral("bad address");
		return false;
	}
	const std::wstring agent = L"OVRMC-AutoCal-Updater/" + QString::fromLatin1(OVRMC_APP_VERSION).toStdWString();
	HInet session{WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
	if (!session.h) session.h = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session.h) {
		error = QStringLiteral("could not start WinHTTP (%1)").arg(GetLastError());
		return false;
	}
	WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 30000);
	HInet connect{WinHttpConnect(session.h, host, uc.nPort, 0)};
	HInet request{connect.h ? WinHttpOpenRequest(connect.h, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr};
	if (!request.h) {
		error = QStringLiteral("could not connect (%1)").arg(GetLastError());
		return false;
	}
	std::wstring headers = std::wstring(L"Accept: ") + accept + L"\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
	if (!WinHttpSendRequest(request.h, headers.c_str(), static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
	    !WinHttpReceiveResponse(request.h, nullptr)) {
		error = QStringLiteral("no answer from GitHub (network error %1)").arg(GetLastError());
		return false;
	}
	DWORD status = 0, len = sizeof(status);
	WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
	if (status != 200) {
		error = status == 403 || status == 429 ? QStringLiteral("GitHub is limiting requests right now, try again in an hour")
		                                      : QStringLiteral("GitHub answered HTTP %1").arg(status);
		return false;
	}
	qint64 total = -1;
	wchar_t clen[32]{};
	len = sizeof(clen);
	if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, clen, &len, WINHTTP_NO_HEADER_INDEX))
		total = _wtoi64(clen);
	qint64 done = 0;
	std::string buf(64 * 1024, '\0');
	for (;;) {
		DWORD got = 0;
		if (!WinHttpReadData(request.h, buf.data(), static_cast<DWORD>(buf.size()), &got)) {
			error = QStringLiteral("download interrupted (%1)").arg(GetLastError());
			return false;
		}
		if (got == 0) break;
		done += got;
		if (!sink(buf.data(), got)) {
			error = QStringLiteral("stopped");
			return false;
		}
		if (progress && !progress(done, total)) {
			error = QStringLiteral("cancelled");
			return false;
		}
	}
	return true;
}

QString sha256OfFile(const QString& path) {
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) return {};
	BCRYPT_ALG_HANDLE alg = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
	QString out;
	if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
		bool ok = true;
		while (!f.atEnd() && ok) {
			const QByteArray chunk = f.read(1 << 20);
			ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(chunk.data())), static_cast<ULONG>(chunk.size()), 0) == 0;
		}
		unsigned char digest[32]{};
		if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0)
			out = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(digest), 32).toHex());
		BCryptDestroyHash(hash);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	return out;
}

bool runHidden(const QString& commandLine, const QString& workDir, DWORD timeoutMs) {
	std::wstring cmd = commandLine.toStdWString();
	const std::wstring dir = QDir::toNativeSeparators(workDir).toStdWString();
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) return false;
	const bool finished = WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0;
	DWORD code = 1;
	if (finished) GetExitCodeProcess(pi.hProcess, &code);
	else TerminateProcess(pi.hProcess, 1);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return finished && code == 0;
}

// ---------- release list ----------

bool fetchNewest(Release& out, QString& error) {
	std::string body;
	if (!httpGet(releasesUrl(), L"application/vnd.github+json",
	             [&](const char* d, DWORD n) { body.append(d, n); return body.size() < 8u * 1024 * 1024; }, {}, error))
		return false;
	const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(body));
	if (!doc.isArray()) {
		error = QStringLiteral("unexpected answer from GitHub");
		return false;
	}
	const bool wantPre = currentVersion().contains(QLatin1Char('-'));
	bool found = false;
	for (const QJsonValue& v : doc.array()) {
		const QJsonObject r = v.toObject();
		if (r.value(QStringLiteral("draft")).toBool()) continue;
		if (r.value(QStringLiteral("prerelease")).toBool() && !wantPre) continue;
		const QString tag = r.value(QStringLiteral("tag_name")).toString();
		if (tag.isEmpty() || (found && compareVersions(tag, out.tag) <= 0)) continue;
		Release rel;
		rel.tag = tag;
		rel.name = r.value(QStringLiteral("name")).toString(tag);
		rel.notes = r.value(QStringLiteral("body")).toString();
		rel.page = r.value(QStringLiteral("html_url")).toString(releasesPage());
		for (const QJsonValue& a : r.value(QStringLiteral("assets")).toArray()) {
			const QJsonObject asset = a.toObject();
			const QString name = asset.value(QStringLiteral("name")).toString();
			if (!name.startsWith(product(), Qt::CaseInsensitive) || !name.endsWith(QStringLiteral(".zip"), Qt::CaseInsensitive)) continue;
			rel.zipName = name;
			rel.zipUrl = asset.value(QStringLiteral("browser_download_url")).toString();
			rel.zipSize = static_cast<qint64>(asset.value(QStringLiteral("size")).toDouble());
			const QString digest = asset.value(QStringLiteral("digest")).toString();
			if (digest.startsWith(QStringLiteral("sha256:"))) rel.zipSha256 = digest.mid(7).toLower();
			break;
		}
		// The OpenXR package is published with some releases only: one without it is not an update for it.
		if (rel.zipUrl.isEmpty() && product() != QStringLiteral("OVRMC-AutoCal")) continue;
		out = rel;
		found = true;
	}
	if (!found) {
		error = QStringLiteral("no releases found");
		return false;
	}
	return true;
}

// Markdown release notes, trimmed to something a message box can show.
QString shortNotes(const QString& md) {
	QString s = md;
	s.replace(QRegularExpression(QStringLiteral("\\r")), QString());
	s.replace(QRegularExpression(QStringLiteral("^#+\\s*"), QRegularExpression::MultilineOption), QString());
	s.replace(QRegularExpression(QStringLiteral("\\*\\*|__|`")), QString());
	s.replace(QRegularExpression(QStringLiteral("\\[([^\\]]+)\\]\\([^)]+\\)")), QStringLiteral("\\1"));
	s.replace(QRegularExpression(QStringLiteral("\\n{3,}")), QStringLiteral("\n\n"));
	s = s.trimmed();
	if (s.size() > 900) s = s.left(900).trimmed() + QStringLiteral("…");
	return s;
}

// ---------- install ----------

void finishInstall(QWidget* window, const QString& installBat) {
	const QString bat = QDir::toNativeSeparators(installBat);
	const QString dir = QFileInfo(installBat).absolutePath();
	if (qEnvironmentVariableIntValue("OVRMC_UPDATE_DRY_RUN") == 1) { // testing: stop before the installer
		QMessageBox::information(window, QStringLiteral("OVRMC AutoCal update (dry run)"),
		                         QStringLiteral("Downloaded, checked and unpacked. Would run:\n%1").arg(bat));
		return;
	}
	QMessageBox::information(window, QStringLiteral("OVRMC AutoCal update"),
	                         QStringLiteral("The update is downloaded and checked.\n\nThis program closes now and the installer opens "
	                                        "in a new window. Answer its questions there; it backs up the current driver first."));
	// A short pause so this program (and its lock on the files) is gone before the installer checks what is running.
	std::wstring cmd = (QStringLiteral("cmd.exe /c ping -n 3 127.0.0.1 >nul & call \"%1\"").arg(bat)).toStdWString();
	const std::wstring wdir = QDir::toNativeSeparators(dir).toStdWString();
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, wdir.c_str(), &si, &pi)) {
		QMessageBox::warning(window, QStringLiteral("OVRMC AutoCal update"),
		                     QStringLiteral("Could not start the installer. Run it yourself:\n%1").arg(bat));
		QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
		return;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	if (window) window->close();
	QApplication::quit();
}

void startInstall(QWidget* window, const Release& rel) {
	if (rel.zipUrl.isEmpty()) {
		QDesktopServices::openUrl(QUrl(rel.page));
		return;
	}
	const QString root = QDir(QDir::tempPath()).filePath(QStringLiteral("OVRMC-AutoCal-update"));
	const QString work = QDir(root).filePath(QString(rel.tag).replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_")));
	QDir(work).removeRecursively();
	QDir().mkpath(work);
	const QString zipPath = QDir(work).filePath(rel.zipName);
	const QString unpackDir = QDir(work).filePath(QStringLiteral("unpacked"));

	auto* dlg = new QProgressDialog(QStringLiteral("Downloading %1…").arg(rel.name), QStringLiteral("Cancel"), 0, 1000, window);
	dlg->setWindowTitle(QStringLiteral("OVRMC AutoCal update"));
	dlg->setWindowModality(Qt::WindowModal);
	dlg->setMinimumDuration(0);
	dlg->setAutoClose(false);
	dlg->setAutoReset(false);
	dlg->setValue(0);
	auto cancel = std::make_shared<std::atomic<bool>>(false);
	QObject::connect(dlg, &QProgressDialog::canceled, dlg, [cancel] { *cancel = true; });
	QPointer<QProgressDialog> pdlg(dlg);
	QPointer<QWidget> pwin(window);

	std::thread([rel, zipPath, unpackDir, cancel, pdlg, pwin] {
		auto post = [](std::function<void()> f) { QMetaObject::invokeMethod(qApp, std::move(f), Qt::QueuedConnection); };
		auto fail = [&](const QString& why) {
			post([pdlg, pwin, why, page = rel.page] {
				if (pdlg) pdlg->deleteLater();
				if (why == QStringLiteral("cancelled")) return;
				QMessageBox box(QMessageBox::Warning, QStringLiteral("OVRMC AutoCal update"),
				                QStringLiteral("The update could not be installed: %1.").arg(why), QMessageBox::Close, pwin);
				QPushButton* open = box.addButton(QStringLiteral("Open download page"), QMessageBox::AcceptRole);
				box.exec();
				if (box.clickedButton() == open) QDesktopServices::openUrl(QUrl(page));
			});
		};

		QFile file(zipPath);
		if (!file.open(QIODevice::WriteOnly)) return fail(QStringLiteral("cannot write to %1").arg(zipPath));
		QString error;
		int lastPermille = -1;
		const bool ok = httpGet(rel.zipUrl.toStdWString(), L"application/octet-stream",
		    [&](const char* d, DWORD n) { return file.write(d, n) == static_cast<qint64>(n) && file.size() <= kMaxZipBytes; },
		    [&](qint64 done, qint64 total) {
			    if (total <= 0) total = rel.zipSize;
			    const int permille = total > 0 ? static_cast<int>(done * 1000 / total) : 0;
			    if (permille != lastPermille) {
				    lastPermille = permille;
				    post([pdlg, permille, done] {
					    if (!pdlg) return;
					    pdlg->setValue(std::min(permille, 999));
					    pdlg->setLabelText(QStringLiteral("Downloading… %1 MB").arg(done / 1048576.0, 0, 'f', 1));
				    });
			    }
			    return !*cancel;
		    }, error);
		file.close();
		if (!ok) return fail(error);
		if (rel.zipSize > 0 && QFileInfo(zipPath).size() != rel.zipSize) return fail(QStringLiteral("the download is incomplete"));
		post([pdlg] { if (pdlg) { pdlg->setLabelText(QStringLiteral("Checking and unpacking…")); pdlg->setValue(999); } });
		if (!rel.zipSha256.isEmpty() && sha256OfFile(zipPath) != rel.zipSha256)
			return fail(QStringLiteral("the download does not match the checksum GitHub published for it"));

		auto findInstaller = [&] {
			QString found;
			QDirIterator it(unpackDir, {QStringLiteral("install.bat")}, QDir::Files, QDirIterator::Subdirectories);
			while (it.hasNext()) {
				const QString p = it.next();
				if (found.isEmpty() || p.size() < found.size()) found = p; // the top-most one
			}
			return found;
		};
		// Windows' own tar (bsdtar, Windows 10 1803 and later) unpacks zips; PowerShell's Expand-Archive is the fallback
		// (its progress bar has to be off: without a console window it fails).
		// Always into an empty folder, and only a tool that reported success counts: an install.bat left by an
		// earlier or half-finished unpack must never be run. The tools are started from System32 by full path.
		QDir(unpackDir).removeRecursively();
		QDir().mkpath(unpackDir);
		const QString zipN = QDir::toNativeSeparators(zipPath), dirN = QDir::toNativeSeparators(unpackDir);
		wchar_t sysBuf[MAX_PATH] = {};
		const UINT sysLen = GetSystemDirectoryW(sysBuf, MAX_PATH);
		const QString sys = sysLen > 0 && sysLen < MAX_PATH ? QString::fromWCharArray(sysBuf, static_cast<int>(sysLen)) + QLatin1Char('\\') : QString();
		QString installBat;
		if (runHidden(QStringLiteral("\"%3tar.exe\" -xf \"%1\" -C \"%2\"").arg(zipN, dirN, sys), QFileInfo(zipPath).absolutePath(), 5 * 60 * 1000))
			installBat = findInstaller();
		if (installBat.isEmpty()) {
			QDir(unpackDir).removeRecursively();
			QDir().mkpath(unpackDir);
			auto q = [](QString p) { return p.replace(QStringLiteral("'"), QStringLiteral("''")); };
			const QString ps = QStringLiteral("\"%3WindowsPowerShell\\v1.0\\powershell.exe\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command "
			                                  "\"$ProgressPreference='SilentlyContinue'; Expand-Archive -LiteralPath '%1' -DestinationPath '%2' -Force\"")
			                       .arg(q(zipN), q(dirN), sys);
			if (runHidden(ps, QFileInfo(zipPath).absolutePath(), 5 * 60 * 1000)) installBat = findInstaller();
		}
		if (installBat.isEmpty()) return fail(QStringLiteral("the zip could not be unpacked, or it has no install.bat"));
		if (*cancel) return fail(QStringLiteral("cancelled"));
		post([pdlg, pwin, installBat] {
			if (pdlg) pdlg->deleteLater();
			finishInstall(pwin, installBat);
		});
	}).detach();
}

void offer(QWidget* window, const Release& rel) {
	QSettings s = settings();
	QMessageBox box(window);
	box.setWindowTitle(QStringLiteral("OVRMC AutoCal update"));
	box.setIcon(QMessageBox::Information);
	box.setText(QStringLiteral("<b>%1</b> is available.<br>You have %2.").arg(rel.name.toHtmlEscaped(), currentVersion().toHtmlEscaped()));
	const QString notes = shortNotes(rel.notes);
	if (!notes.isEmpty()) box.setDetailedText(rel.notes);
	box.setInformativeText(notes.isEmpty() ? QStringLiteral("Install it now? The installer keeps your settings and backs up the current driver.")
	                                       : notes.left(300) + (notes.size() > 300 ? QStringLiteral("…") : QString()));
	QPushButton* install = box.addButton(rel.zipUrl.isEmpty() ? QStringLiteral("Open download page") : QStringLiteral("Install now"), QMessageBox::AcceptRole);
	QPushButton* page = box.addButton(QStringLiteral("Release notes"), QMessageBox::HelpRole);
	QPushButton* skip = box.addButton(QStringLiteral("Skip this version"), QMessageBox::DestructiveRole);
	box.addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
	auto* autoCheck = new QCheckBox(QStringLiteral("Check for updates when the program starts"));
	autoCheck->setChecked(!s.value(QStringLiteral("never"), false).toBool());
	box.setCheckBox(autoCheck);
	box.setDefaultButton(install);
	// "Release notes" should not close the box.
	QObject::disconnect(page, &QAbstractButton::clicked, nullptr, nullptr);
	QObject::connect(page, &QAbstractButton::clicked, &box, [url = rel.page] { QDesktopServices::openUrl(QUrl(url)); });
	box.exec();
	s.setValue(QStringLiteral("never"), !autoCheck->isChecked());
	if (box.clickedButton() == install) startInstall(window, rel);
	else if (box.clickedButton() == skip) s.setValue(QStringLiteral("skip"), rel.tag);
}

} // namespace

void setProduct(const QString& packagePrefix) {
	if (packagePrefix.isEmpty()) return;
	g_product = packagePrefix;
	g_productSet = true;
}

QString currentVersion() { return QString::fromLatin1(OVRMC_APP_VERSION); }

int compareVersions(const QString& a, const QString& b) {
	auto split = [](QString v, QList<qint64>& nums, QString& pre) {
		v = v.trimmed();
		if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) v.remove(0, 1);
		const qsizetype dash = v.indexOf(QLatin1Char('-'));
		pre = dash >= 0 ? v.mid(dash + 1).toLower() : QString();
		for (const QString& p : (dash >= 0 ? v.left(dash) : v).split(QLatin1Char('.'))) nums << p.toLongLong();
		while (nums.size() < 3) nums << 0;
	};
	QList<qint64> na, nb;
	QString pa, pb;
	split(a, na, pa);
	split(b, nb, pb);
	for (qsizetype i = 0; i < std::max(na.size(), nb.size()); ++i) {
		const qint64 x = i < na.size() ? na[i] : 0, y = i < nb.size() ? nb[i] : 0;
		if (x != y) return x < y ? -1 : 1;
	}
	if (pa == pb) return 0;
	if (pa.isEmpty()) return 1;  // a release is newer than its pre-releases
	if (pb.isEmpty()) return -1;
	// "rc3" vs "rc10": compare the letters, then the number
	static const QRegularExpression re(QStringLiteral("^([a-z]*)\\.?(\\d*)"));
	const auto ma = re.match(pa), mb = re.match(pb);
	if (ma.captured(1) != mb.captured(1)) return ma.captured(1) < mb.captured(1) ? -1 : 1;
	const qint64 x = ma.captured(2).toLongLong(), y = mb.captured(2).toLongLong();
	if (x != y) return x < y ? -1 : 1;
	return pa < pb ? -1 : (pa > pb ? 1 : 0);
}

void checkForUpdates(QWidget* window, QSystemTrayIcon* tray, bool manual) {
	if (!manual) {
		if (qEnvironmentVariableIntValue("OVRMC_NO_UPDATE_CHECK") == 1) return;
		QSettings s = settings();
		if (s.value(QStringLiteral("never"), false).toBool()) return;
		const QDateTime last = s.value(QStringLiteral("lastCheck")).toDateTime();
		if (last.isValid() && last.secsTo(QDateTime::currentDateTimeUtc()) < kCheckEverySecs) return;
	}
	if (g_busy.exchange(true)) return;
	QPointer<QWidget> pwin(window);
	QPointer<QSystemTrayIcon> ptray(tray);
	std::thread([pwin, ptray, manual] {
		Release rel;
		QString error;
		const bool ok = fetchNewest(rel, error);
		QMetaObject::invokeMethod(qApp, [pwin, ptray, manual, ok, rel, error] {
			g_busy = false;
			QSettings s = settings();
			if (ok) s.setValue(QStringLiteral("lastCheck"), QDateTime::currentDateTimeUtc());
			if (!ok || compareVersions(rel.tag, currentVersion()) <= 0) {
				if (manual)
					QMessageBox::information(pwin, QStringLiteral("OVRMC AutoCal update"),
					                         ok ? QStringLiteral("You have the newest version (%1).").arg(currentVersion())
					                            : QStringLiteral("Could not check for updates: %1.").arg(error));
				return;
			}
			if (!manual && s.value(QStringLiteral("skip")).toString() == rel.tag) return;
			if (pwin && !pwin->isVisible() && ptray && ptray->isVisible()) {
				ptray->showMessage(QStringLiteral("OVRMC AutoCal update"),
				                   QStringLiteral("%1 is available. Click to install.").arg(rel.name), QSystemTrayIcon::Information, 15000);
				auto conn = std::make_shared<QMetaObject::Connection>();
				*conn = QObject::connect(ptray, &QSystemTrayIcon::messageClicked, ptray, [pwin, rel, conn] {
					QObject::disconnect(*conn);
					if (!pwin) return;
					pwin->showNormal();
					pwin->raise();
					pwin->activateWindow();
					offer(pwin, rel);
				});
				return;
			}
			offer(pwin, rel);
		}, Qt::QueuedConnection);
	}).detach();
}

} // namespace ovrmc::updater
