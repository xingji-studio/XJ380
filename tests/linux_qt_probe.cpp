// SPDX-License-Identifier: Apache-2.0
// Optional Linux userspace diagnostic, linked to the staged Qt public API.
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLibraryInfo>
#include <QtCore/QPluginLoader>
#include <QtGui/QGuiApplication>
#include <QtGui/QStyleHints>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unistd.h>

static void report(QJsonObject record)
{
    QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact);
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

int main(int argc, char **argv)
{
    bool    gui = false, load = false;
    QString pluginDirectory;
    for (int index = 1; index < argc; ++index)
    {
        gui  |= !std::strcmp(argv[index], "--gui");
        load |= !std::strcmp(argv[index], "--load");
        if (!std::strcmp(argv[index], "--plugin-dir") && index + 1 < argc)
            pluginDirectory = QString::fromLocal8Bit(argv[++index]);
    }
    report({
        {"phase",    "begin"                                },
        {"qt",       qVersion()                             },
        {"gui",      gui                                    },
        {"load",     load                                   },
        {"pid",      int(getpid())                          },
        {"platform", qEnvironmentVariable("QT_QPA_PLATFORM")}
    });
    // A crash in QGuiApplication construction must leave the begin record.
    std::unique_ptr<QCoreApplication> application;
    if (gui)
        application.reset(new QGuiApplication(argc, argv));
    else
        application.reset(new QCoreApplication(argc, argv));

    char target[4096];
    errno                = 0;
    ssize_t count        = readlink("/proc/self/exe", target, sizeof(target));
    int     error        = errno;
    QString path         = count >= 0 ? QString::fromLocal8Bit(target, count) : QString();
    QString qtPath       = QCoreApplication::applicationFilePath();
    QString argumentPath = QFileInfo(QString::fromLocal8Bit(argv[0])).canonicalFilePath();
    bool    valid        = count > 0 && path == qtPath && path == argumentPath;
    report({
        {"phase",         "executable"                                                },
        {"readlink",      path                                                        },
        {"errno",         error                                                       },
        {"qt_path",       qtPath                                                      },
        {"argv0_path",    argumentPath                                                },
        {"matches",       valid                                                       },
        {"plugins",       QLibraryInfo::path(QLibraryInfo::PluginsPath)               },
        {"library_paths", QJsonArray::fromStringList(QCoreApplication::libraryPaths())}
    });

    if (pluginDirectory.isEmpty()) pluginDirectory = QLibraryInfo::path(QLibraryInfo::PluginsPath);
    bool wayland = false, offscreen = false;
    for (const QString &kind : {QStringLiteral("platforms"), QStringLiteral("platformthemes")})
    {
        QString     directory = pluginDirectory + '/' + kind;
        QStringList entries   = QDir(directory).entryList({"*.so"}, QDir::Files);
        report({
            {"phase",   "directory"                        },
            {"path",    directory                          },
            {"entries", QJsonArray::fromStringList(entries)}
        });
        for (const QString &entry : entries)
        {
            QPluginLoader plugin(directory + '/' + entry);
            QJsonObject   metadata = plugin.metaData();
            bool          read     = !metadata.isEmpty();
            bool          loaded   = load && plugin.load();
            bool          required = kind == "platforms" && (entry == "libqwayland.so" || entry == "libqoffscreen.so");
            if (required) valid &= read && (!load || loaded);
            report({
                {"phase",    "plugin"            },
                {"kind",     kind                },
                {"file",     entry               },
                {"metadata", metadata            },
                {"required", required            },
                {"readable", read                },
                {"loaded",   loaded              },
                {"error",    plugin.errorString()}
            });
            wayland   |= kind == "platforms" && entry == "libqwayland.so" && read;
            offscreen |= kind == "platforms" && entry == "libqoffscreen.so" && read;
        }
    }
    valid &= wayland && offscreen;
    if (gui)
    {
        QStyleHints *hints  = QGuiApplication::styleHints();
        valid              &= hints != nullptr;
        report({
            {"phase",       "gui"                                 },
            {"platform",    QGuiApplication::platformName()       },
            {"style_hints", hints != nullptr                      },
            {"screens",     int(QGuiApplication::screens().size())}
        });
    }
    report({
        {"phase",  "done"},
        {"passed", valid }
    });
    return valid ? 0 : 1;
}
