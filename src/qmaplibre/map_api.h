#ifndef QMAPLIBRE_MAP_H
#define QMAPLIBRE_MAP_H

#include <QMapLibre/Settings>
#include <QMapLibre/Types>

#include <QtCore/QMargins>
#include <QtCore/QObject>
#include <QtCore/QPointF>
#include <QtCore/QSize>
#include <QtCore/QString>
#include <QtCore/QVariant>
#include <QtCore/QVariantMap>
#include <QtGui/QImage>

#include <memory>

namespace QMapLibre {

class MapPrivate;

class Map : public QObject {
    Q_OBJECT

public:
    enum MapChange {
        MapChangeDidFailLoadingMap,
        MapChangeDidFinishLoadingStyle
    };

    enum MapLoadingFailure {
        UnknownFailure
    };

    explicit Map(QObject *parent, const Settings &settings, const QSize &size, qreal pixelRatio);
    ~Map() override;

    QString styleJson() const;
    void setStyleJson(const QString &json);
    void setStyleUrl(const QString &url);

    double latitude() const;
    double longitude() const;
    void setScale(double scale, const QPointF &center);
    void setZoom(double zoom);
    double metersPerPixel() const;
    double bearing() const;
    void setBearing(double degrees);
    void setPitch(double pitch);
    void setCoordinateZoom(const Coordinate &coordinate, double zoom);

    bool setLayoutProperty(const QString &layerId, const QString &propertyName, const QVariant &value);
    bool setPaintProperty(const QString &layerId, const QString &propertyName, const QVariant &value);
    bool isFullyLoaded() const;

    void moveBy(const QPointF &offset);
    void resize(const QSize &size);

    QPointF pixelForCoordinate(const Coordinate &coordinate) const;
    Coordinate coordinateForPixel(const QPointF &pixel) const;
    CoordinateZoom coordinateZoomForBounds(const Coordinate &sw, const Coordinate &ne) const;
    void setMargins(const QMargins &margins);

    bool sourceExists(const QString &id);
    void updateSource(const QString &id, const QVariantMap &params);
    void removeSource(const QString &id);
    void addImage(const QString &id, const QImage &sprite);
    void removeImage(const QString &id);
    void addLayer(const QString &id, const QVariantMap &params, const QString &before = QString());
    bool layerExists(const QString &id);
    void removeLayer(const QString &id);

    void createRenderer();
    void setOpenGLFramebufferObject(quint32 texture, const QSize &size);
    void render();

signals:
    void needsRendering();
    void mapChanged(Map::MapChange);
    void mapLoadingFailed(Map::MapLoadingFailure, const QString &reason);

private:
    Q_DISABLE_COPY(Map)
    std::unique_ptr<MapPrivate> d_ptr;
};

} // namespace QMapLibre

Q_DECLARE_METATYPE(QMapLibre::Map::MapChange);
Q_DECLARE_METATYPE(QMapLibre::Map::MapLoadingFailure);

#endif
