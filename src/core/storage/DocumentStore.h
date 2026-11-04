#pragma once

#include <QObject>
#include <QVariantMap>
#include <QHash>
#include <QTimer>
#include <QReadWriteLock>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QQueue>

namespace Muyun {

/**
 * @brief 应用数据目录与 JSON 文档存储
 *
 * 对应原工程的 persistentStorage：数据落在 ~/.muyun/store/<name>.json，
 * 采用「内存缓存 + 防抖写盘 + 退出强制刷盘」策略，避免频繁 IO。
 */
class DocumentStore : public QObject
{
    Q_OBJECT
public:
    explicit DocumentStore(QObject *parent = nullptr);
    ~DocumentStore() override;

    static DocumentStore *instance();

    /// 数据根目录（~/.muyun）
    QString rootPath() const;
    /// 文档目录（~/.muyun/store）
    QString storeDir() const;
    /// 缓存目录
    QString cacheDir() const;
    /// 设置缓存目录（可自定义）
    void setCustomCacheDir(const QString &dir);
    QString customCacheDir() const;

    /// 读取文档（异步加载 + 内存缓存）
    QVariant read(const QString &docName, const QString &key,
                  const QVariant &defaultValue = QVariant());
    /// 同步读取（首次会从磁盘加载）
    QVariant readSync(const QString &docName, const QString &key,
                      const QVariant &defaultValue = QVariant());
    /// 读取整个文档
    QVariantMap readAll(const QString &docName);

    /// 写入（防抖落盘）
    void write(const QString &docName, const QString &key, const QVariant &value);
    void writeSync(const QString &docName, const QString &key, const QVariant &value);
    void writeAll(const QString &docName, const QVariantMap &data);

    /// 删除键
    void remove(const QString &docName, const QString &key);

    /// 立即把指定文档刷到磁盘（全部则传空）
    void flush(const QString &docName = QString());
    void flushAll();
    void flushAllSync();

    /// 打开数据目录（系统文件管理器）
    void openRootPath() const;

private:
    /// 后台写线程：序列化 + 写盘在独立线程执行，主线程零阻塞。
    /// ⚠ 收藏/歌单/播放器状态文档可能几千行，QJson 序列化 + 磁盘 IO 放在主线程
    ///   会让点击收藏、切歌等 UI 操作卡一下（用户反馈）。所有 flush 任务在此串行，
    ///   保证同一文档的写序（旧→新），并发调用不会被后发先至覆盖。
    class WriteThread : public QThread
    {
    public:
        explicit WriteThread(DocumentStore *owner) : QThread(owner), m_owner(owner) {}
        /// 投递一次写盘（snapshot 是独立快照，调用方不再持有）
        void enqueue(const QString &docName, const QVariantMap &snapshot,
                     const QString &path);
        /// 停止并等队列排空（析构用）
        void stopAndDrain();
        bool waitDrained(int ms = 5000);
    protected:
        void run() override;
    private:
        DocumentStore *m_owner = nullptr;
        QMutex m_mtx;
        QWaitCondition m_cond;
        QWaitCondition m_drained;
        struct Job {
            QString docName;
            QVariantMap snapshot;
            QString path;
        };
        QQueue<Job> m_jobs;
        bool m_stop = false;
        int m_activeJobs = 0;
    };

    struct DocEntry {
        QVariantMap data;
        bool loaded = false;
        bool dirty = false;
        QTimer *timer = nullptr;
    };

    void ensureLoaded(const QString &docName);
    void scheduleFlush(const QString &docName, int delayMs);
    QString docPath(const QString &docName) const;
    /// 同步序列化 + 写盘（writeSync 用；后台线程也可复用）
    static void writeFile(const QString &path, const QVariantMap &snapshot);

    mutable QReadWriteLock m_lock;
    QHash<QString, DocEntry> m_docs;
    QString m_rootPath;
    QString m_cacheDir;
    QString m_customCacheDir;
    WriteThread *m_writeThread = nullptr;
};

} // namespace Muyun
