#include "QmlSandbox.h"

#include "LogosQmlBridge.h"

#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QQmlContext>
#include <QQmlNetworkAccessManagerFactory>
#include <QTimer>

namespace {

bool isPathWithinDir(const QString& candidatePath, const QString& rootDir) {
    if (rootDir.isEmpty()) return false;
    const QString canonRoot = QDir(rootDir).canonicalPath();
    if (canonRoot.isEmpty()) return false;
    QString canonCand = QFileInfo(candidatePath).canonicalFilePath();
    if (canonCand.isEmpty()) {
        canonCand = QDir::cleanPath(QFileInfo(candidatePath).absoluteFilePath());
    }
    if (canonCand == canonRoot) return true;
    return canonCand.startsWith(canonRoot + QLatin1Char('/'));
}

class BlockedNetworkReply final : public QNetworkReply {
public:
    explicit BlockedNetworkReply(const QNetworkRequest& req, QObject* parent = nullptr)
        : QNetworkReply(parent) {
        setRequest(req);
        setUrl(req.url());
        setOpenMode(QIODevice::ReadOnly);
        setError(QNetworkReply::ContentAccessDenied,
                 QStringLiteral("QmlSandbox: network access is disabled for UI views"));
        QTimer::singleShot(0, this, [this]() {
            emit errorOccurred(QNetworkReply::ContentAccessDenied);
            emit finished();
        });
    }

    void abort() override {}
    qint64 bytesAvailable() const override { return 0; }

protected:
    qint64 readData(char*, qint64) override { return -1; }
};

class BlockingNetworkAccessManager final : public QNetworkAccessManager {
public:
    explicit BlockingNetworkAccessManager(QObject* parent = nullptr)
        : QNetworkAccessManager(parent) {}

protected:
    QNetworkReply* createRequest(Operation op,
                                 const QNetworkRequest& req,
                                 QIODevice* outgoingData) override {
        Q_UNUSED(op);
        Q_UNUSED(outgoingData);
        return new BlockedNetworkReply(req, this);
    }
};

}  // namespace

class QmlSandbox::SandboxUrlInterceptor final : public QQmlAbstractUrlInterceptor {
public:
    explicit SandboxUrlInterceptor(const QmlSandbox* owner) : owner_(owner) {}

    QUrl intercept(const QUrl& path, DataType type) override {
        Q_UNUSED(type);
        if (owner_->isUrlAllowed(path)) {
            return path;
        }
        return QUrl(QStringLiteral("sandbox-blocked:///denied"));
    }

private:
    const QmlSandbox* owner_;
};

class QmlSandbox::BlockingNetworkAccessManagerFactory final : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager* create(QObject* parent) override {
        return new BlockingNetworkAccessManager(parent);
    }
};

QmlSandbox::QmlSandbox(LogosQmlBridge* bridge, QObject* parent)
    : QObject(parent)
    , bridge_(bridge) {
    configureEngine();
}

QmlSandbox::~QmlSandbox() {
    unload();
    if (engine_ && url_interceptor_) {
        engine_->removeUrlInterceptor(url_interceptor_.get());
    }
}

void QmlSandbox::configureEngine() {
    engine_ = std::make_unique<QQmlEngine>();
    url_interceptor_ = std::make_unique<SandboxUrlInterceptor>(this);
    nam_factory_ = std::make_unique<BlockingNetworkAccessManagerFactory>();

    engine_->addUrlInterceptor(url_interceptor_.get());
    engine_->setNetworkAccessManagerFactory(nam_factory_.get());

    if (bridge_) {
        QQmlEngine::setObjectOwnership(bridge_, QQmlEngine::CppOwnership);
        engine_->rootContext()->setContextProperty(QStringLiteral("logos"), bridge_);
    }
}

void QmlSandbox::setAppRootDir(const QString& dirPath) {
    app_root_dir_ = QDir(dirPath).absolutePath();
    if (engine_ && !app_root_dir_.isEmpty()) {
        engine_->addImportPath(app_root_dir_);
    }
}

void QmlSandbox::addAllowedImportDir(const QString& dirPath) {
    const QString abs = QDir(dirPath).absolutePath();
    if (!allowed_import_dirs_.contains(abs)) {
        allowed_import_dirs_.append(abs);
        if (engine_) engine_->addImportPath(abs);
    }
}

bool QmlSandbox::isUrlAllowed(const QUrl& url) const {
    const QString scheme = url.scheme().toLower();
    // Always allow Qt built-in qrc resources (QtQuick / QtQml / QtControls builtins).
    if (scheme == QLatin1String("qrc") || scheme.isEmpty()) {
        return true;
    }
    // Block all remote network schemes (http, https, ftp, ws, wss, etc.).
    if (scheme != QLatin1String("file")) {
        return false;
    }

    const QString local = url.toLocalFile();
    if (isPathWithinDir(local, app_root_dir_)) {
        return true;
    }
    for (const QString& dir : allowed_import_dirs_) {
        if (isPathWithinDir(local, dir)) return true;
    }
    // Allow Qt's own system QML import paths (e.g. /nix/store/.../lib/qt-6/qml).
    if (engine_) {
        for (const QString& imp : engine_->importPathList()) {
            if (!imp.isEmpty() && imp != QLatin1String(".") && isPathWithinDir(local, imp)) {
                return true;
            }
        }
    }
    return false;
}

bool QmlSandbox::loadFile(const QString& qmlFilePath, QString* errorOut) {
    unload();
    last_errors_.clear();

    const QUrl url = QUrl::fromLocalFile(QFileInfo(qmlFilePath).absoluteFilePath());
    if (!isUrlAllowed(url)) {
        const QString msg = QStringLiteral("QmlSandbox: refused to load QML outside allowed app root: ") + qmlFilePath;
        if (errorOut) *errorOut = msg;
        return false;
    }

    loaded_file_ = qmlFilePath;
    component_ = std::make_unique<QQmlComponent>(engine_.get(), url);
    if (component_->isError()) {
        last_errors_ = component_->errors();
        if (errorOut) *errorOut = component_->errorString();
        component_.reset();
        return false;
    }

    root_object_.reset(component_->create());
    if (!root_object_) {
        last_errors_ = component_->errors();
        if (errorOut) *errorOut = component_->errorString();
        component_.reset();
        return false;
    }
    return true;
}

bool QmlSandbox::reload(QString* errorOut) {
    if (loaded_file_.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("QmlSandbox: no file loaded");
        return false;
    }
    if (bridge_) {
        bridge_->abandonPendingIntents();
        bridge_->abandonPendingCalls();
    }
    const QString path = loaded_file_;
    unload();
    if (engine_) {
        engine_->clearComponentCache();
    }
    return loadFile(path, errorOut);
}

void QmlSandbox::unload() {
    root_object_.reset();
    component_.reset();
}
