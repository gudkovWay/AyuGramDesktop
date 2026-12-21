/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/linux/integration_linux.h"

#include "platform/platform_integration.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/linux/base_linux_xdp_utilities.h"
#include "core/sandbox.h"
#include "core/application.h"
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
#include "core/core_settings.h"
#endif
#include "base/random.h"
#include "base/qt_connection.h"
#include "data/data_session.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/text/text.h"

#include <QtCore/QAbstractEventDispatcher>
#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtCore/QSocketNotifier>
#include <QtGui/QPixmapCache>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

#include <gio/gio.hpp>
#include <xdpinhibit/xdpinhibit.hpp>

#ifdef __GLIBC__
#include <malloc.h>
#endif // __GLIBC__
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

namespace Platform {
namespace {

using namespace gi::repository;
namespace GObject = gi::repository::GObject;

int gSignalPipeFds[2] = { -1, -1 };

void HandleDumpMemorySignal(int) {
	const auto savedErrno = errno;
	const auto fd = gSignalPipeFds[1];
	if (fd >= 0) {
		const char b = 1;
		[[maybe_unused]] const auto r = ::write(fd, &b, 1);
	}
	errno = savedErrno;
}

using MallctlFn = int (*)(const char *, void *, size_t *, void *, size_t);

[[nodiscard]] MallctlFn ResolveMallctl() {
	static const auto fn = reinterpret_cast<MallctlFn>(
		dlsym(RTLD_DEFAULT, "mallctl"));
	return fn;
}

void PurgeAllocator() {
	if (const auto mallctl = ResolveMallctl()) {
		// MALLCTL_ARENAS_ALL == 4096 in jemalloc.
		const auto rc = mallctl("arena.4096.purge", nullptr, nullptr, nullptr, 0);
		if (rc != 0) {
			LOG(("Memory: jemalloc arena.4096.purge failed (rc=%1).").arg(rc));
		}
	} else {
#ifdef __GLIBC__
		malloc_trim(0);
#endif // __GLIBC__
	}
}

[[nodiscard]] bool AnyWindowVisible() {
	for (const auto *w : QApplication::topLevelWidgets()) {
		if (w && w->isVisible() && !w->isMinimized()) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] bool AnyWindowActive() {
	for (const auto *w : QApplication::topLevelWidgets()) {
		if (w && w->isVisible() && !w->isMinimized() && w->isActiveWindow()) {
			return true;
		}
	}
	return false;
}

void DumpMemoryStatsToFile() {
	const auto pid = qint64(getpid());
	auto smaps = QString();
	{
		QFile f(QStringLiteral("/proc/self/smaps_rollup"));
		if (f.open(QIODevice::ReadOnly)) {
			smaps = QString::fromUtf8(f.readAll());
		}
	}
	const auto parseKb = [&](const char *key) -> qint64 {
		const auto prefix = QString::fromLatin1(key);
		for (const auto &line : smaps.split('\n')) {
			if (line.startsWith(prefix)) {
				const auto parts = line.mid(prefix.size()).trimmed().split(' ');
				if (!parts.isEmpty()) {
					return parts.first().toLongLong();
				}
			}
		}
		return -1;
	};
	auto allocJson = QString();
	if (const auto mallctl = ResolveMallctl()) {
		uint64_t epoch = 1;
		size_t esz = sizeof(epoch);
		const auto epochRc = mallctl("epoch", &epoch, &esz, &epoch, esz);
		auto readStat = [&](const char *name) -> qint64 {
			size_t val = 0;
			size_t sz = sizeof(val);
			return (epochRc == 0 && mallctl(name, &val, &sz, nullptr, 0) == 0)
				? qint64(val)
				: qint64(-1);
		};
		allocJson = QString(
			"{\"allocator\":\"jemalloc\",\"epoch_rc\":%1,\"allocated\":%2,\"active\":%3,"
			"\"metadata\":%4,\"resident\":%5,\"mapped\":%6,\"retained\":%7}")
			.arg(epochRc)
			.arg(readStat("stats.allocated"))
			.arg(readStat("stats.active"))
			.arg(readStat("stats.metadata"))
			.arg(readStat("stats.resident"))
			.arg(readStat("stats.mapped"))
			.arg(readStat("stats.retained"));
	} else {
#ifdef __GLIBC__
		const auto mi = mallinfo2();
		allocJson = QString(
			"{\"allocator\":\"glibc\",\"arena\":%1,\"ordblks\":%2,"
			"\"hblks\":%3,\"hblkhd\":%4,\"uordblks\":%5,\"fordblks\":%6,\"keepcost\":%7}")
			.arg(qint64(mi.arena))
			.arg(qint64(mi.ordblks))
			.arg(qint64(mi.hblks))
			.arg(qint64(mi.hblkhd))
			.arg(qint64(mi.uordblks))
			.arg(qint64(mi.fordblks))
			.arg(qint64(mi.keepcost));
#else
		allocJson = QStringLiteral("{\"allocator\":\"unknown\"}");
#endif // __GLIBC__
	}
	auto sessionsJson = QStringList();
	if (Core::IsAppLaunched()) {
		for (const auto &account : Core::App().domain().orderedAccounts()) {
			if (account->sessionExists()) {
				sessionsJson.push_back(account->session().data().memoryStatsJson());
			}
		}
	}
	const auto json = QString(
		"{\"pid\":%1,\"smaps_kb\":{\"rss\":%2,\"pss\":%3,\"pss_anon\":%4,"
		"\"pss_file\":%5,\"pss_shmem\":%6,\"swap\":%7,\"swap_pss\":%8,\"anon_huge\":%9},"
		"\"pixmap_cache_limit_kb\":%10,\"allocator\":%11,\"sessions\":[%12]}\n")
		.arg(pid)
		.arg(parseKb("Rss:"))
		.arg(parseKb("Pss:"))
		.arg(parseKb("Pss_Anon:"))
		.arg(parseKb("Pss_File:"))
		.arg(parseKb("Pss_Shmem:"))
		.arg(parseKb("Swap:"))
		.arg(parseKb("SwapPss:"))
		.arg(parseKb("AnonHugePages:"))
		.arg(QPixmapCache::cacheLimit())
		.arg(allocJson)
		.arg(sessionsJson.join(','));
	QSaveFile out(QStringLiteral("/tmp/ayugram-mem-%1.json").arg(pid));
	if (out.open(QIODevice::WriteOnly)) {
		out.write(json.toUtf8());
		out.commit();
	}
}

class Application : public Gio::impl::ApplicationImpl {
public:
	Application();

	void before_emit_(GLib::Variant platformData) noexcept override {
		if (Platform::IsWayland()) {
			static const auto keys = {
				"activation-token",
				"desktop-startup-id",
			};
			for (const auto &key : keys) {
				if (auto token = platformData.lookup_value(key)) {
					qputenv(
						"XDG_ACTIVATION_TOKEN",
						token.get_string(nullptr).c_str());
					break;
				}
			}
		}
	}

	void activate_() noexcept override {
		Core::Sandbox::Instance().customEnterFromEventLoop([] {
			Core::App().activate();
		});
	}

	void open_(
			gi::Collection<gi::DSpan, ::GFile*, gi::transfer_none_t> files,
			const gi::cstring_v hint) noexcept override {
		for (auto file : files) {
			QFileOpenEvent e(QUrl(QString::fromStdString(file.get_uri())));
			QGuiApplication::sendEvent(qApp, &e);
		}
	}

	void add_platform_data_(
			GLib::VariantBuilder_Ref builder) noexcept override {
		if (Platform::IsWayland()) {
			const auto token = qgetenv("XDG_ACTIVATION_TOKEN");
			if (!token.isEmpty()) {
				builder.add_value(
					GLib::Variant::new_dict_entry(
						GLib::Variant::new_string("activation-token"),
						GLib::Variant::new_variant(
							GLib::Variant::new_string(token.toStdString()))));
				qunsetenv("XDG_ACTIVATION_TOKEN");
			}
		}
	}
};

Application::Application()
: Gio::impl::ApplicationImpl(this) {
	const auto appId = QGuiApplication::desktopFileName().toStdString();
	if (Gio::Application::id_is_valid(appId)) {
		set_application_id(appId);
	}
	set_flags(Gio::ApplicationFlags::HANDLES_OPEN_);

	auto actionMap = Gio::ActionMap(*this);

	auto quitAction = Gio::SimpleAction::new_("quit");
	quitAction.signal_activate().connect([](
			Gio::SimpleAction,
			GLib::Variant parameter) {
		Core::Sandbox::Instance().customEnterFromEventLoop([] {
			Core::Quit();
		});
	});
	actionMap.add_action(quitAction);
}

gi::ref_ptr<Application> MakeApplication() {
	const auto result = gi::make_ref<Application>();
	if (const auto registered = result->register_(); !registered) {
		LOG(("App Error: Failed to register: %1").arg(
			registered.error().message_().c_str()));
		return nullptr;
	}
	return result;
}

class LinuxIntegration final : public Integration, public base::has_weak_ptr {
public:
	LinuxIntegration();
	~LinuxIntegration();

	void init() override;

private:
	[[nodiscard]] XdpInhibit::Inhibit inhibit() {
		return _inhibitProxy;
	}

	void initInhibit();

	const gi::ref_ptr<Application> _application;
	XdpInhibit::InhibitProxy _inhibitProxy;
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
	base::Platform::XDP::SettingWatcher _darkModeWatcher;
#endif // Qt < 6.5.0
	base::qt_connection _memoryTrim;
	base::qt_connection _appStateChanged;
	crl::time _memoryTrimmed = 0;
	crl::time _backgroundCompacted = 0;
	crl::time _softCompacted = 0;
	crl::time _lastActiveTime = 0;
	crl::time _lastWindowProbe = 0;
	std::unique_ptr<QSocketNotifier> _signalNotifier;
	struct sigaction _oldSigUsr2 = {};
	bool _sigUsr2Installed = false;
};

LinuxIntegration::LinuxIntegration()
: _application(MakeApplication())
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
, _darkModeWatcher(
	"org.freedesktop.appearance",
	"color-scheme",
	[](GLib::Variant value) {
		Core::Sandbox::Instance().customEnterFromEventLoop([&] {
			Core::App().settings().setSystemDarkMode(value.get_uint32() == 1);
		});
})
#endif // Qt < 6.5.0
{
	LOG(("Icon theme: %1").arg(QIcon::themeName()));
	LOG(("Fallback icon theme: %1").arg(QIcon::fallbackThemeName()));

	if (!QCoreApplication::eventDispatcher()->inherits(
		"QEventDispatcherGlib")) {
		g_warning("Qt is running without GLib event loop integration, "
			"expect various functionality to not to work.");
	}

	if (::pipe2(gSignalPipeFds, O_NONBLOCK | O_CLOEXEC) == 0) {
		struct sigaction sa = {};
		sa.sa_handler = HandleDumpMemorySignal;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_RESTART;
		if (::sigaction(SIGUSR2, &sa, &_oldSigUsr2) == 0) {
			_sigUsr2Installed = true;
			_signalNotifier = std::make_unique<QSocketNotifier>(
				gSignalPipeFds[0],
				QSocketNotifier::Read);
			QObject::connect(
				_signalNotifier.get(),
				&QSocketNotifier::activated,
				[=] {
					char buf[16];
					while (::read(gSignalPipeFds[0], buf, sizeof(buf)) > 0) {
					}
					DumpMemoryStatsToFile();
				});
		} else {
			LOG(("Memory: failed to install SIGUSR2 handler (errno=%1).").arg(errno));
			::close(gSignalPipeFds[0]);
			::close(gSignalPipeFds[1]);
			gSignalPipeFds[0] = gSignalPipeFds[1] = -1;
		}
	} else {
		LOG(("Memory: failed to create SIGUSR2 pipe (errno=%1).").arg(errno));
	}

	_lastActiveTime = crl::now();
	if (const auto guiApp = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
		_appStateChanged = QObject::connect(
			guiApp,
			&QGuiApplication::applicationStateChanged,
			[=](Qt::ApplicationState state) {
				if (state == Qt::ApplicationActive) {
					_lastActiveTime = crl::now();
				}
			});
	}

	_memoryTrim = QObject::connect(
		QCoreApplication::eventDispatcher(),
		&QAbstractEventDispatcher::aboutToBlock,
		[=] {
			const auto now = crl::now();
			const auto trimInterval = ResolveMallctl() ? 60000 : 10000;
			const auto dueTrim = (now - _memoryTrimmed >= trimInterval);
			const auto dueProbe = (now - _lastWindowProbe >= 15000);
			if (!dueTrim && !dueProbe) {
				return;
			}
			if (dueProbe) {
				_lastWindowProbe = now;
				const auto anyVisible = AnyWindowVisible();
				if (!anyVisible && (now - _backgroundCompacted >= 60000)) {
					_backgroundCompacted = now;
					_softCompacted = now;
					QPixmapCache::clear();
					Ui::Text::DefaultSpoilerCache()->reset();
					if (Core::IsAppLaunched()) {
						for (const auto &account : Core::App().domain().orderedAccounts()) {
							if (account->sessionExists()) {
								account->session().data().compactMemory(true);
							}
						}
					}
					PurgeAllocator();
					_memoryTrimmed = now;
					return;
				}
				if (anyVisible) {
					if (AnyWindowActive()) {
						_lastActiveTime = now;
					} else if ((now - _lastActiveTime >= 90000)
						&& (now - _softCompacted >= 90000)) {
						_softCompacted = now;
						QPixmapCache::clear();
						Ui::Text::DefaultSpoilerCache()->reset();
						if (Core::IsAppLaunched()) {
							for (const auto &account : Core::App().domain().orderedAccounts()) {
								if (account->sessionExists()) {
									account->session().data().compactMemory(false);
								}
							}
						}
						PurgeAllocator();
						_memoryTrimmed = now;
						return;
					}
				}
			}
			if (dueTrim) {
				PurgeAllocator();
				_memoryTrimmed = now;
			}
		});
}

LinuxIntegration::~LinuxIntegration() {
	if (_sigUsr2Installed) {
		::sigaction(SIGUSR2, &_oldSigUsr2, nullptr);
		_sigUsr2Installed = false;
	}
	_signalNotifier.reset();
	if (gSignalPipeFds[1] >= 0) {
		::close(gSignalPipeFds[1]);
		gSignalPipeFds[1] = -1;
	}
	if (gSignalPipeFds[0] >= 0) {
		::close(gSignalPipeFds[0]);
		gSignalPipeFds[0] = -1;
	}
}

void LinuxIntegration::init() {
	XdpInhibit::InhibitProxy::new_for_bus(
		Gio::BusType::SESSION_,
		Gio::DBusProxyFlags::NONE_,
		base::Platform::XDP::kService,
		base::Platform::XDP::kObjectPath,
		crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
			_inhibitProxy = XdpInhibit::InhibitProxy::new_for_bus_finish(
				res,
				nullptr);

			initInhibit();
		}));
}

void LinuxIntegration::initInhibit() {
	if (!_inhibitProxy) {
		return;
	}

	std::string uniqueName = _inhibitProxy.get_connection().get_unique_name();
	uniqueName.erase(0, 1);
	uniqueName.replace(uniqueName.find('.'), 1, 1, '_');

	const auto handleToken = "tdesktop"
		+ std::to_string(base::RandomValue<uint>());

	const auto sessionHandleToken = "tdesktop"
		+ std::to_string(base::RandomValue<uint>());

	const auto sessionHandle = base::Platform::XDP::kObjectPath
		+ std::string("/session/")
		+ uniqueName
		+ '/'
		+ sessionHandleToken;

	inhibit().signal_state_changed().connect([
		mySessionHandle = sessionHandle
	](
			XdpInhibit::Inhibit,
			const std::string &sessionHandle,
			GLib::Variant state) {
		if (sessionHandle != mySessionHandle) {
			return;
		}

		Core::App().setScreenIsLocked(
			GLib::VariantDict::new_(
				state
			).lookup_value(
				"screensaver-active"
			).get_boolean()
		);
	});

	inhibit().call_create_monitor(
		"",
		GLib::Variant::new_array({
			GLib::Variant::new_dict_entry(
				GLib::Variant::new_string("handle_token"),
				GLib::Variant::new_variant(
					GLib::Variant::new_string(handleToken))),
			GLib::Variant::new_dict_entry(
				GLib::Variant::new_string("session_handle_token"),
				GLib::Variant::new_variant(
					GLib::Variant::new_string(sessionHandleToken))),
		}),
		nullptr);
}

} // namespace

std::unique_ptr<Integration> CreateIntegration() {
	return std::make_unique<LinuxIntegration>();
}

} // namespace Platform
