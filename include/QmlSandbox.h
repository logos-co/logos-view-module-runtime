#pragma once

#include <QDir>
#include <QObject>
#include <QQmlAbstractUrlInterceptor>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <memory>

class LogosQmlBridge;

// ── QmlSandbox ───────────────────────────────────────────────────────────────
//
// Confines untrusted UI app QML views inside Basecamp's host-shell QQmlEngine:
//   - Blocks network URLs (`http:`, `https:`, `ftp:`, `ws:`, `wss:`) and disables
//     XMLHttpRequest / remote QML imports via QQmlAbstractUrlInterceptor +
//     failing QQmlNetworkAccessManagerFactory.
//   - Restricts `file:` access strictly to the app's verified QML root directory
//     (and optional allowlisted theme/import directories such as `Logos.Theme`).
//   - Injects `logos` (`LogosQmlBridge*`, CppOwnership) into the root context.
//   - Supports clean reload() that bumps bridge call/intent generations before
//     tearing down the old root item.
class QmlSandbox : public QObject {
    Q_OBJECT
public:
    explicit QmlSandbox(LogosQmlBridge* bridge, QObject* parent = nullptr);
    ~QmlSandbox() override;

    // Configures the verified root directory for this app's QML resources.
    void setAppRootDir(const QString& dirPath);
    QString appRootDir() const { return app_root_dir_; }

    // Adds an extra read-only QML import directory (e.g. Basecamp's `Logos.Theme`).
    void addAllowedImportDir(const QString& dirPath);

    // Loads `qmlFilePath` (must reside inside `appRootDir()`), creating the root QObject.
    bool loadFile(const QString& qmlFilePath, QString* errorOut = nullptr);

    // Reloads the previously loaded QML file safely (bumps bridge generations first).
    bool reload(QString* errorOut = nullptr);

    // Destroys the current root QObject cleanly.
    void unload();

    QQmlEngine* engine() const noexcept { return engine_.get(); }
    QObject* rootObject() const noexcept { return root_object_.get(); }
    QList<QQmlError> lastErrors() const { return last_errors_; }

    // Checks whether `url` is permitted by this sandbox's URL policy.
    bool isUrlAllowed(const QUrl& url) const;

private:
    class SandboxUrlInterceptor;
    class BlockingNetworkAccessManagerFactory;

    void configureEngine();

    LogosQmlBridge* bridge_ = nullptr;
    QString app_root_dir_;
    QStringList allowed_import_dirs_;
    QString loaded_file_;

    std::unique_ptr<QQmlEngine> engine_;
    std::unique_ptr<SandboxUrlInterceptor> url_interceptor_;
    std::unique_ptr<BlockingNetworkAccessManagerFactory> nam_factory_;
    std::unique_ptr<QQmlComponent> component_;
    std::unique_ptr<QObject> root_object_;
    QList<QQmlError> last_errors_;
};
