#ifndef EXTERNALEDITOR_H
#define EXTERNALEDITOR_H

#include <functional>

#include <QList>
#include <QString>
#include <QStringList>

class QMenu;
class QWidget;

namespace ExternalEditor
{

struct Editor
{
    QString Name;
    QString Program;
    QStringList Args;
};

QList<Editor> Detect();
QString Current();
bool Open(const QString& file, int line, QString& error);
void FillMenu(QMenu* menu, QWidget* parent, std::function<void()> changed);
QString Describe();

}

#endif
