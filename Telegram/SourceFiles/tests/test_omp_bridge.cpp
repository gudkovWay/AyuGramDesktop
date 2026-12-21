#include "ayu/features/omp_protocol.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <iostream>

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	auto failures = 0;
	const auto check = [&](bool ok, const char *name) {
		if (!ok) { ++failures; std::cerr << "FAILED: " << name << '\n'; }
	};
	using namespace Ayu::Omp;
	check(ParseCommand(QStringLiteral(".cdx че это")).kind == CommandKind::Ask, "native .cdx dispatch");
	check(ParseCommand(QStringLiteral(".cdx\nче это")).prompt == QString::fromUtf8("че это"), "multiline owner request");
	for (const auto &text : { "hello .cdx x", ".cdxfoo x", "`.cdx x`", ".cdxstop unexpected" }) {
		check(ParseCommand(QString::fromUtf8(text)).kind == CommandKind::None, "noncommands retain normal sending");
	}
	check(ParseCommand(QStringLiteral(".cdxstop")).kind == CommandKind::Stop, "cancel is explicit");
	check(ParseCommand(QStringLiteral(".cdxstatus")).kind == CommandKind::Status, "status is explicit");
	check(ParseCommand(QStringLiteral(".cdxnew x")).kind == CommandKind::New, "new context is explicit");
	const auto original = QString::fromUtf8("😺").repeated(4000) + QStringLiteral("\nend");
	const auto parts = SplitText(original);
	check(parts.join(QString()) == original, "long outputs lose no content");
	for (const auto &part : parts) {
		check(part.size() <= 3500, "parts respect UTF-16 ceiling");
		check(!part.front().isLowSurrogate() && !part.back().isHighSurrogate(), "no split surrogate pair");
	}
	auto frames = Frames();
	const auto first = QJsonDocument(QJsonObject{{"type", "status"}, {"text", QString::fromUtf8("😺 да")}}).toJson(QJsonDocument::Compact) + '\n';
	check(frames.append(first.left(12)).empty(), "incomplete IPC frame is not consumed");
	const auto decoded = frames.append(first.mid(12) + QByteArray("{\"type\":\"completed\"}\n"));
	check(decoded.size() == 2 && decoded.front().value("text").toString() == QString::fromUtf8("😺 да"), "fragmented multi-frame UTF-8 transport");
	(void)frames.append(QByteArray("not-json\n"));
	check(frames.failed(), "malformed IPC fails closed");
	auto oversized = Frames();
	(void)oversized.append(QByteArray(8 * 1024 * 1024 + 1, 'x'));
	check(oversized.failed(), "unbounded subprocess output rejected");
	std::cout << "OMP native protocol: " << failures << " failures\n";
	return failures ? 1 : 0;
}
