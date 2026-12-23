#include "map_p.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <cmath>
#include <string>

namespace QMapLibre {
namespace {

template <typename T>
T sized() {
    T value{};
    value.size = sizeof(T);
    return value;
}

mln_buffer_view viewOf(const QByteArray &bytes) {
    return {bytes.constData(), static_cast<size_t>(bytes.size())};
}

QByteArray jsonValue(const QVariant &value) {
    if (value.type() == QVariant::String) {
        const QByteArray text = value.toString().trimmed().toUtf8();
        if (text.startsWith('[') || text.startsWith('{'))
            return text;
    }
    const QByteArray encoded = QJsonDocument(QJsonArray{QJsonValue::fromVariant(value)})
                                   .toJson(QJsonDocument::Compact);
    return encoded.mid(1, encoded.size() - 2);
}

QByteArray jsonObject(QVariantMap params) {
    if (params.value(QStringLiteral("data")).type() == QVariant::ByteArray) {
        const QJsonDocument parsed = QJsonDocument::fromJson(params.value(QStringLiteral("data")).toByteArray());
        if (parsed.isObject())
            params.insert(QStringLiteral("data"), parsed.object().toVariantMap());
        else if (parsed.isArray())
            params.insert(QStringLiteral("data"), parsed.array().toVariantList());
    }
    return QJsonDocument::fromVariant(params).toJson(QJsonDocument::Compact);
}

mln_completion completionOf(Completion *wait) {
    mln_completion completion = sized<mln_completion>();
    completion.callback = &MapPrivate::onComplete;
    completion.user_data = wait;
    return completion;
}

} // namespace

void MapPrivate::onComplete(void *user_data, const mln_completion_result *result) {
    auto *wait = static_cast<Completion *>(user_data);
    QMutexLocker lock(&wait->mutex);
    wait->status = result->status;
    wait->hasValue = result->value && result->value_count > 0;
    if (wait->hasValue && result->value_size == sizeof(mln_camera_options))
        wait->camera = *static_cast<const mln_camera_options *>(result->value);
    else if (wait->hasValue && result->value_size == sizeof(mln_buffer_view)) {
        const auto *bytes = static_cast<const mln_buffer_view *>(result->value);
        if (bytes->data)
            wait->bytes = QByteArray(static_cast<const char *>(bytes->data), static_cast<int>(bytes->size));
    }
    wait->done = true;
    wait->cond.wakeAll();
}

void MapPrivate::onEvents(void *user_data, const mln_event_batch_view *events) {
    auto *d = static_cast<MapPrivate *>(user_data);
    if (!events || d->shuttingDown)
        return;
    for (size_t i = 0; i < events->event_count; ++i) {
        const auto *event = reinterpret_cast<const mln_runtime_event *>(
            reinterpret_cast<const char *>(events->events) + i * events->event_size);
        if (event->source_type == MLN_RUNTIME_EVENT_SOURCE_MAP && event->source != d->map)
            continue;
        if (event->type == MLN_RUNTIME_EVENT_MAP_STYLE_LOADED) {
            QMetaObject::invokeMethod(d->q, "mapChanged", Qt::QueuedConnection,
                                      Q_ARG(QMapLibre::Map::MapChange, Map::MapChangeDidFinishLoadingStyle));
        } else if (event->type == MLN_RUNTIME_EVENT_MAP_LOADING_FAILED) {
            const QString reason = QString::fromUtf8(static_cast<const char *>(event->message.data),
                                                     static_cast<int>(event->message.size));
            QMetaObject::invokeMethod(d->q, "mapLoadingFailed", Qt::QueuedConnection,
                                      Q_ARG(QMapLibre::Map::MapLoadingFailure, Map::UnknownFailure),
                                      Q_ARG(QString, reason));
        } else if (event->type == MLN_RUNTIME_EVENT_MAP_RENDER_FRAME_FINISHED &&
                   event->payload.render_frame.needs_repaint) {
            QMetaObject::invokeMethod(d->q, "needsRendering", Qt::QueuedConnection);
        }
    }
}

void MapPrivate::onWake(void *user_data) {
    auto *d = static_cast<MapPrivate *>(user_data);
    if (!d->shuttingDown)
        QMetaObject::invokeMethod(d->q, "needsRendering", Qt::QueuedConnection);
}

void MapPrivate::onTransform(void *user_data, mln_resource_kind, mln_buffer_view url,
                             mln_resource_transform_request request) {
    auto *d = static_cast<MapPrivate *>(user_data);
    const QByteArray rewritten = QByteArray::fromStdString(
        d->transform(std::string(static_cast<const char *>(url.data), url.size)));
    mln_resource_transform_response response = sized<mln_resource_transform_response>();
    response.url = viewOf(rewritten);
    mln_resource_transform_request_complete(request, &response, nullptr);
}

MapPrivate::MapPrivate(Map *q_) : q(q_) {}
MapPrivate::~MapPrivate() { shutdown(); }

bool MapPrivate::init(const Settings &settings, const QSize &size_, qreal pixelRatio_) {
    size = size_.expandedTo(QSize(1, 1));
    pixelRatio = pixelRatio_ > 0 ? pixelRatio_ : 1.0;
    transform = settings.resourceTransform();
    cachePath = settings.cacheDatabasePath().toUtf8();
    assetPath = settings.assetPath().toUtf8();

    mln_runtime_options runtimeOptions = sized<mln_runtime_options>();
    runtimeOptions.cache_path = viewOf(cachePath);
    runtimeOptions.asset_path = viewOf(assetPath);
    if (mln_runtime_create(&runtimeOptions, &runtime, nullptr) != MLN_STATUS_OK)
        return false;
    if (settings.cacheDatabaseMaximumSize() > 0)
        mln_runtime_set_maximum_ambient_cache_size(runtime, settings.cacheDatabaseMaximumSize(), nullptr, nullptr);

    mln_runtime_event_handler handler = sized<mln_runtime_event_handler>();
    handler.callback = &MapPrivate::onEvents;
    handler.user_data = this;
    mln_runtime_set_event_handler(runtime, &handler, nullptr, nullptr);

    if (transform) {
        mln_resource_transform resourceTransform = sized<mln_resource_transform>();
        resourceTransform.callback = &MapPrivate::onTransform;
        resourceTransform.user_data = this;
        mln_runtime_set_resource_transform(runtime, &resourceTransform, nullptr, nullptr);
    }

    Completion done;
    mln_completion completion = completionOf(&done);
    mln_map_create_options options = sized<mln_map_create_options>();
    options.initial_extent.width = static_cast<uint32_t>(size.width());
    options.initial_extent.height = static_cast<uint32_t>(size.height());
    options.initial_extent.scale_factor = pixelRatio;
    options.map_mode = MLN_MAP_MODE_CONTINUOUS;
    return wait(&done, mln_runtime_create_map(runtime, &options, &map, &completion, nullptr), false);
}

void MapPrivate::shutdown() {
    if (shuttingDown.exchange(true))
        return;
    if (map != MLN_HANDLE_NULL) {
        mln_acquired_frame frame = MLN_HANDLE_NULL;
        while (mln_map_acquire_frame(map, &frame, nullptr) == MLN_STATUS_OK && frame != MLN_HANDLE_NULL) {
            mln_gpu_sync sync = sized<mln_gpu_sync>();
            sync.kind = MLN_GPU_SYNC_CPU_COMPLETE;
            mln_acquired_frame_release(frame, &sync, nullptr);
            mln_handle_dispose(frame, nullptr);
            frame = MLN_HANDLE_NULL;
        }
        Completion done;
        mln_completion completion = completionOf(&done);
        if (mln_map_release(map, &completion, nullptr) == MLN_STATUS_OK)
            wait(&done, MLN_STATUS_OK, true);
        mln_handle_dispose(map, nullptr);
        map = MLN_HANDLE_NULL;
    }
    if (device != MLN_HANDLE_NULL) {
        mln_handle_dispose(device, nullptr);
        device = MLN_HANDLE_NULL;
    }
    if (shareRoot) {
        eglDestroyContext(static_cast<EGLDisplay>(shareDisplay), static_cast<EGLContext>(shareRoot));
        shareRoot = nullptr;
    }
    if (runtime != MLN_HANDLE_NULL) {
        Completion done;
        mln_completion completion = completionOf(&done);
        if (mln_runtime_release(runtime, &completion, nullptr) == MLN_STATUS_OK)
            wait(&done, MLN_STATUS_OK, false);
        mln_handle_dispose(runtime, nullptr);
        runtime = MLN_HANDLE_NULL;
    }
}

mln_camera MapPrivate::camera() const {
    mln_map_snapshot snap = sized<mln_map_snapshot>();
    if (map != MLN_HANDLE_NULL)
        mln_map_get_snapshot(map, &snap, nullptr);
    return snap.view.camera;
}

bool MapPrivate::wait(Completion *completion, mln_status started, bool service) {
    if (started != MLN_STATUS_OK)
        return false;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        if (service)
            this->service();
        QMutexLocker lock(&completion->mutex);
        if (completion->done)
            return completion->status == MLN_STATUS_OK;
        completion->cond.wait(&completion->mutex, service ? 10 : 50);
    }
    return false;
}

bool MapPrivate::exists(const QString &id, bool layer) const {
    if (map == MLN_HANDLE_NULL)
        return false;
    Completion done;
    mln_completion completion = completionOf(&done);
    const QByteArray idBytes = id.toUtf8();
    const mln_status status = layer
        ? mln_map_get_style_layer_json(map, viewOf(idBytes), &completion, nullptr)
        : mln_map_get_style_source_json(map, viewOf(idBytes), &completion, nullptr);
    return const_cast<MapPrivate *>(this)->wait(&done, status, false) && done.hasValue;
}

void MapPrivate::jump(mln_camera_options options) {
    mln_camera_update update = sized<mln_camera_update>();
    update.mode = MLN_CAMERA_UPDATE_MODE_JUMP;
    update.camera = options;
    update.camera.size = sizeof(update.camera);
    mln_map_update_camera(map, &update, nullptr, nullptr);
}

void MapPrivate::setStyle(mln_json_document_kind kind, const QByteArray &value) {
    mln_json_document doc = sized<mln_json_document>();
    doc.kind = kind;
    if (kind == MLN_JSON_DOCUMENT_KIND_TEXT)
        doc.data.text = viewOf(value);
    else
        doc.data.url = viewOf(value);
    mln_map_set_style(map, &doc, nullptr, nullptr);
}

void MapPrivate::service() {
    if (map != MLN_HANDLE_NULL)
        mln_map_service_driver_work(map, nullptr);
}

bool MapPrivate::ensureRenderer() {
    if (rendererReady)
        return attached;
    if (texture == 0)
        return false;

    EGLDisplay display = eglGetCurrentDisplay();
    EGLContext context = eglGetCurrentContext();
    if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT)
        return false;

    EGLint configId = 0;
    eglQueryContext(display, context, EGL_CONFIG_ID, &configId);
    EGLConfig config = nullptr;
    EGLint count = 0;
    const EGLint attribs[] = {EGL_CONFIG_ID, configId, EGL_NONE};
    eglChooseConfig(display, attribs, &config, 1, &count);
    if (count < 1)
        return false;

    EGLint clientVersion = 0;
    eglQueryContext(display, context, EGL_CONTEXT_CLIENT_VERSION, &clientVersion);
    EGLContext wrapContext = context;
    if (clientVersion < 3) {
        const EGLint es3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        wrapContext = eglCreateContext(display, config, context, es3);
        if (wrapContext == EGL_NO_CONTEXT)
            return false;
        shareDisplay = display;
        shareRoot = wrapContext;
    }

    mln_gpu_device_descriptor descriptor = sized<mln_gpu_device_descriptor>();
    descriptor.kind = MLN_GPU_DEVICE_KIND_EGL;
    descriptor.data.egl.display = display;
    descriptor.data.egl.config = config;
    descriptor.data.egl.share_context = wrapContext;
    descriptor.data.egl.get_proc_address = reinterpret_cast<void *>(eglGetProcAddress);
    if (mln_gpu_device_wrap(&descriptor, &device, nullptr) != MLN_STATUS_OK)
        return false;

    rendererReady = true;
    attachTarget();
    return attached;
}

void MapPrivate::attachTarget() {
    if (!rendererReady || texture == 0 || map == MLN_HANDLE_NULL)
        return;

    uint32_t color = texture;
    mln_render_target target = sized<mln_render_target>();
    target.kind = MLN_RENDER_TARGET_KIND_OPEN_GL_BORROWED_TEXTURES;
    target.data.open_gl_borrowed_textures.logical_size.width = static_cast<uint32_t>(size.width());
    target.data.open_gl_borrowed_textures.logical_size.height = static_cast<uint32_t>(size.height());
    target.data.open_gl_borrowed_textures.physical_width = static_cast<uint32_t>(physicalSize.width());
    target.data.open_gl_borrowed_textures.physical_height = static_cast<uint32_t>(physicalSize.height());
    target.data.open_gl_borrowed_textures.textures = &color;
    target.data.open_gl_borrowed_textures.texture_count = 1;
    target.data.open_gl_borrowed_textures.target = GL_TEXTURE_2D;

    Completion done;
    mln_completion completion = completionOf(&done);
    mln_status status;
    if (!attached) {
        mln_render_attach_options options = sized<mln_render_attach_options>();
        options.driver = MLN_RENDER_DRIVER_CALLER_GRAPHICS_THREAD;
        options.redraw_wake.callback = &MapPrivate::onWake;
        options.redraw_wake.user_data = this;
        options.driver_work_wake.callback = &MapPrivate::onWake;
        options.driver_work_wake.user_data = this;
        status = mln_map_attach_target(map, &target, device, &options, &completion, nullptr);
    } else {
        status = mln_map_set_target(map, &target, &completion, nullptr);
    }
    if (wait(&done, status, true))
        attached = true;
}

Map::Map(QObject *parent, const Settings &settings, const QSize &size, qreal pixelRatio)
    : QObject(parent), d_ptr(new MapPrivate(this)) {
    qRegisterMetaType<Map::MapChange>("QMapLibre::Map::MapChange");
    qRegisterMetaType<Map::MapLoadingFailure>("QMapLibre::Map::MapLoadingFailure");
    d_ptr->init(settings, size.isValid() ? size : QSize(64, 64), pixelRatio);
}

Map::~Map() = default;

QString Map::styleJson() const {
    Completion done;
    mln_completion completion = completionOf(&done);
    if (d_ptr->wait(&done, mln_map_get_loaded_style_json(d_ptr->map, &completion, nullptr), false))
        return QString::fromUtf8(done.bytes);
    return QString::fromUtf8(d_ptr->styleJson);
}

void Map::setStyleJson(const QString &json) {
    d_ptr->styleJson = json.toUtf8();
    d_ptr->setStyle(MLN_JSON_DOCUMENT_KIND_TEXT, d_ptr->styleJson);
}

void Map::setStyleUrl(const QString &url) {
    d_ptr->styleJson.clear();
    d_ptr->setStyle(MLN_JSON_DOCUMENT_KIND_URL, url.toUtf8());
}

double Map::latitude() const { return d_ptr->camera().center.latitude; }
double Map::longitude() const { return d_ptr->camera().center.longitude; }
double Map::bearing() const { return d_ptr->camera().bearing; }

void Map::setScale(double scale, const QPointF &center) {
    mln_camera_options options{};
    options.fields = MLN_CAMERA_OPTION_ZOOM | MLN_CAMERA_OPTION_ANCHOR;
    options.zoom = std::log2(scale);
    options.anchor = {center.x(), center.y()};
    d_ptr->jump(options);
}

void Map::setZoom(double zoom) {
    mln_camera_options options{};
    options.fields = MLN_CAMERA_OPTION_ZOOM;
    options.zoom = zoom;
    d_ptr->jump(options);
}

void Map::setBearing(double degrees) {
    mln_camera_options options{};
    options.fields = MLN_CAMERA_OPTION_BEARING;
    options.bearing = degrees;
    d_ptr->jump(options);
}

void Map::setPitch(double pitch) {
    mln_camera_options options{};
    options.fields = MLN_CAMERA_OPTION_PITCH;
    options.pitch = pitch;
    d_ptr->jump(options);
}

void Map::setCoordinateZoom(const Coordinate &coordinate, double zoom) {
    mln_camera_options options{};
    options.fields = MLN_CAMERA_OPTION_CENTER | MLN_CAMERA_OPTION_ZOOM;
    options.center = {coordinate.first, coordinate.second};
    options.zoom = zoom;
    d_ptr->jump(options);
}

double Map::metersPerPixel() const {
    mln_view_location_info info = sized<mln_view_location_info>();
    if (mln_map_get_location_info(d_ptr->map, nullptr, nullptr, MLN_VIEW_LOCATION_INFO_METERS_PER_PIXEL,
                                  &info, nullptr) != MLN_STATUS_OK)
        return 0.0;
    return info.meters_per_pixel;
}

bool Map::setLayoutProperty(const QString &layerId, const QString &propertyName, const QVariant &value) {
    const QByteArray layer = layerId.toUtf8();
    const QByteArray property = propertyName.toUtf8();
    const QByteArray json = jsonValue(value);
    return mln_map_set_style_layer_property(d_ptr->map, viewOf(layer), viewOf(property), viewOf(json),
                                            nullptr, nullptr) == MLN_STATUS_OK;
}

bool Map::setPaintProperty(const QString &layerId, const QString &propertyName, const QVariant &value) {
    return setLayoutProperty(layerId, propertyName, value);
}

bool Map::isFullyLoaded() const {
    mln_map_snapshot snap = sized<mln_map_snapshot>();
    mln_map_get_snapshot(d_ptr->map, &snap, nullptr);
    return snap.fully_loaded;
}

void Map::moveBy(const QPointF &offset) {
    mln_camera_delta delta = sized<mln_camera_delta>();
    delta.fields = MLN_CAMERA_DELTA_OFFSET;
    delta.offset = {offset.x(), offset.y()};
    mln_map_apply_camera_delta(d_ptr->map, &delta, nullptr, nullptr);
}

void Map::resize(const QSize &size) {
    d_ptr->size = size.expandedTo(QSize(1, 1));
    if (!d_ptr->attached) {
        mln_logical_extent extent{static_cast<uint32_t>(d_ptr->size.width()),
                                  static_cast<uint32_t>(d_ptr->size.height()),
                                  d_ptr->pixelRatio};
        mln_map_resize(d_ptr->map, extent, nullptr, nullptr);
    }
}

QPointF Map::pixelForCoordinate(const Coordinate &coordinate) const {
    mln_lat_lng ll{coordinate.first, coordinate.second};
    mln_screen_point point{};
    mln_map_pixels_for_lat_lngs(d_ptr->map, nullptr, &ll, 1, &point, nullptr);
    return {point.x, point.y};
}

Coordinate Map::coordinateForPixel(const QPointF &pixel) const {
    mln_screen_point point{pixel.x(), pixel.y()};
    mln_lat_lng ll{};
    mln_map_lat_lngs_for_pixels(d_ptr->map, nullptr, &point, 1, true, &ll, nullptr);
    return {ll.latitude, ll.longitude};
}

CoordinateZoom Map::coordinateZoomForBounds(const Coordinate &sw, const Coordinate &ne) const {
    mln_camera_fit_area area = sized<mln_camera_fit_area>();
    area.kind = MLN_CAMERA_FIT_AREA_KIND_BOUNDS;
    area.data.bounds.southwest = {sw.first, sw.second};
    area.data.bounds.northeast = {ne.first, ne.second};
    Completion done;
    mln_completion completion = completionOf(&done);
    if (d_ptr->wait(&done, mln_map_camera_for_area(d_ptr->map, &area, nullptr, &completion, nullptr), false) &&
        done.hasValue) {
        return {{done.camera.center.latitude, done.camera.center.longitude}, done.camera.zoom};
    }
    const mln_camera cam = d_ptr->camera();
    return {{cam.center.latitude, cam.center.longitude}, cam.zoom};
}

void Map::setMargins(const QMargins &margins) {
    mln_map_options options = sized<mln_map_options>();
    options.fields = MLN_MAP_OPTION_PADDING;
    options.padding.top = margins.top();
    options.padding.left = margins.left();
    options.padding.bottom = margins.bottom();
    options.padding.right = margins.right();
    mln_map_set_options(d_ptr->map, &options, nullptr, nullptr);
}

bool Map::sourceExists(const QString &id) { return d_ptr->exists(id, false); }
bool Map::layerExists(const QString &id) { return d_ptr->exists(id, true); }

void Map::updateSource(const QString &id, const QVariantMap &params) {
    const QByteArray idBytes = id.toUtf8();
    if (!sourceExists(id)) {
        const QByteArray json = jsonObject(params);
        mln_map_add_style_source_json(d_ptr->map, viewOf(idBytes), viewOf(json), nullptr, nullptr);
        return;
    }
    if (!params.contains(QStringLiteral("data")))
        return;
    const QByteArray data = params.value(QStringLiteral("data")).toByteArray();
    mln_json_document doc = sized<mln_json_document>();
    doc.kind = MLN_JSON_DOCUMENT_KIND_TEXT;
    doc.data.text = viewOf(data);
    mln_map_set_geo_json_source_data(d_ptr->map, viewOf(idBytes), &doc, nullptr, nullptr);
}

void Map::removeSource(const QString &id) {
    const QByteArray idBytes = id.toUtf8();
    mln_map_remove_style_source(d_ptr->map, viewOf(idBytes), nullptr, nullptr);
}

void Map::addImage(const QString &id, const QImage &sprite) {
    const QImage image = sprite.rgbSwapped().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QByteArray idBytes = id.toUtf8();
    mln_premultiplied_rgba8_image pixels = sized<mln_premultiplied_rgba8_image>();
    pixels.width = static_cast<uint32_t>(image.width());
    pixels.height = static_cast<uint32_t>(image.height());
    pixels.stride = static_cast<uint32_t>(image.bytesPerLine());
    pixels.pixels = image.constBits();
    pixels.byte_length = static_cast<size_t>(image.byteCount());
    mln_style_image_options options = sized<mln_style_image_options>();
    options.fields = MLN_STYLE_IMAGE_OPTION_KEEP_UNUSED;
    options.keep_unused = true;
    mln_map_set_style_image(d_ptr->map, viewOf(idBytes), &pixels, &options, nullptr, nullptr);
}

void Map::removeImage(const QString &id) {
    const QByteArray idBytes = id.toUtf8();
    mln_map_remove_style_image(d_ptr->map, viewOf(idBytes), nullptr, nullptr);
}

void Map::addLayer(const QString &id, const QVariantMap &params, const QString &before) {
    QVariantMap layer = params;
    layer.insert(QStringLiteral("id"), id);
    const QByteArray json = jsonObject(layer);
    const QByteArray beforeBytes = before.toUtf8();
    mln_map_add_style_layer_json(d_ptr->map, viewOf(json),
                                 before.isEmpty() ? mln_buffer_view{} : viewOf(beforeBytes),
                                 nullptr, nullptr);
}

void Map::removeLayer(const QString &id) {
    const QByteArray idBytes = id.toUtf8();
    mln_map_remove_style_layer(d_ptr->map, viewOf(idBytes), nullptr, nullptr);
}

void Map::createRenderer() { d_ptr->ensureRenderer(); }

void Map::setOpenGLFramebufferObject(quint32 texture, const QSize &size) {
    const bool changed = d_ptr->texture != texture || d_ptr->physicalSize != size;
    d_ptr->texture = texture;
    d_ptr->physicalSize = size;
    if (d_ptr->rendererReady && changed)
        d_ptr->attachTarget();
}

void Map::render() {
    if (!d_ptr->ensureRenderer())
        return;

    mln_frame_demand demand = sized<mln_frame_demand>();
    demand.flags = MLN_FRAME_DEMAND_FORCE;
    demand.token = 1;
    mln_map_demand_frame(d_ptr->map, &demand, nullptr);
    d_ptr->service();

    mln_render_frame_batch batch = MLN_HANDLE_NULL;
    mln_render_frame_batch_view view = sized<mln_render_frame_batch_view>();
    if (mln_map_drain_frame_results(d_ptr->map, &batch, &view, nullptr) == MLN_STATUS_OK &&
        batch != MLN_HANDLE_NULL)
        mln_handle_dispose(batch, nullptr);

    mln_acquired_frame frame = MLN_HANDLE_NULL;
    if (mln_map_acquire_frame(d_ptr->map, &frame, nullptr) == MLN_STATUS_OK && frame != MLN_HANDLE_NULL) {
        if (QOpenGLContext::currentContext())
            QOpenGLContext::currentContext()->functions()->glFinish();
        mln_gpu_sync sync = sized<mln_gpu_sync>();
        sync.kind = MLN_GPU_SYNC_CPU_COMPLETE;
        mln_acquired_frame_release(frame, &sync, nullptr);
        mln_handle_dispose(frame, nullptr);
    }
}

} // namespace QMapLibre
