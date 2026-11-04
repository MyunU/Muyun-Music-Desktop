#pragma once

#include <QObject>
#include <QByteArray>
#include <QIODevice>
#include <QString>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QTimer>
#include <QAtomicInt>
#include <QAudioFormat>
#include <QList>

class QAudioSink;
class QAudioDevice;

namespace Muyun {

class AudioEffects;

/**
 * @brief 音效播放管线：解码与 DSP 全在后台线程，主线程只搬运字节
 *
 * 数据流
 *   后台线程：读文件 → Mp3FrameIndex 建帧表 → minimp3 逐帧解码 → int16 → float 立体声
 *             → AudioEffects.process（EQ/混响/环绕/响度，按源采样率，UI 改参即时生效）
 *             → SincResampler（源率 → 设备率）→ 声道/样本格式转换 → 环形缓冲
 *   主线程  ：QAudioSink 调 readData，从环形缓冲 memcpy（零解码、零 DSP）
 *
 * 四条实测硬约束（Qt 6.8.3 FFmpeg 后端 + Windows WASAPI，逐条用探针验证）
 *  1. QAudioSink 在**主线程**用定时器拉 readData → 把解码/DSP 放进 readData 就是"开音效卡 UI"。
 *  2. 自定义 QIODevice **必须重写 bytesAvailable()/atEnd()**，否则后端认为"没有数据"，
 *     readData 一次都不会被调用 —— 旧实现听不见声音的真因（跟格式无关）。
 *  3. suspend() 之后 resume() 不再拉流（state 永久停在 Suspended）→ 暂停只能 stop()，
 *     恢复用同一个 QIODevice 再 start()（实测可续）。
 *  4. 默认输出设备常常只认混音格式（本机实测仅 48000/2ch/Float 被接受，
 *     44100 与 Int16 一律拒绝）→ 必须格式协商 + 重采样；谈不拢就报失败，上层回退 QMediaPlayer。
 *
 * 位置语义（与 QMediaPlayer 对齐）：position = seek 基准 + **已交付的真实内容帧** −
 *  声卡在途量；欠载补的静音不计入位置，所以进度不会跑飞，暂停/seek 立即反映。
 */
class EffectPlayer : public QObject
{
    Q_OBJECT
public:
    explicit EffectPlayer(AudioEffects *fx, QObject *parent = nullptr);
    ~EffectPlayer() override;

    /// 异步装载：立即返回。就绪后在主线程发 loadFinished；未完成时 play() 会被记住
    void loadAsync(const QString &mp3Path, qint64 startMs = 0);
    bool loaded() const { return m_loaded; }

    void play();
    void pause();
    void stop();
    void seek(qint64 ms);
    void setVolume(qreal v);
    qreal volume() const { return m_volume; }
    bool isPlaying() const { return m_playing; }

    qint64 position() const;                 ///< 毫秒
    qint64 duration() const { return m_durationMs; }

    /// 默认输出设备变化：重新协商格式 + 重建 sink，保持位置与播放/暂停状态
    bool onDeviceChanged(const QAudioDevice &device);

    // ---- 诊断 / 自检 ----
    QString deviceName() const { return m_deviceName; }
    QString backendName() const;                 ///< 解码后端："minimp3" / "ffmpeg"
    int outputSampleRate() const { return m_outRate; }
    int sourceSampleRate() const { return m_srcRate; }
    int frameCount() const;                    ///< 帧表条目数（0=还没建表）
    qint64 starvedMs() const;                  ///< 欠载补静音累计（正常应≈0）

signals:
    void loadFinished(bool ok, const QString &reason);
    void positionChanged(qint64 ms);
    void durationChanged(qint64 ms);
    void playbackStateChanged(int state);    ///< 对齐 QMediaPlayer::PlaybackState 数值
    void endOfMedia();

private:
    enum Cmd { CmdNone, CmdLoad, CmdSeek, CmdUnload, CmdSetFormat, CmdQuit };

    /// 主线程 ↔ 后台线程共享状态（一律在 m_mtx 下访问）
    struct Shared
    {
        Cmd cmd = CmdNone;
        qint64 cmdSeq = 0;                 ///< CmdSeek 的序号（后台完成时回写 appliedSeekSeq）
        QString path;
        qint64 argMs = 0;                  ///< load 起点 / seek 目标
        qint64 pendingStartMs = 0;         ///< 装载完成后要落到的起点

        bool running = false;              ///< 已装载可产出
        bool wantWork = false;             ///< 需要后台继续产出（播放中）
        bool paused = true;
        bool eof = false;                  ///< 后台已产完（含混响尾音）
        bool haveFormat = false;           ///< 主线程已协商好输出格式
        qint64 userSeekMs = -1;            ///< 装载期间用户 seek 的目标（就绪后补做）

        int srcRate = 0;
        int srcCh = 0;
        int frames = 0;                ///< 帧表条目数（minimp3 后端才有意义）
        QString backend;               ///< 实际用的解码后端："minimp3" / "ffmpeg"
        qint64 totalSamples = 0;
        qint64 appliedSeekSeq = 0;         ///< 后台已执行到的 seek 序号（供 sink 重建握手）

        int outRate = 0;
        int outCh = 2;
        QAudioFormat::SampleFormat outFmt = QAudioFormat::Float;

        QByteArray ring;                   ///< 设备格式字节的环形缓冲
        qint64 wpos = 0, rpos = 0, used = 0;
    };

    /// 后台解码线程（常驻复用，不随切歌重建）
    class Pipeline : public QThread
    {
    public:
        explicit Pipeline(EffectPlayer *owner) : m_own(owner) {}
    protected:
        void run() override;
    private:
        EffectPlayer *m_own = nullptr;
    };
    friend class Pipeline;

    /// QAudioSink 的供数口（在主线程被调用）
    class PullDevice : public QIODevice
    {
    public:
        explicit PullDevice(EffectPlayer *owner);
        qint64 bytesAvailable() const override;   ///< ⚠ 不重写＝后端永远不拉
        bool atEnd() const override;
    protected:
        qint64 readData(char *out, qint64 maxlen) override;
        qint64 writeData(const char *, qint64 len) override { return len; }
    private:
        EffectPlayer *m_own = nullptr;
    };
    friend class PullDevice;

    // ---- 主线程侧 ----
    bool negotiateFormat(const QAudioDevice &device);
    bool openSink(const QAudioDevice &device);
    void closeSink();
    void applyVolume();
    void postCmd(Cmd c, const QString &path = QString(), qint64 ms = 0, qint64 seq = 0);
    void clearRingLocked();
    qint64 inFlightFrames() const;
    qint64 pullRead(char *out, qint64 maxlen);

    /// 后台建表结果回主线程（协商格式 + 通知上层）
    void onIndexed(bool ok, const QString &reason, qint64 durationMs,
                   int srcRate, qint64 totalSamples);

    AudioEffects *m_fx = nullptr;
    Pipeline *m_thread = nullptr;

    mutable QMutex m_mtx;
    QWaitCondition m_cond;
    Shared m_sh;
    QAtomicInt m_quit { 0 };

    QAudioSink *m_sink = nullptr;
    PullDevice *m_pull = nullptr;
    /// 因设备/格式变化而被替换的旧 sink（已 stop）。⚠ 播放中绝不 delete m_sink：
    ///   Qt6.8 Windows WASAPI 渲染线程在 stop() 返回后仍可能在摸 m_pull/QIODevice 内部
    ///   状态，此时 delete 会间歇崩堆（0xC0000374）或让管线线程 2s 不退。所以被替换的
    ///   sink 一律先停、收进这里，留到 ~EffectPlayer（管线线程已 join）再统一销毁。
    QList<QAudioSink *> m_retiredSinks;
    QAudioFormat m_sinkFormat;             ///< m_sink 创建时用的输出格式（复用判据）
    QString m_sinkDevice;                  ///< m_sink 创建时用的设备名（复用判据）
    QString m_deviceName;
    QAudioFormat m_format;
    int m_outRate = 0;
    int m_outCh = 2;
    qint64 m_bytesPerFrame = 8;
    int m_srcRate = 0;
    qint64 m_bufferBytes = 0;              ///< 我方设定的 sink 内部缓冲容量

    bool m_loaded = false;
    bool m_playing = false;
    bool m_audioStarted = false;               ///< play() 后首批真实帧已交付（收转圈/发 Playing 的锚）
    bool m_pendingPlay = false;            ///< 未就绪时就调了 play()
    qreal m_volume = 0.8;
    qint64 m_durationMs = 0;
    qint64 m_baseFrame = 0;                ///< 位置基准（seek 落点，输出帧序号）
    QAtomicInteger<qint64> m_delivered { 0 };  ///< 已交付给声卡的真实内容帧数
    qint64 m_starvedMs = 0;
    bool m_endEmitted = false;
    QTimer m_probe;                        ///< 位置上报 + 结束判定
    qint64 m_lastReportedMs = -1;
    qint64 m_seekSeq = 0;                  ///< 主线程 seek 序号（递增）
    qint64 m_pendingSeekSeq = 0;           ///< 待 sink 重建时须等后台已应用到的序号
    /// seek 落盘冲刷去抖：拖动进度条时连续 seek 只更新计数/命令，**不**每次鼠标事件都重建；
    /// 停顿 ~25ms 后重建一次（重建开新 WASAPI 会话，连续拖以 ~25ms 步进跟随目标）。
    QTimer m_seekFlushTimer;
    qint64 m_pendingSeekFlushMs = -1;      ///< 待冲刷的 seek 目标（-1 = 无）

    static constexpr int kRingSeconds = 2;        ///< 环形缓冲容量（吸收主线程抖动）
    // sink 内部缓冲 = WASAPI 客户端缓冲。seek 时旧音频（预填在 WASAPI 缓冲里）会继续播
    // 到缓冲排空才换新落点，所以这个值直接决定"拖进度条后旧音频续播多久"。
    // ⚠ 早期 1500ms：当时解码在主线程，GUI 拖标题栏争抢 CPU 会让解码延迟，ring 供数不及，
    //   大缓冲兜底防卡（用户报"拖窗就卡"）。现在解码在后台管线线程，真正的防卡靠 kRingSeconds=2s
    //   ring（2 秒级缓冲），sink 缓冲只是最后一级。60ms 足够让 sink 拉流不欠载，又让 seek 后
    //   旧 WASAPI 缓冲最多续播 ~60ms（人耳基本无感）；120ms 时代会卡是因为当时 ring 也小，
    //   如今 ring=2s，再压 sink 缓冲不会重蹈覆辙。
    // ⚠ 末级缓冲不能太小：主窗口拖动/缩放（WM_MOVE 洪水 + QML 重绘）时系统调度抖动
    //   会让 WASAPI 拉流线程延迟 >60ms，缓冲 60ms 会欠载（用户"疯狂移动播放卡顿"）。
    //   seek 实时性不受影响：重建 sink 开**全新 WASAPI 客户端**，旧客户端缓冲被丢弃，
    //   旧音频不会续播。250ms 抗 UI 抖动，又足够小不至于听感滞后。
    static constexpr int kSinkBufferMs = 250;     ///< sink 内部缓冲（seek 冲刷量 / 末级防欠载）
    static constexpr int kTailMs = 700;           ///< 曲尾留给混响衰减的静音
};

} // namespace Muyun
