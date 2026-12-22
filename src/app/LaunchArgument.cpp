#include "LaunchArgument.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include "Url.h"

LaunchArgument classifyLaunchArgument(const QString& arg) {
    if (arg.isEmpty()) return {LaunchArgument::None, QString()};
    if (arg.contains('\n') || arg.contains('\r')) return {LaunchArgument::None, QString()};   // line-based instance protocol

    // feed: links come from "subscribe" buttons on websites (rill.desktop handles x-scheme-handler/feed).
    const bool feedLink = arg.startsWith("feed:", Qt::CaseInsensitive);
    const QUrl url(arg);
    if (!feedLink && (url.isLocalFile() || !arg.contains("://"))) {
        const QString path = url.isLocalFile() ? url.toLocalFile() : arg;
        if (path.contains('\n') || path.contains('\r')) return {LaunchArgument::None, {}};
        // Absolute, because a running instance would resolve a relative path against its own cwd.
        if (path.endsWith(".opml", Qt::CaseInsensitive)) return {LaunchArgument::ImportOpml, QFileInfo(path).absoluteFilePath()};
    }
    const QUrl web = rill::normalizeWebUrl(arg);
    if (web.isEmpty()) return {LaunchArgument::None, QString()};
    return {feedLink ? LaunchArgument::Subscribe : LaunchArgument::AddUrl, web.toString()};
}

namespace {
const QStringList kQueryValues{"--db", "--account", "--scope", "--since", "--after", "--limit", "--mode",
                                "--timeout", "--feed", "--title"};
const QStringList kQueryFlags{"--json", "--unread", "--starred", "--show-hidden", "--yes", "--full", "--stdin"};
const QStringList kLaunchValues{"--db", "--import", "--add", "--socket", "--width"};
const QStringList kLaunchFlags{"-h", "--help", "--help-all", "-v", "--version"};
// QGuiApplication consumes these before Rill parses its own options. Qt accepts one or two dashes.
const QStringList kQtValues{"-platform", "-platformpluginpath", "-platformtheme", "-plugin", "-qwindowgeometry",
                            "-qwindowicon", "-qwindowtitle", "-session", "-display", "-geometry"};
}

const QStringList& writeCommands() {
    static const QStringList commands{"read", "unread", "star", "unstar", "save", "discover", "subscribe",
                                      "unsubscribe", "import", "export", "refresh", "sync", "open"};
    return commands;
}

const QStringList& libraryCommands() {
    static const QStringList commands = QStringList{"status", "feeds", "folders", "accounts", "articles", "article", "search"}
                                        + writeCommands();
    return commands;
}

// The command word, after any command options and their values, which can be command names.
static QString commandWord(const QStringList& arguments) {
    for (int i = 1; i < arguments.size(); ++i) {
        const auto& arg = arguments[i];
        if (kQueryValues.contains(arg)) { ++i; continue; }
        if (kQueryFlags.contains(arg.section('=', 0, 0)) || kQueryValues.contains(arg.section('=', 0, 0))) continue;
        return arg;
    }
    return {};
}

bool isLibraryQuery(const QStringList& arguments) {
    return libraryCommands().contains(commandWord(arguments));
}

bool isWriteCommand(const QStringList& arguments) {
    const auto word = commandWord(arguments);
    if (writeCommands().contains(word)) return true;
    // Full article retrieval extracts and stores the page. "--" ends the options.
    const auto end = arguments.indexOf(QStringLiteral("--"));
    return word == "article" && arguments.mid(0, end < 0 ? arguments.size() : end).contains(QStringLiteral("--full"));
}

bool isBareWord(const QString& arg) {
    // A dotless name, as normalizeWebUrl trims it, including Unicode letters and underscores.
    static const QRegularExpression word(QStringLiteral(R"(^\s*[\p{L}_][\p{L}\p{M}\p{N}_-]*\s*$)"),
                                         QRegularExpression::UseUnicodePropertiesOption);
    return word.match(arg).hasMatch();
}

QString unknownCommand(const QStringList& arguments) {
    for (int i = 1; i < arguments.size(); ++i) {
        const auto& arg = arguments[i];
        if (arg == "--") return {};
        if (arg.startsWith('-')) {
            const auto name = arg.section('=', 0, 0);
            const bool valued = kLaunchValues.contains(name) || kQueryValues.contains(name)
                                || kQtValues.contains(name.startsWith("--") ? name.mid(1) : name);
            // Another option may take a value. Leave the launch to Qt and the GUI parser, which checks the
            // positional argument again once Qt has removed its own options.
            if (!valued && !kQueryFlags.contains(name) && !kLaunchFlags.contains(name)) return {};
            if (valued && !arg.contains('=')) ++i;
            continue;
        }
        return isBareWord(arg) ? arg : QString();
    }
    return {};
}
