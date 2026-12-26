#include "MusicSdk.h"

#include "core/music/wy/WySource.h"
#include "core/music/tx/TxSource.h"
#include "core/music/kw/KwSource.h"
#include "core/music/kg/KgSource.h"
#include "core/music/mg/MgSource.h"
#include "core/music/lx/LxScriptEngine.h"
#include "core/lyrics/LyricParser.h"
#include "core/utils/Format.h"

#include <QRegularExpression>
#include <QSet>
#include <QDateTime>
#include <algorithm>
#include <QCoreApplication>
#include <QDebug>
#include <QMetaObject>
#include <QThread>
#include <QElapsedTimer>
#include <memory>
#include <utility>

namespace Muyun {

static MusicSdk *s_instance = nullptr;

/**
 * QuickJS 的所有者：对象在 MusicSdk 构造时 moveToThread，之后只有该线程会碰引擎。
 * 这里不提供信号槽，MusicSdk 用 BlockingQueuedConnection 投递操作并同步取回结果。
 */
class LxScriptWorker final : public QObject
{
public:
    void initialize()
    {
        if (!m_engine) m_engine = std::make_unique<LxScriptEngine>();
    }

    void shutdown()
    {
        m_engine.reset();
    }

    bool inited() const
    {
        return m_engine && m_engine->inited();
    }

    QStringList declaredQualitys(const QString &source) const
    {
        return m_engine ? m_engine->declaredQualitys(source) : QStringList();
    }

    QString musicUrl(const QString &source, const QVariantMap &musicInfo,
                     const QString &quality, QString *error)
    {
        return m_engine ? m_engine->musicUrl(source, musicInfo, quality, error) : QString();
    }

    QString lyric(const QString &source, const QVariantMap &musicInfo, QString *error)
    {
        return m_engine ? m_engine->lyric(source, musicInfo, error) : QString();
    }

    QString pic(const QString &source, const QVariantMap &musicInfo, QString *error)
    {
        return m_engine ? m_engine->pic(source, musicInfo, error) : QString();
    }

    QVariantMap scriptInfo() const
    {
        return m_engine ? m_engine->scriptInfo() : QVariantMap();
    }

    QVariantMap updateAlert() const
    {
        return m_engine ? m_engine->updateAlert() : QVariantMap();
    }

    void setUpdateAlertCallback(LxScriptEngine::UpdateAlertCallback cb)
    {
        if (m_engine) m_engine->setUpdateAlertCallback(std::move(cb));
    }

    bool loadScript(const QString &scriptPath, QString *error)
    {
        if (!m_engine) m_engine = std::make_unique<LxScriptEngine>();
        return m_engine->loadScript(scriptPath, error);
    }

    /// 独立临时引擎验证：不替换当前活跃引擎，适合导入前的 QuickJS 真加载检查。
    bool validateScript(const QString &scriptPath, QString *error)
    {
        LxScriptEngine probe;
        return probe.loadScript(scriptPath, error);
    }

    void resetEngine()
    {
        m_engine = std::make_unique<LxScriptEngine>();
    }

private:
    std::unique_ptr<LxScriptEngine> m_engine;
};

namespace {

template<typename Fn>
bool invokeOnLxWorker(LxScriptWorker *worker, QThread *thread, Fn &&fn)
{
    if (!worker || !thread || !thread->isRunning()) return false;
    if (QThread::currentThread() == thread) {
        fn();
        return true;
    }
    return QMetaObject::invokeMethod(worker, std::forward<Fn>(fn),
                                     Qt::BlockingQueuedConnection);
}

} // namespace

// 检查点辅助：token 为空视为永不取消（保持旧行为），否则比较快照与当前代数。
// 语义："这次取源已被上层 bump()，请尽早退出，别打下一档/下一平台的网络请求"。
static inline bool resolutionCancelled(const ResolutionToken *tok, quint64 snap)
{
    // 应用退出收尾（HttpClient::beginShutdown）：所有在途取源链立刻停手，不再打下一档/重试，
    // 否则退出时线程池要等整条降级链（每档还可能撞网络超时）→ 界面"未响应"。
    if (HttpClient::shuttingDown()) return true;
    return tok && tok->isStale(snap);
}

MusicSdk::MusicSdk(QObject *parent) : QObject(parent)
{
    registerSources();

    m_lxThread = new QThread();
    m_lxThread->setObjectName(QStringLiteral("MuyunLxWorker"));
    m_lxWorker = new LxScriptWorker();
    m_lxWorker->moveToThread(m_lxThread);
    m_lxThread->start();

    const bool ready = invokeOnLxWorker(m_lxWorker, m_lxThread, [worker = m_lxWorker]() {
        worker->initialize();
    });
    if (!ready) {
        qWarning() << "[LX] 专用线程启动失败，音源脚本暂不可用";
    }
}

MusicSdk::~MusicSdk()
{
    const bool quitDiag = kDiag && qEnvironmentVariableIsSet("MUYUN_DEBUG_QUIT");
    QElapsedTimer qt; if (quitDiag) qt.start();
    {
        QWriteLocker wl(&m_lxEngineLock);
        LxScriptWorker *worker = m_lxWorker;
        QThread *thread = m_lxThread;
        m_lxWorker = nullptr;
        m_lxThread = nullptr;

        if (thread) {
            if (thread->isRunning() && worker) {
                // 线程事件循环退出后 deleteLater 不保证执行，必须在循环运行中删除。
                const bool delivered = QMetaObject::invokeMethod(
                    worker,
                    [worker]() {
                        worker->shutdown();
                        delete worker;
                    },
                    Qt::BlockingQueuedConnection);
                if (quitDiag) { printf("[quit] ~MusicSdk lxWorker shutdown delivered=%d t=%lldms\n", int(delivered), (long long)qt.elapsed()); fflush(stdout); }
                if (!delivered) {
                    worker->shutdown();
                    delete worker;
                }
            } else if (worker) {
                worker->shutdown();
                delete worker;
            }
            if (thread->isRunning()) {
                thread->quit();
                if (!thread->wait(30000)) {
                    qWarning() << "[LX] 专用线程退出超时，强制终止";
                    thread->requestInterruption();
                    thread->quit();
                    thread->terminate();
                    thread->wait(5000);
                }
            }
            delete thread;
        }
    }
    qDeleteAll(m_sources);
    m_sources.clear();
}

MusicSdk *MusicSdk::instance()
{
    if (!s_instance) s_instance = new MusicSdk(qApp);
    return s_instance;
}

bool MusicSdk::lxEngineInitedLocked() const
{
    bool inited = false;
    invokeOnLxWorker(m_lxWorker, m_lxThread, [worker = m_lxWorker, &inited]() {
        inited = worker->inited();
    });
    return inited;
}

QStringList MusicSdk::lxDeclaredQualitysLocked(const QString &source) const
{
    QStringList qualitys;
    invokeOnLxWorker(m_lxWorker, m_lxThread,
                     [worker = m_lxWorker, source, &qualitys]() {
        qualitys = worker->declaredQualitys(source);
    });
    return qualitys;
}

QString MusicSdk::lxMusicUrlLocked(const QString &source, const QVariantMap &musicInfo,
                                   const QString &quality, QString *error) const
{
    QString url;
    invokeOnLxWorker(m_lxWorker, m_lxThread,
                     [worker = m_lxWorker, source, musicInfo, quality, error, &url]() {
        url = worker->musicUrl(source, musicInfo, quality, error);
    });
    return url;
}

QString MusicSdk::lxLyricLocked(const QString &source, const QVariantMap &musicInfo,
                                QString *error) const
{
    QString lyric;
    invokeOnLxWorker(m_lxWorker, m_lxThread,
                     [worker = m_lxWorker, source, musicInfo, error, &lyric]() {
        lyric = worker->lyric(source, musicInfo, error);
    });
    return lyric;
}

QString MusicSdk::lxPicLocked(const QString &source, const QVariantMap &musicInfo,
                              QString *error) const
{
    QString pic;
    invokeOnLxWorker(m_lxWorker, m_lxThread,
                     [worker = m_lxWorker, source, musicInfo, error, &pic]() {
        pic = worker->pic(source, musicInfo, error);
    });
    return pic;
}

bool MusicSdk::lxLoadScriptLocked(const QString &scriptPath, QString *error)
{
    if (scriptPath.isEmpty()) {
        invokeOnLxWorker(m_lxWorker, m_lxThread, [worker = m_lxWorker]() {
            worker->resetEngine();
        });
        return false;
    }

    bool loaded = false;
    const bool invoked = invokeOnLxWorker(
        m_lxWorker, m_lxThread,
        [worker = m_lxWorker, scriptPath, error, &loaded]() {
            loaded = worker->loadScript(scriptPath, error);
        });
    if (!invoked && error) *error = QStringLiteral("音源脚本线程不可用");
    return invoked && loaded;
}

QVariantMap MusicSdk::lxScriptInfoLocked() const
{
    QVariantMap info;
    invokeOnLxWorker(m_lxWorker, m_lxThread, [worker = m_lxWorker, &info]() {
        info = worker->scriptInfo();
    });
    return info;
}

QVariantMap MusicSdk::lxUpdateAlertLocked() const
{
    QVariantMap alert;
    invokeOnLxWorker(m_lxWorker, m_lxThread, [worker = m_lxWorker, &alert]() {
        alert = worker->updateAlert();
    });
    return alert;
}

void MusicSdk::lxSetUpdateAlertCallbackLocked(std::function<void(const QVariantMap &)> cb)
{
    QObject *context = this;
    invokeOnLxWorker(
        m_lxWorker, m_lxThread,
        [worker = m_lxWorker, context, cb = std::move(cb)]() mutable {
            worker->setUpdateAlertCallback(
                [context, cb = std::move(cb)](const QVariantMap &info) mutable {
                    if (!cb) return;
                    QMetaObject::invokeMethod(
                        context,
                        [cb, info]() mutable { cb(info); },
                        Qt::QueuedConnection);
                });
        });
}

namespace {
/// ⚠ LX 脚本 URL 轻量探测：GET 前 2KB，要求 200 且内容像音频（排除 404/HTML/JSON 错误页/空文件）。
///   脚本常给"非空但必坏"的链接——数字 songId 冒充 songmid → 404；kg 缺 hash → 404；
///   mg 返回空文件。不探测就把坏 URL 当成功返回 → 播放/下载才报错 → 兜底跨平台抓酷我
///   （用户："QQ 的歌怎么能报酷我"）。
bool lxUrlLooksPlayable(const QString &url)
{
    if (url.isEmpty()) return false;
    HttpOptions opt;
    opt.headers[QStringLiteral("Range")] = QStringLiteral("bytes=0-2047");
    opt.timeoutMs = 6000;
    const HttpResponse resp = HttpClient::instance()->get(url, opt);
    // ⚠ 接受 200 和 206：带 Range 的探测正常返回 206 Partial Content，误判 206 会把
    //   好 URL 当坏 → 音源失败 → 兜底跨平台抓酷我（实测踩过：念心 301→206 被丢）。
    if (!resp.ok || (resp.status != 200 && resp.status != 206)) return false;
    if (resp.body.isEmpty()) return false;
    const QByteArray head = resp.body.left(16);
    if (head.startsWith("<") || head.startsWith("{") || head.startsWith("[")) return false;
    return true;
}

/// ⚠ 补全 musicInfo：老收藏/洛雪导入的 lx 字段常不完整（LxSongMeta::toMap 只写非空字段 →
///   缺 key），传给脚本时 JS 访问 undefined 报 "Cannot convert undefined value to object"
///   → 音源失败 → 兜底跨平台抓酷我（用户实测：同步给洛雪手机端也报同一错）。
///   缺的关键字段用 songmid/id 兜底填充，保证脚本拿到的 musicInfo 无 undefined。
void completeLxInfo(QVariantMap &info, const Song &s)
{
    auto fill = [&info](const char *k, const QString &v) {
        if (!v.isEmpty() && !info.contains(QLatin1String(k))) info[QLatin1String(k)] = v;
    };
    const QString mid = info.value(QLatin1String("songmid")).toString();
    const QString id  = mid.isEmpty() ? s.id : mid;
    fill("songmid", id);
    fill("songId", id);
    fill("hash", id);
    fill("strMediaMid", id);
    fill("albumId", s.lx.albumId);
    fill("albumMid", s.lx.albumMid.isEmpty() ? s.lx.albumId : s.lx.albumMid);
    fill("albumName", s.lx.albumName.isEmpty() ? s.album : s.lx.albumName);
    fill("img", s.lx.img.isEmpty() ? s.cover : s.lx.img);
    fill("interval", s.lx.interval.isEmpty() ? Format::duration(s.duration) : s.lx.interval);
}
} // namespace

void MusicSdk::registerSources()
{
    // 五个在线平台音源
    registerSource(new WySource());
    registerSource(new TxSource());
    registerSource(new KwSource());
    registerSource(new KgSource());
    registerSource(new MgSource());

    // 默认平台顺序（与原工程一致：小蜗 -> 小枸 -> 小蜜 -> 小芸 -> 小秋）
    m_platformOrder = {QStringLiteral("kw"), QStringLiteral("kg"),
                       QStringLiteral("mg"), QStringLiteral("wy"), QStringLiteral("tx")};
}

void MusicSdk::registerSource(MusicSource *source)
{
    if (!source) return;
    m_sources.insert(source->code(), source);
}

QStringList MusicSdk::sourceCodes() const { return m_sources.keys(); }

QVariantList MusicSdk::sourceInfos() const
{
    QVariantList out;
    for (const auto &code : sourceCodes()) {
        QVariantMap m;
        m[QStringLiteral("code")] = code;
        m[QStringLiteral("name")] = m_sources.value(code)->name();
        m[QStringLiteral("platform")] = platformId(m_sources.value(code)->platform());
        out.append(m);
    }
    return out;
}

MusicSource *MusicSdk::source(const QString &code) const
{
    return m_sources.value(code, nullptr);
}

MusicSource *MusicSdk::source(Platform p) const { return source(platformSourceCode(p)); }

SearchResult MusicSdk::search(const QString &code, const QString &keyword, int page, int limit)
{
    auto *src = source(code);
    if (!src) return {};
    return src->searchSongs(keyword, page, limit);
}

SearchResult MusicSdk::searchAll(const QString &keyword, int page, int limit)
{
    SearchResult merged;
    QVector<QVector<Song>> buckets;

    // 按平台顺序搜索，每平台取指定条数
    const int perPlatform = qMax(1, limit / qMax(1, m_sources.size()));
    for (const auto &code : m_platformOrder) {
        auto *src = source(code);
        if (!src) continue;
        const SearchResult r = src->searchSongs(keyword, page, perPlatform);
        if (!r.songs.isEmpty()) {
            buckets.append(r.songs);
            merged.total += r.total;
            if (r.hasMore) merged.hasMore = true;
        }
    }

    // 交错合并：轮转取各平台结果，保证结果多样性
    qsizetype maxLen = 0;
    for (const auto &b : buckets) maxLen = qMax(maxLen, b.size());
    for (qsizetype i = 0; i < maxLen; ++i) {
        for (const auto &b : buckets) {
            if (i < b.size()) merged.songs.append(b.at(i));
        }
    }
    return merged;
}

bool MusicSdk::recentlyFailed(const QString &key) const
{
    QMutexLocker lk(&m_failMutex);
    const auto it = m_failedAt.constFind(key);
    if (it == m_failedAt.constEnd()) return false;
    return QDateTime::currentMSecsSinceEpoch() - it.value() < kFailRememberMs;
}

void MusicSdk::rememberFailure(const QString &key)
{
    QMutexLocker lk(&m_failMutex);
    // 只记最近 200 条，防异常源把表撑爆
    if (m_failedAt.size() > 200) m_failedAt.clear();
    m_failedAt.insert(key, QDateTime::currentMSecsSinceEpoch());
}

QString MusicSdk::resolveUrl(const Song &song, AudioQuality quality, AudioQuality *actualQuality,
                             const ResolutionToken *token, int depth)
{
    // 快照：一旦上层 bump()，后续所有检查点都会命中 isStale → 立即返回。
    // 无 token（旧调用方）视为永不取消，行为与改造前完全一致。
    const quint64 snap = token ? token->snapshot() : 0;

    // 1) 优先用 LX 自定义音源脚本解析（当已加载脚本且歌曲带 lx 元信息）
    // ⚠ 整段用读锁护住 m_lxEngine：取源期间禁止 loadLxScript 换实例（delete+new），否则 UAF。
    QReadLocker rl(&m_lxEngineLock);

    // 老版本内置搜索收藏的歌 hasLx=false、lx 元信息为空——直接跳过 LX 脚本会退化成
    // 纯内置 API 取链（音质低/版权受限时报错），且内置 API 兜底 findMusic 可能跨平台
    // 找到别家（酷我等）的链接。从歌曲基础元数据补构 lx 让 LX 脚本也参与优先尝试，
    // 脚本失败再走内置 API（行为不变），保证"配了音源就走音源"。
    Song lxSong = song;
    if (!lxSong.hasLx && !lxSong.isLocal()) {
        lxSong.lx.source = platformSourceCode(lxSong.platform);
        lxSong.lx.songId = lxSong.id;
        lxSong.lx.songmid = lxSong.id;
        lxSong.lx.hash = lxSong.id;
        lxSong.lx.albumId = lxSong.albumId;
        lxSong.lx.albumName = lxSong.album;
        lxSong.lx.img = lxSong.cover;
        lxSong.lx.interval = Format::duration(lxSong.duration);
        lxSong.hasLx = true;
    }

    // ⚠ tx 源 songmid 常被老收藏/洛雪快照存成数字 songId（如 101091484），而合法
    //   QQ songmid 是 003xxx 这种带字母的 mid → 音源脚本拼出的 URL 下载 404 →
    //   播放/下载兜底跨平台抓到酷我等别家（用户："QQ 的歌怎么能报酷我"）。
    //   检测到纯数字 songmid 就用歌名在本平台重搜取合法条目，让 LX 脚本拿合法
    //   songmid 解析；搜不到就维持原样走原有链路（内置/跨平台兜底）。
    if (lxSong.lx.source == QStringLiteral("tx") && !lxSong.name.isEmpty()) {
        static const QRegularExpression kNumOnly(QStringLiteral("^\\d+$"));
        if (kNumOnly.match(lxSong.lx.songmid).hasMatch()) {
            const SearchResult local = search(QStringLiteral("tx"), lxSong.name, 1, 8);
            for (const auto &c : local.songs) {
                if (c.identityKey() == lxSong.identityKey()) continue;  // 同一条跳过
                if (c.lx.source != QStringLiteral("tx")) continue;
                if (kNumOnly.match(c.lx.songmid).hasMatch()) continue;  // 仍是数字，放弃
                lxSong = c;   // 换用合法条目
                break;
            }
        }
    }

    if (lxEngineInitedLocked() && lxSong.hasLx) {
        // 协议只有 128k/320k/flac/flac24bit 四档，且 inited.sources[src].qualitys
        // 就是"这个源支持哪些音质"的权威声明：先把自己的音质投影过去，
        // 再按声明过滤——没声明的档位直接跳过，别拿 undefined 去问脚本（白跑一次网络）。
        const QStringList declared = lxDeclaredQualitysLocked(lxSong.lx.source);
        const auto chain = qualityFallbackChain(quality);
        for (auto q : chain) {
            // 检查点：切歌/停止/pause/后台 → 立即返回，不再问下一档
            if (resolutionCancelled(token, snap)) return QString();
            const QString reqId = LxScriptEngine::protocolQualityId(qualityId(q));
            if (!declared.isEmpty() && !declared.contains(reqId)) continue;
            // #10：这档刚失败过（60s 内）→ 跳过，别再打一次网络
            //   ⚠ fkey 带 "lx:" 前缀：与内置同源分支（code@quality）区分——LX 脚本失败
            //   不应连累内置源跳过同一档，否则会直接跨平台兜底抓酷我。
            const QString fkey = QStringLiteral("lx:") + lxSong.lx.source
                                 + QLatin1Char('@') + reqId;
            if (recentlyFailed(fkey)) continue;
            // ⚠ 补齐 musicInfo 字段（防脚本访问 undefined 报错）再调脚本
            QVariantMap info = lxSong.lx.toMap();
            completeLxInfo(info, lxSong);
            const QString url = lxMusicUrlLocked(lxSong.lx.source, info, reqId);
            // ⚠ 拒绝"非空但必坏"的脚本返回：① 含 undefined 的坏链接（kg 缺 hash 拼出
            //   kg.php?id=undefined → 404）；② 轻量探测失败的链接（数字 songId 冒充
            //   songmid → 404；mg 空文件；HTML/JSON 错误页）。不拦下就当成功返回 →
            //   播放/下载才报错 → 兜底跨平台抓酷我。视为失败 → 记 failure → 降级下一档。
            const bool badUrl = url.contains(QStringLiteral("undefined"));
            if (!url.isEmpty() && !badUrl && lxUrlLooksPlayable(url)) {
                if (actualQuality) {
                    bool known = false;
                    const AudioQuality real = qualityFromId(reqId, &known);
                    *actualQuality = known ? real : q;
                }
                return url;
            }
            rememberFailure(fkey);
        }
    }
    rl.unlock();   // 后面走内置平台，不再碰 m_lxEngine，尽早放锁避免长期占住

    const QString code = song.lx.source.isEmpty() ? platformSourceCode(song.platform)
                                                  : song.lx.source;
    auto *src = source(code);
    if (!src) return QString();

    // 沿音质降级链逐级尝试（#10：同一档刚失败过就跳过，不重复打网络）
    const auto chain = qualityFallbackChain(quality);
    for (auto q : chain) {
        // 检查点：每次要打新一档网络前先看 token
        if (resolutionCancelled(token, snap)) return QString();
        const QString fkey = code + QLatin1Char('@') + qualityId(q);
        if (recentlyFailed(fkey)) continue;
        const QString url = src->getMusicUrl(song, q);
        // ⚠ 内置源 URL 也做轻量探测：QQ strMediaMid 拼的 CDN 可能 403、坏 songmid 的
        //   vkey 结果可能 404——不拦下就当成功返回 → 播放失败 → 兜底跨平台抓酷我。
        if (!url.isEmpty() && lxUrlLooksPlayable(url)) {
            if (actualQuality) *actualQuality = q;
            return url;
        }
        rememberFailure(fkey);
    }

    // ⚠ 跨平台兜底（findMusic）之前：先在本平台重搜一次，用合法元数据再走取链。
    //   老收藏条目 songmid 常存错（QQ 数字 songId 冒充 songmid → 音源 404；kg 缺 hash 等），
    //   若直接跨平台兜底会抓到酷我等别家链接（用户："QQ 的歌怎么能报酷我"）。
    //   用歌名在本平台搜出合法条目，走 LX/内置再试；**候选必须歌名与原曲匹配**
    //   （双向包含），防止搜索返回同名异曲/翻唱顶替。
    // ⚠ depth 限制：只允许重搜一层。候选条目重搜时很可能又搜回原曲
    //   （原曲 → 候选 → 原曲 …互递归），不设上限会栈溢出崩溃
    //   （`--test-search` 退出码 0xC00000FD 就是这条）。
    if (depth < 1 && !song.name.isEmpty()) {
        if (resolutionCancelled(token, snap)) return QString();
        const SearchResult local = search(code, song.name, 1, 8);
        const QString sName = song.name.trimmed();
        for (const auto &c : local.songs) {
            if (c.identityKey() == song.identityKey()) continue;   // 同一条跳过
            const QString cCode = c.lx.source.isEmpty() ? platformSourceCode(c.platform)
                                                        : c.lx.source;
            if (cCode != code) continue;                            // 只在本平台内兜
            const QString cName = c.name.trimmed();
            if (cName.isEmpty()) continue;
            if (cName != sName && !cName.contains(sName) && !sName.contains(cName))
                continue;                                           // 歌名不匹配，跳过
            // 检查点：递归前再看一次，防止取到候选后立刻被切歌
            if (resolutionCancelled(token, snap)) return QString();
            AudioQuality cQ = quality;
            // 递归一层（depth+1）：候选条目元数据合法，走 LX/内置取链；
            // 下一层不再重搜，递归必然终止。
            const QString u = resolveUrl(c, quality, &cQ, token, depth + 1);
            if (!u.isEmpty()) {
                if (actualQuality) *actualQuality = cQ;
                return u;
            }
        }
    }


    // 兜底（智能换源）：本音源拿不到链接时，跨平台找同名歌曲借用其它音源的链接
    FindMusicRequest req;
    req.name = song.name;
    req.singer = song.artist;
    req.albumName = song.album;
    req.interval = Format::duration(song.duration);
    req.source = code;

    // 检查点：findMusic 会打多个平台的搜索请求，最重的分支——先看 token
    if (resolutionCancelled(token, snap)) return QString();
    const QVector<Song> candidates = findMusic(req, 8, token);
    for (const auto &c : candidates) {
        // 检查点：每个候选都要走一遍音质降级链，最坏 6 次网络；打前先看
        if (resolutionCancelled(token, snap)) return QString();
        const QString cCode = c.lx.source.isEmpty() ? platformSourceCode(c.platform)
                                                    : c.lx.source;
        if (cCode == code) continue;
        auto *other = source(cCode);
        if (!other) continue;
        for (auto q : chain) {
            if (resolutionCancelled(token, snap)) return QString();
            const QString url = other->getMusicUrl(c, q);
            if (!url.isEmpty()) {
                if (actualQuality) *actualQuality = q;
                return url;
            }
        }
    }
    return QString();
}

QString MusicSdk::resolveUrlAtQuality(const Song &song, AudioQuality quality,
                                      const ResolutionToken *token)
{
    // 与 resolveUrl 的区别：只试这一档音质、只用这首歌自带的 source，
    // 不沿降级链、不跨平台兜底。上层（下载器）自己组织尝试顺序。
    // token 检查点：单档请求本身只有一次网络，加个入口检查避免取消后仍打一次。
    const quint64 snap = token ? token->snapshot() : 0;
    if (resolutionCancelled(token, snap)) return QString();
    {
        QReadLocker rl(&m_lxEngineLock);   // 护住 m_lxEngine，防异步切音源换实例
        // 同 resolveUrl：老版本收藏的歌 hasLx=false，构造 lx 元数据让 LX 脚本参与
        Song lxSong = song;
        if (!lxSong.hasLx && !lxSong.isLocal()) {
            lxSong.lx.source = platformSourceCode(lxSong.platform);
            lxSong.lx.songId = lxSong.id;
            lxSong.lx.songmid = lxSong.id;
            lxSong.lx.hash = lxSong.id;
            lxSong.lx.albumId = lxSong.albumId;
            lxSong.lx.albumName = lxSong.album;
            lxSong.lx.img = lxSong.cover;
            lxSong.lx.interval = Format::duration(lxSong.duration);
            lxSong.hasLx = true;
        }
        // 同 resolveUrl：tx 源纯数字 songmid（老收藏存成数字 songId）→ 本平台重搜取合法条目
        if (lxSong.lx.source == QStringLiteral("tx") && !lxSong.name.isEmpty()) {
            static const QRegularExpression kNumOnly(QStringLiteral("^\\d+$"));
            if (kNumOnly.match(lxSong.lx.songmid).hasMatch()) {
                const SearchResult local = search(QStringLiteral("tx"), lxSong.name, 1, 8);
                for (const auto &c : local.songs) {
                    if (c.identityKey() == lxSong.identityKey()) continue;
                    if (c.lx.source != QStringLiteral("tx")) continue;
                    if (kNumOnly.match(c.lx.songmid).hasMatch()) continue;
                    lxSong = c;
                    break;
                }
            }
        }
        if (lxEngineInitedLocked() && lxSong.hasLx) {
            // 补齐 musicInfo 字段（防脚本访问 undefined 报错）再调脚本
            QVariantMap info = lxSong.lx.toMap();
            completeLxInfo(info, lxSong);
            const QString url = lxMusicUrlLocked(lxSong.lx.source, info,
                                                 qualityId(quality));
            // 同 resolveUrl：拒绝 "undefined" 坏链接 + 轻量探测坏 URL（404/空文件/HTML 错误页）
            if (!url.isEmpty() && !url.contains(QStringLiteral("undefined"))
                    && lxUrlLooksPlayable(url))
                return url;
            // 脚本没给链接时，仍然允许内置音源用同一首歌的元信息试一次
        }
    }
    // 检查点：LX 分支跑完后、走内置前再看一次
    if (resolutionCancelled(token, snap)) return QString();
    const QString code = song.lx.source.isEmpty() ? platformSourceCode(song.platform)
                                                  : song.lx.source;
    auto *src = source(code);
    if (!src) return QString();
    return src->getMusicUrl(song, quality);
}

SongLyric MusicSdk::resolveLyric(const Song &song, const ResolutionToken *token)
{
    const quint64 snap = token ? token->snapshot() : 0;
    // LX 脚本优先：歌曲带 lx 元信息时先问脚本要歌词（local 源 lyric action，
    // 已接本地歌词接口）。脚本没给/给的不是合法歌词就走内置五源。
    {
        QReadLocker rl(&m_lxEngineLock);   // 护住 m_lxEngine，防异步切音源换实例
        if (lxEngineInitedLocked() && song.hasLx) {
            QString lxErr;
            const QString raw = lxLyricLocked(song.lx.source, song.lx.toMap(), &lxErr);
            if (!raw.isEmpty()) {
                const SongLyric probe = LyricParser::parseLrc(raw);
                if (!probe.lines.isEmpty()) {
                    SongLyric l;
                    l.rawLrc = raw;
                    return l;
                }
            }
        }
    }
    const QString code = song.lx.source.isEmpty() ? platformSourceCode(song.platform)
                                                  : song.lx.source;
    auto *src = source(code);
    if (!src) return {};

    SongLyric lyric = src->getLyric(song);
    if (!lyric.rawLrc.isEmpty()) return lyric;

    // 兜底：本音源取不到歌词（如酷我、咪咕）时，
    // 跨平台找同名同歌手歌曲，从其它音源补齐歌词。
    if (resolutionCancelled(token, snap)) return lyric;
    FindMusicRequest req;
    req.name = song.name;
    req.singer = song.artist;
    req.albumName = song.album;
    req.interval = Format::duration(song.duration);
    req.source = code;

    const QVector<Song> candidates = findMusic(req, 5, token);
    for (const auto &c : candidates) {
        if (resolutionCancelled(token, snap)) return lyric;
        const QString otherCode = c.lx.source.isEmpty() ? platformSourceCode(c.platform)
                                                        : c.lx.source;
        if (otherCode == code) continue;
        auto *other = source(otherCode);
        if (!other) continue;
        const SongLyric otherLyric = other->getLyric(c);
        if (!otherLyric.rawLrc.isEmpty()) return otherLyric;
    }
    return lyric;
}

QString MusicSdk::resolveCover(const Song &song)
{
    // 歌曲自带封面直接用；为空且带 LX 元信息时，问脚本要封面（local 源 pic action）
    if (!song.cover.isEmpty()) return song.cover;
    QReadLocker rl(&m_lxEngineLock);   // 护住 m_lxEngine，防异步切音源换实例
    if (lxEngineInitedLocked() && song.hasLx) {
        QString lxErr;
        const QString url = lxPicLocked(song.lx.source, song.lx.toMap(), &lxErr);
        if (!url.isEmpty()) return url;
    }
    return song.cover;
}

// ===========================================================================
// LX 自定义音源脚本
// ===========================================================================

bool MusicSdk::loadLxScript(const QString &scriptPath, QString *error)
{
    // 独占写锁：加载/卸载与析构期间，禁止新的取源请求排队投递。
    QWriteLocker wl(&m_lxEngineLock);
    return lxLoadScriptLocked(scriptPath, error);
}

quint64 MusicSdk::loadLxScriptAsync(const QString &scriptPath)
{
    // ⚠ 不能在主线程持写锁等读锁：取源 worker 正持读锁调 lxMusicUrlLocked
    //   （BlockingQueuedConnection 等 LX worker 的 musicUrl，脚本用 msleep 泵、单次可 20s+），
    //   主线程写锁会一直等读锁释放 → 音源切换"一直加载中/卡死"。加载本就投递到 LX worker
    //   串行执行（QuickJS 引擎固定在该线程），无需写锁；读锁只护住指针/请求号，投递完即释放。
    QReadLocker rl(&m_lxEngineLock);
    const quint64 id = ++m_lxNextRequestId;
    LxScriptWorker *worker = m_lxWorker;
    QThread *thread = m_lxThread;
    if (!worker || !thread || !thread->isRunning()) {
        QMetaObject::invokeMethod(this, [this, id]() {
            emit lxScriptLoadFinished(id, false, QStringLiteral("音源脚本线程不可用"));
        }, Qt::QueuedConnection);
        return id;
    }

    auto run = [this, id, scriptPath](LxScriptWorker *w) {
        QString err;
        bool ok = true;
        if (scriptPath.isEmpty()) {
            w->resetEngine();
        } else {
            ok = w->loadScript(scriptPath, &err);
        }
        emit lxScriptLoadFinished(id, ok, err);
    };
    if (QThread::currentThread() == thread) {
        run(worker);
    } else {
        QMetaObject::invokeMethod(worker, [worker, run = std::move(run)]() {
            run(worker);
        }, Qt::QueuedConnection);
    }
    return id;
}

quint64 MusicSdk::validateLxScriptAsync(const QString &scriptPath)
{
    // 同 loadLxScriptAsync：不在主线程阻塞等读锁，投递到 LX worker 串行验证。
    QReadLocker rl(&m_lxEngineLock);
    const quint64 id = ++m_lxNextRequestId;
    LxScriptWorker *worker = m_lxWorker;
    QThread *thread = m_lxThread;
    if (!worker || !thread || !thread->isRunning()) {
        QMetaObject::invokeMethod(this, [this, id]() {
            emit lxScriptValidationFinished(id, false, QStringLiteral("音源脚本线程不可用"));
        }, Qt::QueuedConnection);
        return id;
    }

    auto run = [this, id, scriptPath](LxScriptWorker *w) {
        QString err;
        const bool ok = w->validateScript(scriptPath, &err);
        emit lxScriptValidationFinished(id, ok, err);
    };
    if (QThread::currentThread() == thread) {
        run(worker);
    } else {
        QMetaObject::invokeMethod(worker, [worker, run = std::move(run)]() {
            run(worker);
        }, Qt::QueuedConnection);
    }
    return id;
}

bool MusicSdk::hasLxScript() const
{
    QReadLocker rl(&m_lxEngineLock);
    return lxEngineInitedLocked();
}

QString MusicSdk::lxScriptName() const
{
    QReadLocker rl(&m_lxEngineLock);
    if (!lxEngineInitedLocked()) return QString();
    return lxScriptInfoLocked().value(QStringLiteral("name")).toString();
}

QVariantMap MusicSdk::lxUpdateAlert() const
{
    QReadLocker rl(&m_lxEngineLock);
    return lxUpdateAlertLocked();
}

void MusicSdk::requestLxUpdateAlert(std::function<void(const QVariantMap &)> cb)
{
    if (!cb) return;
    QReadLocker rl(&m_lxEngineLock);
    LxScriptWorker *worker = m_lxWorker;
    QThread *thread = m_lxThread;
    if (!worker || !thread || !thread->isRunning()) {
        QMetaObject::invokeMethod(this, [cb]() { cb(QVariantMap()); }, Qt::QueuedConnection);
        return;
    }
    // ⚠ 用 QueuedConnection 投递：主线程绝不在 LX worker 忙取源时阻塞等待。
    if (QThread::currentThread() == thread) {
        const QVariantMap alert = worker->updateAlert();
        QMetaObject::invokeMethod(this, [cb, alert]() { cb(alert); }, Qt::QueuedConnection);
        return;
    }
    QMetaObject::invokeMethod(worker, [worker, this, cb = std::move(cb)]() {
        const QVariantMap alert = worker->updateAlert();
        QMetaObject::invokeMethod(this, [cb, alert]() { cb(alert); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void MusicSdk::setUpdateAlertCallback(std::function<void(const QVariantMap &)> cb)
{
    QWriteLocker wl(&m_lxEngineLock);
    lxSetUpdateAlertCallbackLocked(std::move(cb));
}

QVector<PlaylistSummary> MusicSdk::getRecommendPlaylists(const QString &code, int limit)
{
    auto *src = source(code);
    return src ? src->getRecommendPlaylists(limit) : QVector<PlaylistSummary>{};
}

QVector<ToplistInfo> MusicSdk::getToplists(const QString &code)
{
    auto *src = source(code);
    return src ? src->getToplists() : QVector<ToplistInfo>{};
}

SearchResult MusicSdk::getToplist(const QString &code, const QString &id, int page, int limit)
{
    auto *src = source(code);
    return src ? src->getToplist(id, page, limit) : SearchResult{};
}

Playlist MusicSdk::getPlaylistDetail(const QString &code, const QString &id)
{
    auto *src = source(code);
    return src ? src->getPlaylistDetail(id) : Playlist{};
}

QVariantList MusicSdk::playlistCategories(const QString &code)
{
    auto *src = source(code);
    return src ? src->playlistCategories() : QVariantList{};
}

QVector<PlaylistSummary> MusicSdk::explorePlaylists(const QString &code, const QString &cat,
                                                    const QString &order, int page, int limit,
                                                    bool *hasMore)
{
    auto *src = source(code);
    return src ? src->explorePlaylists(cat, order, page, limit, hasMore)
               : QVector<PlaylistSummary>{};
}

CommentPage MusicSdk::getComments(const Song &song, int page, int limit, bool hot)
{
    const QString code = song.lx.source.isEmpty() ? platformSourceCode(song.platform)
                                                  : song.lx.source;
    auto *src = source(code);
    return src ? src->getComments(song, page, limit, hot) : CommentPage{};
}

// ---------------------------------------------------------------------------
// findMusic —— 跨平台找歌
// ---------------------------------------------------------------------------

QString MusicSdk::filterStr(const QString &s)
{
    // 与原工程 FILTER_STR_RX 等价：去掉空白与常见标点
    static const QRegularExpression rx(
        QStringLiteral("[\\s'\\.,，&\"、\\(\\)（）`~<>|/\\[\\]!！\\-]"));
    QString out = s;
    out.replace(rx, QString());
    return out.toLower();
}

QString MusicSdk::sortSingers(const QString &singer)
{
    static const QRegularExpression splitRx(QStringLiteral("[、&;;；/,，|]"));
    if (!singer.isEmpty() && singer.contains(splitRx)) {
        QStringList parts = singer.split(splitRx);
        std::sort(parts.begin(), parts.end());
        return parts.join(QStringLiteral("、"));
    }
    return singer;
}

double MusicSdk::parseInterval(const QString &interval)
{
    if (interval.isEmpty()) return 0.0;
    const QStringList parts = interval.split(QLatin1Char(':'));
    double value = 0.0;
    double unit = 1.0;
    for (int i = parts.size() - 1; i >= 0; --i) {
        value += parts.at(i).toDouble() * unit;
        unit *= 60.0;
    }
    return value;
}

namespace {

struct VersionMarker {
    QString key;
    QString pattern;
};

const QVector<VersionMarker> &versionMarkers()
{
    static const QVector<VersionMarker> list = {
        {QStringLiteral("live"), QStringLiteral("(live|演唱会|现场版?)")},
        {QStringLiteral("remix"), QStringLiteral("(remix|混音|remixed)")},
        {QStringLiteral("cover"), QStringLiteral("(翻自|翻唱|cover)")},
        {QStringLiteral("acoustic"), QStringLiteral("(acoustic|原声|unplugged)")},
        {QStringLiteral("instrumental"), QStringLiteral("(instrumental|伴奏|karaoke|纯音乐)")},
        {QStringLiteral("piano"), QStringLiteral("(piano\\s?version|钢琴版)")},
        {QStringLiteral("dj"), QStringLiteral("(dj版|dj\\s?mix)")},
        {QStringLiteral("demo"), QStringLiteral("(demo)")},
        {QStringLiteral("remaster"), QStringLiteral("(remaster(ed)?|重制)")},
    };
    return list;
}

QSet<QString> collectMarkers(const QString &text)
{
    QSet<QString> result;
    if (text.isEmpty()) return result;
    const QString lower = text.toLower();
    for (const auto &marker : versionMarkers()) {
        const QRegularExpression rx(marker.pattern, QRegularExpression::CaseInsensitiveOption);
        if (rx.match(lower).hasMatch()) result.insert(marker.key);
    }
    return result;
}

bool markersCompatible(const QSet<QString> &a, const QSet<QString> &b)
{
    if (a.size() != b.size()) return false;
    for (const auto &key : a) {
        if (!b.contains(key)) return false;
    }
    return true;
}

} // namespace

QVector<Song> MusicSdk::findMusic(const FindMusicRequest &req, int limitPerPlatform,
                                  const ResolutionToken *token)
{
    QVector<Song> result;
    if (req.name.isEmpty()) return result;

    const quint64 snap = token ? token->snapshot() : 0;

    const QString fMusicName = filterStr(req.name);
    const QString fSinger = filterStr(sortSingers(req.singer));
    const double fInterval = parseInterval(req.interval);
    const QSet<QString> originMarkers = collectMarkers(req.name + QLatin1Char(' ') + req.albumName);

    const bool hasIntervalSignal = fInterval > 0;
    const bool hasSingerSignal = !fSinger.isEmpty();
    const bool isShortName = !fMusicName.isEmpty() && fMusicName.length() <= 3;
    // 短名 / 缺时长 / 缺歌手 时强制严格匹配，避免瞎猜
    const bool strictMode = isShortName || !hasIntervalSignal || !hasSingerSignal;

    const QString keyword = (req.name + QLatin1Char(' ') + req.singer).trimmed();

    // 候选池：排除来源平台自身
    QVector<Song> candidates;
    for (const auto &code : m_platformOrder) {
        // 检查点：每个平台搜索都是一次网络请求（最长 20s），取消则立即返回
        if (resolutionCancelled(token, snap)) return result;
        if (code == req.source) continue;
        auto *src = source(code);
        if (!src) continue;
        const SearchResult r = src->searchSongs(keyword, 1, limitPerPlatform);
        candidates.append(r.songs);
    }

    auto intervalWithinTolerance = [&](const Song &s) {
        if (!hasIntervalSignal) return true;
        const double target = s.duration > 0 ? s.duration : fInterval;
        return std::fabs((target > 0 ? target : fInterval) - fInterval) < 5.0;
    };

    auto nameMatches = [&](const QString &name) {
        const QString fn = filterStr(name);
        if (fn.isEmpty() || fMusicName.isEmpty()) return false;
        return fn == fMusicName || fn.contains(fMusicName) || fMusicName.contains(fn);
    };

    auto singerMatches = [&](const QString &singer) {
        if (!hasSingerSignal) return true;
        const QString fs = filterStr(sortSingers(singer));
        if (fs.isEmpty()) return false;
        return fs == fSinger || fs.contains(fSinger) || fSinger.contains(fs);
    };

    // 分级筛选：等级 0 最严格（全等 + 时长），逐级放宽
    for (int level = 0; level < 3 && result.isEmpty(); ++level) {
        QVector<Song> picked;
        for (const auto &c : candidates) {
            const QString fn = filterStr(c.name);
            const QString fs = filterStr(sortSingers(c.artist));

            bool nameOk = false;
            bool singerOk = false;
            if (level == 0) {
                nameOk = (fn == fMusicName);
                singerOk = hasSingerSignal ? (fs == fSinger) : true;
            } else if (level == 1) {
                nameOk = nameMatches(c.name);
                singerOk = singerMatches(c.artist);
            } else {
                nameOk = nameMatches(c.name);
                singerOk = true; // 放宽歌手
            }
            if (!nameOk || !singerOk) continue;

            const QSet<QString> candidateMarkers =
                collectMarkers(c.name + QLatin1Char(' ') + c.album);
            if (!markersCompatible(originMarkers, candidateMarkers)) continue;

            if (level == 0 && strictMode && !intervalWithinTolerance(c)) continue;
            if (level == 1 && hasIntervalSignal && !intervalWithinTolerance(c)) continue;

            picked.append(c);
        }
        if (!picked.isEmpty()) result = picked;
    }

    return result;
}

} // namespace Muyun
