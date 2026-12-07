#pragma once

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QString>

#include <cstdint>
#include <memory>

// ── LogosFileStream ──────────────────────────────────────────────────────────
//
// Host-shell Powerbox file-token seam ([AD-7], §2.3) so sandboxed UI backends
// (such as `storage_ui_backend` with `placement: "sandbox", permissions: []`)
// can upload/download user-picked files in bounded chunks without ever receiving
// raw host filesystem paths or ambient filesystem permissions.
//
// Plain abstract C++ interface (not a QObject; never reachable directly from QML).

namespace logos::view {

struct FileTokenMeta {
    QString filename;
    qint64 totalBytes = 0;
    bool valid = false;
};

class IFileStreamProvider {
public:
    virtual ~IFileStreamProvider() = default;

    // Returns metadata for a host-minted opaque file token (e.g. from `pickFile` intent).
    virtual FileTokenMeta describeToken(const QString& token) const = 0;

    // Reads up to `maxBytes` starting at `offset` from the file identified by `token`.
    // Returns empty QByteArray at EOF. Sets `*ok = false` on error/unknown token.
    virtual QByteArray readChunk(const QString& token,
                                 qint64 offset,
                                 int maxBytes,
                                 bool* ok) const = 0;
};

// Default host-side local-file token registry (maps opaque tokens minted by
// Basecamp's native QFileDialog to local files).
class LocalFileStreamProvider final : public IFileStreamProvider {
public:
    void registerToken(const QString& token, const QString& localPath) {
        tokens_.insert(token, localPath);
    }

    void revokeToken(const QString& token) {
        tokens_.remove(token);
    }

    FileTokenMeta describeToken(const QString& token) const override {
        FileTokenMeta meta;
        auto it = tokens_.constFind(token);
        if (it == tokens_.cend()) return meta;
        QFileInfo fi(it.value());
        if (!fi.exists() || !fi.isFile()) return meta;
        meta.filename = fi.fileName();
        meta.totalBytes = fi.size();
        meta.valid = true;
        return meta;
    }

    QByteArray readChunk(const QString& token,
                         qint64 offset,
                         int maxBytes,
                         bool* ok) const override {
        if (ok) *ok = false;
        auto it = tokens_.constFind(token);
        if (it == tokens_.cend() || offset < 0 || maxBytes <= 0) return {};
        QFile file(it.value());
        if (!file.open(QIODevice::ReadOnly)) return {};
        if (!file.seek(offset)) return {};
        QByteArray chunk = file.read(maxBytes);
        if (ok) *ok = true;
        return chunk;
    }

private:
    QHash<QString, QString> tokens_;
};

}  // namespace logos::view
