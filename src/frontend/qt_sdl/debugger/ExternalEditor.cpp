#include <algorithm>

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>
#include <QVersionNumber>

#include "ExternalEditor.h"
#include "Config.h"

namespace ExternalEditor
{

namespace
{

const char* const ChoiceKey = "Debugger.Editor";
const char* const CommandKey = "Debugger.EditorCommand";
const QString SystemDefault = "System default";
const QString Custom = "Custom";

#ifdef Q_OS_WIN
QString EnvDir(const char* name)
{
    return QDir::fromNativeSeparators(qEnvironmentVariable(name));
}
#endif

QString FindTool(const QString& name)
{
    QString found = QStandardPaths::findExecutable(name);
#ifndef Q_OS_WIN
    if (found.isEmpty())
        found = QStandardPaths::findExecutable(name,
            {"/usr/local/bin", "/opt/homebrew/bin", QDir::homePath() + "/.local/bin", "/snap/bin"});
#endif
    return found;
}

void Add(QList<Editor>& out, const QString& name, const QString& program, const QStringList& args)
{
    if (program.isEmpty() || !QFileInfo(program).isFile())
        return;
    for (const Editor& e : out)
        if (e.Name == name)
            return;
    out.push_back({name, QDir::cleanPath(program), args});
}

struct CodeKind
{
    const char* Name;
    const char* Cli;
    const char* Folder;
    const char* Exe;
    const char* App;
};

const CodeKind CodeKinds[] = {
    {"Visual Studio Code", "code", "Microsoft VS Code", "Code.exe", "Visual Studio Code.app"},
    {"Visual Studio Code Insiders", "code-insiders", "Microsoft VS Code Insiders", "Code - Insiders.exe", "Visual Studio Code - Insiders.app"},
    {"VSCodium", "codium", "VSCodium", "VSCodium.exe", "VSCodium.app"},
    {"Cursor", "cursor", "cursor", "Cursor.exe", "Cursor.app"},
};

void AddCodeEditors(QList<Editor>& out)
{
    const QStringList args = {"--goto", "{file}:{line}"};
    for (const CodeKind& k : CodeKinds)
    {
#if defined(Q_OS_WIN)
        QString cli = QStandardPaths::findExecutable(QString(k.Cli) + ".cmd");
        if (!cli.isEmpty())
            Add(out, k.Name, QFileInfo(cli).absolutePath() + "/../" + k.Exe, args);
        Add(out, k.Name, EnvDir("LOCALAPPDATA") + "/Programs/" + k.Folder + "/" + k.Exe, args);
        Add(out, k.Name, EnvDir("ProgramFiles") + "/" + k.Folder + "/" + k.Exe, args);
#else
        Add(out, k.Name, FindTool(k.Cli), args);
#if defined(Q_OS_MACOS)
        for (const QString& apps : {QString("/Applications"), QDir::homePath() + "/Applications"})
            for (const QString& cli : {QString(k.Cli), QString("code")})
                Add(out, k.Name, apps + "/" + k.App + "/Contents/Resources/app/bin/" + cli, args);
#endif
#endif
    }
}

QString LaunchOs()
{
#if defined(Q_OS_WIN)
    return "Windows";
#elif defined(Q_OS_MACOS)
    return "macOS";
#else
    return "Linux";
#endif
}

QString LaunchArch()
{
    QString arch = QSysInfo::currentCpuArchitecture();
    if (arch == "x86_64")
        return "amd64";
    if (arch == "arm64")
        return "aarch64";
    return arch;
}

QStringList Subdirs(const QString& dir, const QStringList& filter = {})
{
    QStringList out;
    for (const QFileInfo& info : QDir(dir).entryInfoList(filter, QDir::Dirs | QDir::NoDotAndDotDot))
        out << info.absoluteFilePath();
    return out;
}

QStringList JetBrainsDirs()
{
    QStringList dirs;
    QStringList parents;
#if defined(Q_OS_WIN)
    parents << EnvDir("ProgramFiles") + "/JetBrains" << EnvDir("LOCALAPPDATA") + "/Programs"
            << EnvDir("LOCALAPPDATA") + "/JetBrains/Toolbox/apps";
#elif defined(Q_OS_MACOS)
    for (const QString& apps : {QString("/Applications"), QDir::homePath() + "/Applications"})
        for (const QString& app : Subdirs(apps, {"*.app"}))
            dirs << app + "/Contents/Resources";
#else
    parents << QDir::homePath() + "/.local/share/JetBrains/Toolbox/apps" << "/opt" << "/opt/jetbrains" << "/snap";
#endif
    for (const QString& parent : parents)
        for (const QString& sub : Subdirs(parent))
        {
            dirs << sub << sub + "/current";
            for (const QString& channel : Subdirs(sub, {"ch-*"}))
                dirs << Subdirs(channel);
        }
    return dirs;
}

struct Product
{
    Editor Ed;
    QVersionNumber Build;
};

void ReadProduct(const QString& dir, QList<Product>& found)
{
    QFile file(dir + "/product-info.json");
    if (!file.open(QIODevice::ReadOnly))
        return;
    QJsonObject info = QJsonDocument::fromJson(file.readAll()).object();
    QString name = info["name"].toString();
    if (name.isEmpty() || name.contains("Gateway"))
        return;
    QString launcher;
    for (const QJsonValue& value : info["launch"].toArray())
    {
        QJsonObject launch = value.toObject();
        if (launch["os"].toString() == LaunchOs() && (launcher.isEmpty() || launch["arch"].toString() == LaunchArch()))
            launcher = launch["launcherPath"].toString();
    }
    QString program = QDir::cleanPath(dir + "/" + launcher);
    if (launcher.isEmpty() || !QFileInfo(program).isFile())
        return;
    Product product = {{name, program, {"--line", "{line}", "{file}"}},
        QVersionNumber::fromString(info["buildNumber"].toString())};
    for (Product& p : found)
        if (p.Ed.Name == name)
        {
            if (product.Build > p.Build)
                p = product;
            return;
        }
    found.push_back(product);
}

void AddJetBrains(QList<Editor>& out)
{
    QList<Product> products;
    for (const QString& dir : JetBrainsDirs())
        ReadProduct(dir, products);
    const QStringList cppFirst = {"CLion", "JetBrains Rider", "IntelliJ IDEA"};
    auto rank = [&cppFirst](const QString& name) {
        for (int i = 0; i < cppFirst.size(); i++)
            if (name.startsWith(cppFirst[i]))
                return i;
        return (int)cppFirst.size();
    };
    std::sort(products.begin(), products.end(), [&rank](const Product& a, const Product& b) {
        if (rank(a.Ed.Name) != rank(b.Ed.Name))
            return rank(a.Ed.Name) < rank(b.Ed.Name);
        return a.Ed.Name.compare(b.Ed.Name, Qt::CaseInsensitive) < 0;
    });
    for (const Product& p : products)
        Add(out, p.Ed.Name, p.Ed.Program, p.Ed.Args);
}

void AddOthers(QList<Editor>& out)
{
    const QStringList colon = {"{file}:{line}"};
#if defined(Q_OS_WIN)
    QString programs = EnvDir("ProgramFiles");
    Add(out, "Sublime Text", FindTool("subl.exe"), colon);
    Add(out, "Sublime Text", programs + "/Sublime Text/subl.exe", colon);
    Add(out, "Notepad++", FindTool("notepad++.exe"), {"-n{line}", "{file}"});
    Add(out, "Notepad++", programs + "/Notepad++/notepad++.exe", {"-n{line}", "{file}"});
    Add(out, "Zed", FindTool("zed.exe"), colon);
#else
    Add(out, "Sublime Text", FindTool("subl"), colon);
    Add(out, "Zed", FindTool("zed"), colon);
#if defined(Q_OS_MACOS)
    Add(out, "Sublime Text", "/Applications/Sublime Text.app/Contents/SharedSupport/bin/subl", colon);
    Add(out, "Zed", "/Applications/Zed.app/Contents/MacOS/cli", colon);
#endif
#endif
}

const QList<Editor>& Cached(bool refresh = false)
{
    static QList<Editor> editors;
    static bool detected = false;
    if (refresh || !detected)
    {
        editors = Detect();
        detected = true;
    }
    return editors;
}

bool Resolve(Editor& out)
{
    Config::Table cfg = Config::GetGlobalTable();
    QString choice = cfg.GetQString(ChoiceKey);
    if (choice == SystemDefault)
        return false;
    if (choice == Custom)
    {
        QStringList parts = QProcess::splitCommand(cfg.GetQString(CommandKey));
        if (parts.isEmpty())
            return false;
        out.Name = QFileInfo(parts.first()).completeBaseName();
        out.Program = parts.takeFirst();
        out.Args = parts;
        return true;
    }
    for (const Editor& e : Cached())
        if (choice.isEmpty() || e.Name == choice)
        {
            out = e;
            return true;
        }
    return false;
}

void Choose(const QString& value)
{
    Config::Table cfg = Config::GetGlobalTable();
    cfg.SetQString(ChoiceKey, value);
    Config::Save();
}

}

QList<Editor> Detect()
{
    QList<Editor> out;
    AddCodeEditors(out);
    AddJetBrains(out);
    AddOthers(out);
    return out;
}

QString Current()
{
    Editor editor;
    return Resolve(editor) ? editor.Name : QString();
}

bool Open(const QString& file, int line, QString& error)
{
    QString native = QDir::toNativeSeparators(file);
    Editor editor;
    if (!Resolve(editor))
    {
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(file)))
            return true;
        error = "No program is set to open " + native;
        return false;
    }
    QString number = QString::number(std::max(1, line));
    QStringList args;
    bool named = false;
    for (QString arg : editor.Args)
    {
        named |= arg.contains("{file}");
        args << arg.replace("{line}", number).replace("{file}", native);
    }
    if (!named)
        args << native;
    if (QProcess::startDetached(editor.Program, args, QFileInfo(file).absolutePath()))
        return true;
    error = "Cannot start " + QDir::toNativeSeparators(editor.Program);
    return false;
}

void FillMenu(QMenu* menu, QWidget* parent, std::function<void()> changed)
{
    menu->setToolTipsVisible(true);
    QObject::connect(menu, &QMenu::aboutToShow, menu, [menu, parent, changed] {
        menu->clear();
        Config::Table cfg = Config::GetGlobalTable();
        QString choice = cfg.GetQString(ChoiceKey);
        const QList<Editor>& editors = Cached(true);
        auto add = [&](const QString& text, const QString& value) {
            QAction* action = menu->addAction(text);
            action->setCheckable(true);
            action->setChecked(choice == value);
            QObject::connect(action, &QAction::triggered, menu, [value, changed] {
                Choose(value);
                if (changed)
                    changed();
            });
            return action;
        };
        add("Automatic (" + (editors.isEmpty() ? SystemDefault.toLower() : editors.first().Name) + ")", "");
        menu->addSeparator();
        for (const Editor& e : editors)
            add(e.Name, e.Name)->setToolTip(QDir::toNativeSeparators(e.Program));
        add(SystemDefault, SystemDefault)->setToolTip("Whatever the system opens the file type with, at the first line");
        QAction* custom = menu->addAction("Custom command...");
        custom->setCheckable(true);
        custom->setChecked(choice == Custom);
        custom->setToolTip(cfg.GetQString(CommandKey));
        QObject::connect(custom, &QAction::triggered, menu, [parent, changed] {
            Config::Table cfg = Config::GetGlobalTable();
            bool ok;
            QString command = QInputDialog::getText(parent, "External editor",
                "Command line; {file} and {line} are replaced, and the file goes last without {file}:",
                QLineEdit::Normal, cfg.GetQString(CommandKey), &ok).trimmed();
            if (!ok || command.isEmpty())
                return;
            cfg.SetQString(CommandKey, command);
            Choose(Custom);
            if (changed)
                changed();
        });
    });
}

QString Describe()
{
    Editor current;
    QStringList lines = {"current=" + (Resolve(current) ? current.Name : SystemDefault)};
    for (const Editor& e : Cached(true))
        lines << e.Name + "\t" + e.Program + "\t" + e.Args.join(' ');
    return lines.join('\n');
}

}
