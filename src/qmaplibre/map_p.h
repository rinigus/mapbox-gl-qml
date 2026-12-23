#ifndef QMAPLIBRE_MAP_P_H
#define QMAPLIBRE_MAP_P_H

#include <QMapLibre/Map>
#include <maplibre_native_c.h>

#include <QByteArray>
#include <QMutex>
#include <QSize>
#include <QWaitCondition>

#include <atomic>

namespace QMapLibre {

struct Completion {
    QMutex mutex;
    QWaitCondition cond;
    bool done{false};
    mln_status status{MLN_STATUS_OK};
    QByteArray bytes;
    mln_camera_options camera{};
    bool hasValue{false};
};

class MapPrivate {
public:
    explicit MapPrivate(Map *q);
    ~MapPrivate();

    bool init(const Settings &settings, const QSize &size, qreal pixelRatio);
    void shutdown();

    mln_camera camera() const;
    bool wait(Completion *completion, mln_status started, bool service);
    bool exists(const QString &id, bool layer) const;
    void jump(mln_camera_options options);
    void setStyle(mln_json_document_kind kind, const QByteArray &value);
    bool ensureRenderer();
    void attachTarget();
    void service();

    static void onComplete(void *user_data, const mln_completion_result *result);
    static void onEvents(void *user_data, const mln_event_batch_view *events);
    static void onWake(void *user_data);
    static void onTransform(void *user_data, mln_resource_kind kind, mln_buffer_view url,
                            mln_resource_transform_request request);

    Map *q{nullptr};
    QSize size{1, 1};
    qreal pixelRatio{1.0};
    QByteArray styleJson;
    bool rendererReady{false};
    bool attached{false};

    mln_runtime runtime{MLN_HANDLE_NULL};
    mln_map map{MLN_HANDLE_NULL};
    mln_gpu_device device{MLN_HANDLE_NULL};
    void *shareDisplay{nullptr};
    void *shareRoot{nullptr};

    quint32 texture{0};
    QSize physicalSize;

    QByteArray cachePath;
    QByteArray assetPath;
    Settings::ResourceTransformFunction transform;
    std::atomic<bool> shuttingDown{false};
};

} // namespace QMapLibre

#endif
